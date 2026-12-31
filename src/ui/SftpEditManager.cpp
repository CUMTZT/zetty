#include "core/SftpTransfer.h"
#include "ui/SftpEditManager.h"

#include "ui/ZDialog.h"

#include <QDesktopServices>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QPointer>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QWidget>

#include <limits>
#include <memory>
#include <utility>
#include <QCoreApplication>

namespace zetty {

struct SftpEditManager::EditSession : public QObject {
    explicit EditSession(QObject *parent = nullptr)
        : QObject(parent)
    {
    }

    ~EditSession() override
    {
        // Release the Windows directory handle before tempDir is removed.
        delete watcher;
    }

    QString remotePath;
    QString fileName;
    QString localPath;
    std::unique_ptr<QTemporaryDir> tempDir;
    std::unique_ptr<QTemporaryDir> uploadDir;
    QFileSystemWatcher *watcher = nullptr;
    QTimer *debounceTimer = nullptr;
    quint64 baselineSize = 0;
    quint32 baselineMtime = 0;
    qint64 localSize = -1;
    qint64 localModified = 0;
    bool openQueued = false;
    bool uploadPending = false;
    bool uploadInProgress = false;
    bool baselineUnknown = false;
    bool dirty = false;
};

SftpEditManager::SftpEditManager(ClientFactory clientFactory, QWidget *dialogParent,
                                 OpenHandler openHandler, QObject *parent)
    : QObject(parent)
    , clientFactory_(std::move(clientFactory))
    , openHandler_(std::move(openHandler))
    , dialogParent_(dialogParent)
{
}

SftpEditManager::~SftpEditManager()
{
    shutdown();
}

void SftpEditManager::editFile(const QString &remotePath, quint64 size, quint32 mtime)
{
    if (shuttingDown_ || remotePath.isEmpty())
        return;

    for (EditSession *session : sessions_) {
        if (session->remotePath != remotePath)
            continue;
        if (session->openQueued
            || (current_ == session && phase_ == Phase::Downloading)) {
            emit statusChanged(QCoreApplication::translate("zetty", "正在打开文件…"));
            return;
        }
        QPointer<SftpEditManager> self(this);
        QPointer<EditSession> sessionGuard(session);
        const bool opened = openLocalFile(session);
        if (!self || self->shuttingDown_)
            return;
        if (!sessionGuard || !self->sessions_.contains(session))
            return;
        if (opened)
            emit self->statusChanged(
                QCoreApplication::translate("zetty", "已打开本地编辑：%1").arg(session->fileName));
        return;
    }

    auto tempDir = std::make_unique<QTemporaryDir>();
    if (!tempDir->isValid()) {
        emit errorOccurred(QCoreApplication::translate("zetty", "远程编辑"),
                           QCoreApplication::translate("zetty", "无法创建本地临时目录，无法打开编辑器。"));
        return;
    }

    const QString fileName = remoteFileName(remotePath);
    if (!validLocalFileName(fileName)) {
        emit errorOccurred(QCoreApplication::translate("zetty", "远程编辑"), QCoreApplication::translate("zetty", "无法确定远程文件名。"));
        return;
    }

    auto *session = new EditSession(this);
    session->remotePath = remotePath;
    session->fileName = fileName;
    session->localPath = tempDir->filePath(fileName);
    session->tempDir = std::move(tempDir);
    session->baselineSize = size;
    session->baselineMtime = mtime;
    session->openQueued = true;
    sessions_.append(session);
    openQueue_.push_back(session);
    QPointer<SftpEditManager> self(this);
    emit self->statusChanged(QCoreApplication::translate("zetty", "正在准备远程编辑：%1").arg(fileName));
    if (!self || self->shuttingDown_)
        return;
    self->processNext();
}

void SftpEditManager::shutdown()
{
    if (shuttingDown_)
        return;
    shuttingDown_ = true;
    phase_ = Phase::Idle;
    current_ = nullptr;
    activeRequestId_ = kInvalidSftpRequestId;
    openQueue_.clear();
    if (client_) {
        SftpClient *client = client_;
        client_ = nullptr;
        clientReady_ = false;
        QObject::disconnect(client, nullptr, this, nullptr);
        client->stop();
        client->deleteLater();
    }
    while (!sessions_.isEmpty()) {
        EditSession *session = sessions_.takeLast();
        if (session->watcher)
            QObject::disconnect(session->watcher, nullptr, this, nullptr);
        if (session->debounceTimer)
            session->debounceTimer->stop();
        delete session;
    }
}

bool SftpEditManager::hasPendingEdits() const
{
    return pendingEditCount() > 0;
}

int SftpEditManager::pendingEditCount() const
{
    int count = 0;
    for (EditSession *session : sessions_) {
        if (!session || !session->watcher)
            continue;
        bool pending = session->dirty || session->uploadPending
            || session->uploadInProgress;
        if (!pending) {
            const QFileInfo info(session->localPath);
            pending = !info.exists() || !info.isFile()
                || info.size() != session->localSize
                || info.lastModified().toMSecsSinceEpoch() != session->localModified;
        }
        if (pending)
            ++count;
    }
    return count;
}

void SftpEditManager::ensureClientStarted()
{
    if (client_ || shuttingDown_)
        return;
    client_ = clientFactory_ ? clientFactory_(this) : nullptr;
    if (!client_) {
        discardQueuedOpens();
        emit errorOccurred(QCoreApplication::translate("zetty", "远程编辑"),
                           QCoreApplication::translate("zetty", "无法创建远程编辑连接。"));
        return;
    }

    SftpClient *client = client_;
    connect(client, &SftpClient::ready, this, [this, client]() {
        if (client_ != client)
            return;
        clientReady_ = true;
        processNext();
    });
    connect(client, &SftpClient::connectionClosed, this,
            [this, client](const QString &message) {
                if (client_ == client)
                    handleClientClosed(message);
            });
    connect(client, &SftpClient::directoryListed, this,
            [this, client](const QString &path, const SftpEntryList &entries,
                           const QString &error, SftpRequestId requestId) {
                if (client_ != client)
                    return;
                handleDirectoryListed(path, entries, error, requestId);
            });
    connect(client, &SftpClient::transferFinished, this,
            [this, client](bool success, const QString &localPath,
                           const QString &remotePath, const QString &error,
                           SftpRequestId requestId) {
                if (client_ != client)
                    return;
                handleTransferFinished(success, localPath, remotePath, error,
                                       requestId);
            });

    QString error;
    QPointer<SftpEditManager> self(this);
    if (!client->start(&error)) {
        if (!self || self->shuttingDown_ || self->client_ != client)
            return;
        const QString message = error.isEmpty()
            ? QCoreApplication::translate("zetty", "无法启动远程编辑连接。")
            : error;
        self->client_ = nullptr;
        self->clientReady_ = false;
        QObject::disconnect(client, nullptr, self, nullptr);
        client->stop();
        client->deleteLater();
        self->discardQueuedOpens();
        if (!self || self->shuttingDown_)
            return;
        emit self->errorOccurred(QCoreApplication::translate("zetty", "远程编辑"), message);
    }
}

void SftpEditManager::handleClientClosed(const QString &message)
{
    SftpClient *client = client_;
    client_ = nullptr;
    clientReady_ = false;
    activeRequestId_ = kInvalidSftpRequestId;
    if (client) {
        QObject::disconnect(client, nullptr, this, nullptr);
        client->stop();
        client->deleteLater();
    }
    if (shuttingDown_)
        return;

    if (phase_ == Phase::Downloading && current_) {
        EditSession *failed = current_;
        current_ = nullptr;
        phase_ = Phase::Idle;
        removeSession(failed);
    } else if (phase_ != Phase::Idle && current_) {
        current_->uploadInProgress = false;
        current_->uploadDir.reset();
        if (phase_ == Phase::CheckingConflict || phase_ == Phase::Uploading)
            current_->dirty = true;
        else if (phase_ == Phase::RefreshingBaseline)
            current_->baselineUnknown = true;
        current_ = nullptr;
        phase_ = Phase::Idle;
    }

    discardQueuedOpens();

    if (!message.isEmpty()) {
        emit errorOccurred(QCoreApplication::translate("zetty", "远程编辑"), message);
    } else {
        emit errorOccurred(QCoreApplication::translate("zetty", "远程编辑"),
                           QCoreApplication::translate("zetty", "远程编辑连接已断开。"));
    }
}

void SftpEditManager::processNext()
{
    if (shuttingDown_ || phase_ != Phase::Idle)
        return;

    bool hasUpload = false;
    for (EditSession *session : sessions_) {
        if (session->uploadPending && !session->uploadInProgress) {
            hasUpload = true;
            break;
        }
    }
    if (openQueue_.empty() && !hasUpload)
        return;

    if (!clientReady_) {
        ensureClientStarted();
        return;
    }

    while (!openQueue_.empty()) {
        EditSession *session = openQueue_.front();
        openQueue_.pop_front();
        if (!sessions_.contains(session))
            continue;
        startDownload(session);
        return;
    }

    for (EditSession *session : sessions_) {
        if (!session->uploadPending || session->uploadInProgress)
            continue;
        session->uploadPending = false;
        session->uploadInProgress = true;
        startConflictCheck(session);
        return;
    }
}

void SftpEditManager::startDownload(EditSession *session)
{
    session->openQueued = false;
    phase_ = Phase::Downloading;
    current_ = session;
    const QString fileName = session->fileName;
    const quint64 clamped = qMin<quint64>(
        session->baselineSize, static_cast<quint64>(std::numeric_limits<qint64>::max()));
    QPointer<SftpEditManager> self(this);
    QPointer<EditSession> sessionGuard(session);
    activeRequestId_ = client_->downloadFile(session->remotePath, session->localPath,
                                             static_cast<qint64>(clamped), false);
    if (!self || self->shuttingDown_ || !sessionGuard || self->current_ != session
        || self->phase_ != Phase::Downloading) {
        return;
    }
    emit self->statusChanged(QCoreApplication::translate("zetty", "正在下载待编辑文件：%1").arg(fileName));
}

void SftpEditManager::startConflictCheck(EditSession *session)
{
    phase_ = Phase::CheckingConflict;
    current_ = session;
    const QString fileName = session->fileName;
    const QString listPath = remoteParentPath(session->remotePath);
    QPointer<SftpEditManager> self(this);
    QPointer<EditSession> sessionGuard(session);
    activeRequestId_ = client_->listDirectory(listPath, false);
    if (!self || self->shuttingDown_ || !sessionGuard || self->current_ != session
        || self->phase_ != Phase::CheckingConflict) {
        return;
    }
    emit self->statusChanged(QCoreApplication::translate("zetty", "正在检查远端文件状态：%1").arg(fileName));
}

void SftpEditManager::startUpload(EditSession *session, bool allowOverwrite)
{
    const QFileInfo localInfo(session->localPath);
    if (!localInfo.exists() || !localInfo.isFile()) {
        finishUpload(session, false, QString(),
                     QCoreApplication::translate("zetty", "远程编辑"),
                     QCoreApplication::translate("zetty", "本地编辑文件已不存在，无法上传。"));
        return;
    }

    auto uploadDir = std::make_unique<QTemporaryDir>();
    if (!uploadDir->isValid()) {
        finishUpload(session, false, QString(),
                     QCoreApplication::translate("zetty", "远程编辑"),
                     QCoreApplication::translate("zetty", "无法创建上传临时目录。"));
        return;
    }
    const QString snapshotPath = uploadDir->filePath(session->fileName);
    if (!QFile::copy(session->localPath, snapshotPath)) {
        finishUpload(session, false, QString(),
                     QCoreApplication::translate("zetty", "远程编辑"),
                     QCoreApplication::translate("zetty", "无法读取本地编辑文件。"));
        return;
    }

    session->uploadDir = std::move(uploadDir);
    session->uploadPending = false;
    session->uploadInProgress = true;
    session->dirty = false;
    session->localSize = localInfo.size();
    session->localModified = localInfo.lastModified().toMSecsSinceEpoch();
    phase_ = Phase::Uploading;
    const QString fileName = session->fileName;
    const QString remotePath = session->remotePath;
    QPointer<SftpEditManager> self(this);
    QPointer<EditSession> sessionGuard(session);
    activeRequestId_ = client_->uploadFile(snapshotPath, remotePath, allowOverwrite);
    if (!self || self->shuttingDown_ || !sessionGuard || self->current_ != session
        || self->phase_ != Phase::Uploading) {
        return;
    }
    emit self->statusChanged(QCoreApplication::translate("zetty", "正在上传修改：%1").arg(fileName));
}

void SftpEditManager::handleTransferFinished(bool success, const QString &localPath,
                                             const QString &remotePath,
                                             const QString &error,
                                             SftpRequestId requestId)
{
    if (!current_ || requestId == kInvalidSftpRequestId
        || requestId != activeRequestId_) {
        return;
    }
    activeRequestId_ = kInvalidSftpRequestId;
    QPointer<SftpEditManager> self(this);

    if (phase_ == Phase::Downloading) {
        if (localPath != current_->localPath)
            return;
        EditSession *session = current_;
        QPointer<EditSession> sessionGuard(session);
        current_ = nullptr;
        phase_ = Phase::Idle;
        if (!success) {
            removeSession(session);
            emit self->errorOccurred(QCoreApplication::translate("zetty", "远程编辑"),
                                     error.isEmpty() ? QCoreApplication::translate("zetty", "下载文件失败。")
                                                     : error);
            if (!self || self->shuttingDown_)
                return;
            self->processNext();
            return;
        }
        const QFileInfo info(session->localPath);
        if (!info.exists() || !info.isFile()) {
            removeSession(session);
            emit self->errorOccurred(QCoreApplication::translate("zetty", "远程编辑"),
                                     QCoreApplication::translate("zetty", "下载完成后找不到本地编辑文件。"));
            if (!self || self->shuttingDown_)
                return;
            self->processNext();
            return;
        }
        session->localSize = info.size();
        session->localModified = info.lastModified().toMSecsSinceEpoch();
        if (!installWatcher(session)) {
            removeSession(session);
            emit self->errorOccurred(QCoreApplication::translate("zetty", "远程编辑"),
                                     QCoreApplication::translate("zetty", "无法监听本地编辑文件的修改。"));
            if (!self || self->shuttingDown_)
                return;
            self->processNext();
            return;
        }
        const bool opened = openLocalFile(session);
        if (!self || self->shuttingDown_)
            return;
        if (!sessionGuard || !self->sessions_.contains(session))
            return;
        if (!opened) {
            self->removeSession(session);
            if (!self || self->shuttingDown_)
                return;
            self->processNext();
            return;
        }
        emit self->statusChanged(
            QCoreApplication::translate("zetty", "已打开本地编辑：%1").arg(session->fileName));
        if (!self || self->shuttingDown_)
            return;
        if (!sessionGuard || !self->sessions_.contains(session))
            return;
        self->processNext();
        return;
    }

    if (phase_ == Phase::Uploading) {
        if (remotePath != current_->remotePath)
            return;
        EditSession *session = current_;
        if (!success) {
            finishUpload(session, false, QString(),
                         QCoreApplication::translate("zetty", "远程编辑"),
                         error.isEmpty() ? QCoreApplication::translate("zetty", "上传修改失败。") : error);
            return;
        }
        session->uploadDir.reset();
        phase_ = Phase::RefreshingBaseline;
        const QString fileName = session->fileName;
        const QString listPath = remoteParentPath(session->remotePath);
        QPointer<EditSession> sessionGuard(session);
        activeRequestId_ = client_->listDirectory(listPath, false);
        if (!self || self->shuttingDown_ || !sessionGuard || self->current_ != session
            || self->phase_ != Phase::RefreshingBaseline) {
            return;
        }
        emit self->statusChanged(
            QCoreApplication::translate("zetty", "正在确认远端文件状态：%1").arg(fileName));
    }
}

void SftpEditManager::handleDirectoryListed(const QString &path,
                                            const SftpEntryList &entries,
                                            const QString &error,
                                            SftpRequestId requestId)
{
    Q_UNUSED(path);
    if (!current_ || requestId == kInvalidSftpRequestId
        || requestId != activeRequestId_) {
        return;
    }
    activeRequestId_ = kInvalidSftpRequestId;

    EditSession *session = current_;
    if (phase_ == Phase::CheckingConflict) {
        if (!error.isEmpty()) {
            finishUpload(session, false, QString(),
                         QCoreApplication::translate("zetty", "远程编辑"),
                         QCoreApplication::translate("zetty", "无法检查远端文件：%1").arg(error));
            return;
        }

        const SftpEntry *remote = nullptr;
        for (const SftpEntry &entry : entries) {
            if (entry.name == session->fileName) {
                remote = &entry;
                break;
            }
        }

        if (!remote) {
            QPointer<SftpEditManager> managerGuard(this);
            QPointer<EditSession> sessionGuard(session);
            const bool create = ZDialog::confirm(
                dialogParent_, QCoreApplication::translate("zetty", "远程编辑"),
                QCoreApplication::translate("zetty", "远端文件已不存在：\n%1\n\n是否重新创建该文件？")
                    .arg(session->remotePath),
                QCoreApplication::translate("zetty", "创建"));
            if (!managerGuard || !sessionGuard || current_ != session
                || phase_ != Phase::CheckingConflict) {
                return;
            }
            if (!create) {
                finishUpload(session, false, QCoreApplication::translate("zetty", "已取消上传修改"),
                             QString(), QString());
                return;
            }
            startUpload(session, false);
            return;
        }

        if (!remote->isRegularFile || remote->isSymlink) {
            finishUpload(session, false, QString(),
                         QCoreApplication::translate("zetty", "远程编辑"),
                         QCoreApplication::translate("zetty", "远端路径已不是普通文件，无法自动上传。"));
            return;
        }

        const bool changed = session->baselineUnknown
            || remote->size != session->baselineSize
            || remote->mtime != session->baselineMtime;
        if (changed) {
            const QString message = session->baselineUnknown
                ? QCoreApplication::translate("zetty", "无法确认远端文件的当前状态：\n%1\n\n继续上传将覆盖远端文件。")
                      .arg(session->remotePath)
                : QCoreApplication::translate("zetty", "远端文件已被修改：\n%1\n\n继续上传将覆盖远端文件。")
                      .arg(session->remotePath);
            QPointer<SftpEditManager> managerGuard(this);
            QPointer<EditSession> sessionGuard(session);
            const bool overwrite = ZDialog::confirm(
                dialogParent_, QCoreApplication::translate("zetty", "远程编辑"), message,
                QCoreApplication::translate("zetty", "覆盖远端"));
            if (!managerGuard || !sessionGuard || current_ != session
                || phase_ != Phase::CheckingConflict) {
                return;
            }
            if (!overwrite) {
                finishUpload(session, false, QCoreApplication::translate("zetty", "已取消上传修改"),
                             QString(), QString());
                return;
            }
        }
        startUpload(session, true);
        return;
    }

    if (phase_ == Phase::RefreshingBaseline) {
        if (!error.isEmpty()) {
            session->baselineUnknown = true;
            finishUpload(session, true, QString(),
                         QCoreApplication::translate("zetty", "远程编辑"),
                         QCoreApplication::translate("zetty", "文件已上传，但无法确认远端状态：%1").arg(error));
            return;
        }
        bool found = false;
        for (const SftpEntry &entry : entries) {
            if (entry.name != session->fileName)
                continue;
            if (entry.isRegularFile && !entry.isSymlink) {
                session->baselineSize = entry.size;
                session->baselineMtime = entry.mtime;
                session->baselineUnknown = false;
                found = true;
            }
            break;
        }
        if (!found) {
            session->baselineUnknown = true;
            finishUpload(session, true, QString(),
                         QCoreApplication::translate("zetty", "远程编辑"),
                         QCoreApplication::translate("zetty", "文件已上传，但远端文件状态无法确认。"));
            return;
        }
        finishUpload(session, true,
                     QCoreApplication::translate("zetty", "已保存到远端：%1").arg(session->fileName),
                     QString(), QString());
    }
}

void SftpEditManager::finishUpload(EditSession *session, bool success,
                                   const QString &status, const QString &errorTitle,
                                   const QString &errorMessage)
{
    if (session) {
        session->uploadInProgress = false;
        session->uploadDir.reset();
        if (success) {
            const QFileInfo info(session->localPath);
            if (!info.exists() || !info.isFile()
                || info.size() != session->localSize
                || info.lastModified().toMSecsSinceEpoch() != session->localModified) {
                session->dirty = true;
            }
        } else {
            session->dirty = true;
        }
    }
    current_ = nullptr;
    phase_ = Phase::Idle;
    activeRequestId_ = kInvalidSftpRequestId;
    QPointer<SftpEditManager> self(this);
    if (!status.isEmpty()) {
        emit self->statusChanged(status);
        if (!self || self->shuttingDown_)
            return;
    }
    if (!errorMessage.isEmpty()) {
        emit self->errorOccurred(errorTitle.isEmpty() ? QCoreApplication::translate("zetty", "远程编辑") : errorTitle,
                                 errorMessage);
        if (!self || self->shuttingDown_)
            return;
    }
    self->processNext();
}

bool SftpEditManager::installWatcher(EditSession *session)
{
    session->watcher = new QFileSystemWatcher(session);
    QPointer<EditSession> guard(session);
    if (!session->watcher->addPath(session->localPath))
        return false;
    if (!session->watcher->addPath(QFileInfo(session->localPath).absolutePath()))
        return false;

    session->debounceTimer = new QTimer(session);
    session->debounceTimer->setSingleShot(true);
    session->debounceTimer->setInterval(400);
    connect(session->watcher, &QFileSystemWatcher::fileChanged, this,
            [this, guard](const QString &) {
                if (guard)
                    noteLocalChange(guard, true);
            });
    connect(session->watcher, &QFileSystemWatcher::directoryChanged, this,
            [this, guard](const QString &) {
                if (guard)
                    noteLocalChange(guard, false);
            });
    connect(session->debounceTimer, &QTimer::timeout, this, [this, guard]() {
        if (!guard || shuttingDown_ || !sessions_.contains(guard))
            return;
        guard->uploadPending = true;
        QPointer<SftpEditManager> self(this);
        emit self->statusChanged(QCoreApplication::translate("zetty", "检测到本地修改，准备上传：%1")
                                     .arg(guard->fileName));
        if (!self || self->shuttingDown_)
            return;
        self->processNext();
    });
    return true;
}

void SftpEditManager::noteLocalChange(EditSession *session, bool fileEvent)
{
    if (!session || !sessions_.contains(session) || !session->watcher)
        return;
    const QFileInfo info(session->localPath);
    if (info.exists() && !session->watcher->files().contains(session->localPath))
        session->watcher->addPath(session->localPath);
    if (!info.exists() || !info.isFile())
        return;

    const qint64 modified = info.lastModified().toMSecsSinceEpoch();
    const qint64 size = info.size();
    if (!fileEvent && modified == session->localModified && size == session->localSize)
        return;
    session->localModified = modified;
    session->localSize = size;
    session->dirty = true;
    if (session->debounceTimer)
        session->debounceTimer->start();
}

bool SftpEditManager::openLocalFile(EditSession *session)
{
    const QFileInfo info(session->localPath);
    if (!info.exists() || !info.isFile()) {
        emit errorOccurred(QCoreApplication::translate("zetty", "远程编辑"),
                           QCoreApplication::translate("zetty", "本地编辑文件已不存在。"));
        return false;
    }
    QPointer<SftpEditManager> self(this);
    const bool opened = openHandler_
        ? openHandler_(session->localPath)
        : QDesktopServices::openUrl(QUrl::fromLocalFile(session->localPath));
    if (!opened && self && !self->shuttingDown_) {
        emit self->errorOccurred(QCoreApplication::translate("zetty", "远程编辑"),
                                 QCoreApplication::translate("zetty", "无法使用系统默认应用打开文件。"));
    }
    return opened;
}

void SftpEditManager::removeSession(EditSession *session)
{
    if (!session)
        return;
    sessions_.removeAll(session);
    for (auto it = openQueue_.begin(); it != openQueue_.end();) {
        if (*it == session)
            it = openQueue_.erase(it);
        else
            ++it;
    }
    if (current_ == session) {
        current_ = nullptr;
        phase_ = Phase::Idle;
    }
    if (session->watcher) {
        QObject::disconnect(session->watcher, nullptr, this, nullptr);
        session->watcher->removePaths(session->watcher->files());
        session->watcher->removePaths(session->watcher->directories());
    }
    if (session->debounceTimer)
        session->debounceTimer->stop();
    session->deleteLater();
}

void SftpEditManager::discardQueuedOpens()
{
    while (!openQueue_.empty()) {
        EditSession *pending = openQueue_.front();
        openQueue_.pop_front();
        if (sessions_.contains(pending))
            removeSession(pending);
    }
}

QString SftpEditManager::remoteParentPath(const QString &remotePath) const
{
    const int slash = remotePath.lastIndexOf(QLatin1Char('/'));
    if (slash <= 0)
        return QStringLiteral("/");
    return remotePath.left(slash);
}

QString SftpEditManager::remoteFileName(const QString &remotePath) const
{
    if (remotePath.endsWith(QLatin1Char('/')))
        return QString();
    return remotePath.section(QLatin1Char('/'), -1);
}

} // namespace zetty
