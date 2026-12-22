#include "core/QtCompat.h"
#include "core/SftpClient.h"

#include "core/BoundedIo.h"
#include "core/BuiltinSshBackend.h"
#include "core/LocalStage.h"
#include "core/SftpTransfer.h"
#include "core/SshCommandBuilder.h"

#include <QDateTime>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QLocale>
#include <QMetaType>
#include <QPointer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQueue>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QTimer>
#include <QtConcurrent>

#include <atomic>
#include <exception>
#include <optional>
#include <cerrno>
#include <cstring>
#include <functional>
#include <fcntl.h>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

namespace zerminal {

namespace {

std::atomic<int> g_pendingRemoteCleanups{0};
bool g_shutdownBudgetActive = false;
QElapsedTimer g_shutdownBudgetTimer;
qint64 g_shutdownBudgetMs = 0;

int shutdownStopWaitMs(int defaultMs)
{
    if (!g_shutdownBudgetActive)
        return defaultMs;
    const qint64 remaining = g_shutdownBudgetMs - g_shutdownBudgetTimer.elapsed();
    if (remaining <= 0)
        return 0;
    return static_cast<int>(qMin<qint64>(defaultMs, remaining));
}

void retireKilledProcess(QProcess *proc, std::function<void()> cleanup = {})
{
    if (!proc) {
        if (cleanup)
            cleanup();
        return;
    }
    if (proc->state() == QProcess::NotRunning) {
        if (cleanup)
            cleanup();
        proc->deleteLater();
        return;
    }
    // Keep the process independent of its owning panel so panel destruction
    // cannot block while the process is reaped.  This bounds window closing
    // only; Qt may still wait for a remaining process during application
    // teardown after the event loop has returned.
    proc->setParent(QCoreApplication::instance());
    const auto done = std::make_shared<std::atomic<bool>>(false);
    auto complete = [proc, cleanup = std::move(cleanup), done]() {
        if (!done->exchange(true) && cleanup)
            cleanup();
        proc->deleteLater();
    };
    QObject::connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                     proc, [complete](int, QProcess::ExitStatus) { complete(); });
    QObject::connect(proc, &QProcess::errorOccurred, proc,
                     [complete](QProcess::ProcessError error) {
                         if (error == QProcess::FailedToStart)
                             complete();
                     });
    // A process that is still Starting must not receive its queued batch
    // once cancellation has won.  Catch the late start and kill it there.
    QObject::connect(proc, &QProcess::started, proc, [proc]() {
        if (proc->state() != QProcess::NotRunning)
            proc->kill();
    });
    proc->kill();
}

void finishKilledProcess(QProcess *proc, int waitMs,
                         std::function<void()> cleanup = {})
{
    if (!proc) {
        if (cleanup)
            cleanup();
        return;
    }
    if (proc->state() == QProcess::NotRunning) {
        if (cleanup)
            cleanup();
        proc->deleteLater();
        return;
    }
    if (proc->state() == QProcess::Starting) {
        retireKilledProcess(proc, std::move(cleanup));
        return;
    }
    proc->kill();
    if (waitMs > 0 && proc->waitForFinished(waitMs)) {
        if (cleanup)
            cleanup();
        proc->deleteLater();
        return;
    }
    if (proc->state() == QProcess::NotRunning) {
        if (cleanup)
            cleanup();
        proc->deleteLater();
        return;
    }
    retireKilledProcess(proc, std::move(cleanup));
}

constexpr int kMaxListingEntries = 200000;
constexpr int kMaxListingLineBytes = 64 * 1024;
constexpr int kMaxSftpProcessOutputBytes = 64 * 1024 * 1024;
constexpr int kMaxSftpProcessErrorBytes = 1024 * 1024;

void drainQProcessChannel(QProcess *process, QProcess::ProcessChannel channel,
                          QByteArray *buffer, int maxBytes)
{
    if (!process || !buffer)
        return;
    const QProcess::ProcessChannel previous = process->readChannel();
    process->setReadChannel(channel);
    char chunk[8192];
    for (;;) {
        const qint64 n = process->read(chunk, sizeof(chunk));
        if (n <= 0)
            break;
        if (buffer->size() >= maxBytes)
            continue;
        const int take = qMin(static_cast<int>(n), maxBytes - buffer->size());
        if (take > 0)
            buffer->append(chunk, take);
    }
    process->setReadChannel(previous);
}

bool batchSafe(const QString &value)
{
    return !value.contains(QLatin1Char('\n')) && !value.contains(QLatin1Char('\r'))
        && !value.contains(QChar(0));
}

QString quoteSftpArgument(const QString &value)
{
    QString escaped = value;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QString textFromBytes(const QByteArray &bytes)
{
    return QString::fromLocal8Bit(bytes).trimmed();
}

QProcessEnvironment sftpProcessEnvironment()
{
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C.UTF-8"));
    env.insert(QStringLiteral("LANG"), QStringLiteral("C.UTF-8"));
    return env;
}

QString sftpFailureText(const QByteArray &stdoutData, const QByteArray &stderrData, int exitCode)
{
    QString detail = textFromBytes(stderrData);
    if (detail.isEmpty())
        detail = textFromBytes(stdoutData);
    if (detail.isEmpty())
        detail = QStringLiteral("SFTP 命令失败（退出码 %1）").arg(exitCode);
    return detail;
}

QString parsePwd(const QByteArray &output)
{
    QString result;
    const QStringList lines = QString::fromUtf8(output).trimmed().split(
        QLatin1Char('\n'), ZERMINAL_SKIP_EMPTY_PARTS);
    for (QString line : lines) {
        line = line.trimmed();
        if (line.startsWith(QStringLiteral("sftp>")))
            line = line.mid(5).trimmed();
        if (line.startsWith(QStringLiteral("Remote working directory:")))
            line = line.mid(QStringLiteral("Remote working directory:").size()).trimmed();
        if (line.startsWith(QLatin1Char('/')))
            result = line;
    }
    return result;
}

QString remoteParentPath(const QString &path)
{
    const int slash = path.lastIndexOf(QLatin1Char('/'));
    if (slash < 0)
        return QStringLiteral(".");
    return slash == 0 ? QStringLiteral("/") : path.left(slash);
}

QString remoteBaseName(const QString &path)
{
    const int slash = path.lastIndexOf(QLatin1Char('/'));
    return slash < 0 ? path : path.mid(slash + 1);
}

QString remoteChildPath(const QString &directory, const QString &name)
{
    if (name.startsWith(QLatin1Char('/')))
        return name;
    if (directory.isEmpty() || directory == QLatin1String("/"))
        return QLatin1Char('/') + name;
    if (directory.endsWith(QLatin1Char('/')))
        return directory + name;
    return directory + QLatin1Char('/') + name;
}

bool listingFollowsToDirectory(const QByteArray &output)
{
    const QRegularExpression re(QStringLiteral(
        R"((?:^|\n)\s*([\-dlcbps])[rwxstST\-]{9})"));
    const QRegularExpressionMatch match = re.match(QString::fromUtf8(output));
    return match.hasMatch() && match.captured(1) == QLatin1String("d");
}

QString octalPermissions(quint32 permissions)
{
    return QString::number(static_cast<qulonglong>(permissions & 07777), 8)
        .rightJustified(3, QLatin1Char('0'));
}

quint32 modeFromPermissions(const QString &permissions)
{
    if (permissions.size() < 10)
        return 0;
    const QChar type = permissions.at(0);
    mode_t mode = S_IFREG;
    if (type == QLatin1Char('d'))
        mode = S_IFDIR;
    else if (type == QLatin1Char('l'))
        mode = S_IFLNK;

    static const mode_t bits[] = {
        S_IRUSR, S_IWUSR, S_IXUSR,
        S_IRGRP, S_IWGRP, S_IXGRP,
        S_IROTH, S_IWOTH, S_IXOTH,
    };
    for (int i = 0; i < 9; ++i) {
        const QChar ch = permissions.at(i + 1);
        if (ch == QLatin1Char('r') || ch == QLatin1Char('s') || ch == QLatin1Char('t'))
            mode |= bits[i];
        else if (ch == QLatin1Char('w'))
            mode |= bits[i];
        else if (ch == QLatin1Char('x')
                 || ((ch == QLatin1Char('s') || ch == QLatin1Char('t')) && (i == 2 || i == 5 || i == 8)))
            mode |= bits[i];
        if (i == 2 && (ch == QLatin1Char('s') || ch == QLatin1Char('S')))
            mode |= S_ISUID;
        else if (i == 5 && (ch == QLatin1Char('s') || ch == QLatin1Char('S')))
            mode |= S_ISGID;
        else if (i == 8 && (ch == QLatin1Char('t') || ch == QLatin1Char('T')))
            mode |= S_ISVTX;
    }
    return static_cast<quint32>(mode);
}

quint32 parseMtime(const QString &month, const QString &day, const QString &timeOrYear)
{
    QLocale locale = QLocale::c();
    QDateTime parsed;
    if (timeOrYear.contains(QLatin1Char(':'))) {
        const QString text = QStringLiteral("%1 %2 %3 %4")
                                 .arg(month, day, QString::number(QDate::currentDate().year()),
                                      timeOrYear);
        parsed = locale.toDateTime(text, QStringLiteral("MMM d yyyy HH:mm"));
        if (parsed.isValid() && parsed > QDateTime::currentDateTime().addDays(1))
            parsed = parsed.addYears(-1);
    } else {
        const QString text = QStringLiteral("%1 %2 %3").arg(month, day, timeOrYear);
        parsed = locale.toDateTime(text, QStringLiteral("MMM d yyyy"));
    }
    if (!parsed.isValid())
        return 0;
    return static_cast<quint32>(parsed.toSecsSinceEpoch());
}

SftpEntryList parseListing(const QByteArray &output)
{
    SftpEntryList entries;
    const QRegularExpression re(QStringLiteral(
        R"(^([\-dlcbps])([rwxstST\-]{9})([.+@]?)\s+\S+\s+\S+\s+\S+\s+(\d+)\s+([A-Za-z]{3})\s+(\d{1,2})\s+(\d{1,2}:\d{2}|\d{4})\s+(.+)$)"));
    int start = 0;
    while (start < output.size() && entries.size() < kMaxListingEntries) {
        int end = output.indexOf('\n', start);
        if (end < 0)
            end = output.size();
        const int length = end - start;
        if (length > 0 && length <= kMaxListingLineBytes) {
            QString line = QString::fromUtf8(output.constData() + start, length).trimmed();
            if (!line.isEmpty()) {
                const QRegularExpressionMatch match = re.match(line);
                if (match.hasMatch()) {
                    const QString type = match.captured(1);
                    const QString permissions = match.captured(1) + match.captured(2);
                    QString name = match.captured(8);
                    SftpEntry entry;
                    if (type == QLatin1String("l")) {
                        const int arrow = name.indexOf(QStringLiteral(" -> "));
                        if (arrow >= 0)
                            name = name.left(arrow);
                        entry.isSymlink = true;
                    }
                    // Some sftp versions prefix the requested directory in ls -l output.
                    // Strip the symlink target first, since it can contain slashes too.
                    name = name.section(QLatin1Char('/'), -1);
                    if (!name.isEmpty() && name != QLatin1String(".")
                        && name != QLatin1String("..")) {
                        entry.name = name;
                        entry.size = match.captured(4).toULongLong();
                        entry.permissions = modeFromPermissions(permissions);
                        entry.isDirectory = type == QLatin1String("d");
                        entry.isRegularFile = type == QLatin1String("-");
                        entry.mtime = parseMtime(match.captured(5), match.captured(6),
                                                 match.captured(7));
                        entries.append(entry);
                    }
                }
            }
        }
        if (end >= output.size())
            break;
        start = end + 1;
    }
    return entries;
}

std::shared_ptr<QFile> materializeConfig(const QString &text, QString *error)
{
    auto file = std::make_shared<QTemporaryFile>(
        QDir(QDir::tempPath()).filePath(QStringLiteral("zerminal-sftp-XXXXXX")));
    file->setAutoRemove(true);
    if (!file->open()) {
        if (error)
            *error = QStringLiteral("无法创建临时 SFTP 配置：%1").arg(file->errorString());
        return nullptr;
    }
    if (!file->setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
        if (error)
            *error = QStringLiteral("无法设置临时 SFTP 配置权限：%1").arg(file->errorString());
        file->close();
        return nullptr;
    }
    const QByteArray bytes = text.toUtf8();
    if (file->write(bytes) != bytes.size() || !file->flush()) {
        if (error)
            *error = QStringLiteral("无法写入临时 SFTP 配置：%1").arg(file->errorString());
        return nullptr;
    }
    file->close();
    return file;
}

class Libssh2SftpClient : public SftpClient {
public:
    Libssh2SftpClient(const SftpLaunchSpec &spec, SftpPromptHandler handler, QObject *parent)
        : SftpClient(parent)
        , spec_(spec)
        , plan_(spec.builtinPlan)
        , backend_(new BuiltinSshBackend(this))
    {
        backend_->setPromptHandler(std::move(handler));
        reconnectTimer_ = new QTimer(this);
        reconnectTimer_->setSingleShot(true);
        connect(reconnectTimer_, &QTimer::timeout, this,
                [this]() { reconnectTimerFired(); });
        connect(backend_, &BuiltinSshBackend::sftpReady, this,
                [this](const QString &home) { handleSftpReady(home); });
        connect(backend_, &BuiltinSshBackend::sftpDirectoryListed, this,
                [this](const QString &path, const SftpEntryList &entries, const QString &error) {
                    handleListFinished(path, entries, error);
                });
        connect(backend_, &BuiltinSshBackend::sftpPathResolved, this,
                [this](const QString &path, bool isDirectory, const QString &error) {
                    emit symlinkResolved(path, isDirectory, error);
                });
        connect(backend_, &BuiltinSshBackend::sftpTransferProgress, this,
                [this](const QString &local, const QString &remote, qint64 done, qint64 total) {
                    emit transferProgress(local, remote, done, total);
                });
        connect(backend_, &BuiltinSshBackend::sftpTransferFinished, this,
                [this](bool success, const QString &local, const QString &remote,
                       const QString &error) {
                    handleTransferFinished(success, local, remote, error);
                });
        connect(backend_, &BuiltinSshBackend::sftpTransferRetrying, this,
                [this](const QString &local, const QString &remote, int attempt,
                       int maxAttempts, const QString &error) {
                    emit transferRetrying(local, remote, attempt, maxAttempts, error);
                });
        connect(backend_, &BuiltinSshBackend::sftpOperationFinished, this,
                [this](const QString &action, bool success, const QString &path,
                       const QString &error) {
                    if (action == QLatin1String("unlink")
                        && staleRemoteTemps_.contains(path)) {
                        if (success || !isTransientSftpConnectionError(error))
                            staleRemoteTemps_.removeAll(path);
                        if (!success && isTransientSftpConnectionError(error)
                            && spec_.autoReconnect && !stopping_
                            && !reconnectActive_) {
                            saveCurrentListForReconnect();
                            saveCurrentTransferForReconnect();
                            saveCurrentMkdirForReconnect();
                            beginReconnect(error);
                        }
                        return;
                    }
                    if (action == QLatin1String("mkdir")) {
                        if (!mkdirActive_ || currentMkdir_ != path)
                            return;
                        if (!success && isTransientSftpConnectionError(error)
                            && spec_.autoReconnect && !stopping_) {
                            const QString retryPath = currentMkdir_;
                            currentMkdir_.clear();
                            mkdirActive_ = false;
                            mkdirQueue_.prepend(retryPath);
                            saveCurrentListForReconnect();
                            saveCurrentTransferForReconnect();
                            beginReconnect(error);
                            return;
                        }
                        currentMkdir_.clear();
                        mkdirActive_ = false;
                        emit operationFinished(action, success, path, error);
                        startNextMkdir();
                        return;
                    }
                    emit operationFinished(action, success, path, error);
                    if (!success && isTransientSftpConnectionError(error)
                        && spec_.autoReconnect && !stopping_ && !reconnectActive_) {
                        saveCurrentListForReconnect();
                        saveCurrentTransferForReconnect();
                        saveCurrentMkdirForReconnect();
                        beginReconnect(error);
                    }
                });
        connect(backend_, &BuiltinSshBackend::finished, this,
                [this](int, bool, const QString &message) {
                    handleBackendFinished(message);
                });
        connect(backend_, &BuiltinSshBackend::stopped, this,
                [this]() { handleBackendStopped(); });
    }

    bool start(QString *error) override
    {
        if (error)
            error->clear();
        if (backend_->isRunning()) {
            if (error)
                *error = QStringLiteral("内置 SSH 连接仍在进行中");
            return false;
        }
        stopping_ = false;
        resetReconnectState();
        everReady_ = false;
        homePath_.clear();
        clearPendingTransferTemps();
        transferQueue_.clear();
        currentTransfer_.reset();
        listQueue_.clear();
        currentList_.reset();
        listActive_ = false;
        mkdirQueue_.clear();
        currentMkdir_.clear();
        mkdirActive_ = false;
        return backend_->startSftp(plan_, error);
    }

    void stop() override
    {
        stopping_ = true;
        resetReconnectState();
        clearPendingTransferTemps();
        transferQueue_.clear();
        currentTransfer_.reset();
        listQueue_.clear();
        currentList_.reset();
        listActive_ = false;
        mkdirQueue_.clear();
        currentMkdir_.clear();
        mkdirActive_ = false;
        everReady_ = false;
        connected_ = false;
        backend_->stop();
    }

    bool reconnect(QString *error) override
    {
        if (error)
            error->clear();
        if (stopping_) {
            if (error)
                *error = QStringLiteral("SFTP 会话已停止");
            return false;
        }
        if (!everReady_ && !backend_->isRunning())
            return start(error);
        reconnectActive_ = true;
        reconnectPending_ = true;
        reconnectStarting_ = false;
        backendStopWait_ = false;
        reconnectAttempt_ = 0;
        reconnectAnnounced_ = everReady_;
        lastConnectionError_ = QStringLiteral("手动重新连接");
        if (backend_->isRunning()) {
            backendStopWait_ = true;
            backend_->stop();
        } else {
            reconnectTimerFired();
        }
        return true;
    }

    void updateLaunchSpec(const SftpLaunchSpec &spec) override
    {
        spec_ = spec;
        plan_ = spec.builtinPlan;
        if (reconnectActive_ && reconnectPending_ && !backendStopWait_
            && !reconnectStarting_ && reconnectTimer_ && reconnectTimer_->isActive()) {
            reconnectTimer_->start(0);
        }
    }

    void cancelTransfers() override
    {
        while (!transferQueue_.isEmpty()) {
            const PendingTransfer pending = transferQueue_.dequeue();
            emit transferFinished(false, pending.localPath, pending.remotePath,
                                  QStringLiteral("传输已取消"));
        }
        if (currentTransfer_) {
            if (backend_->isRunning()) {
                backend_->cancelSftpTransfers();
            } else {
                const PendingTransfer pending = *currentTransfer_;
                currentTransfer_.reset();
                emit transferFinished(false, pending.localPath, pending.remotePath,
                                      QStringLiteral("传输已取消"));
            }
        }
    }

    void listDirectory(const QString &path, bool resolveSymlinks) override
    {
        listQueue_.enqueue(PendingList{path, resolveSymlinks});
        startNextList();
    }
    void resolveSymlink(const QString &path) override { backend_->resolveSftpPath(path); }
    void uploadFile(const QString &localPath, const QString &remotePath,
                    bool allowOverwrite) override
    {
        PendingTransfer pending;
        pending.upload = true;
        pending.localPath = localPath;
        pending.remotePath = remotePath;
        pending.allowOverwrite = allowOverwrite;
        pending.tempPath = transferTempPath(remotePath);
        transferQueue_.enqueue(pending);
        startNextTransfer();
    }
    void downloadFile(const QString &remotePath, const QString &localPath, qint64 totalSize,
                      bool allowOverwrite) override
    {
        PendingTransfer pending;
        pending.totalSize = totalSize;
        pending.localPath = localPath;
        pending.remotePath = remotePath;
        pending.allowOverwrite = allowOverwrite;
        pending.tempPath = transferTempPath(localPath);
        transferQueue_.enqueue(pending);
        startNextTransfer();
    }
    void createDirectory(const QString &path) override
    {
        mkdirQueue_.enqueue(path);
        startNextMkdir();
    }
    void removeFile(const QString &path) override { backend_->removeSftpFile(path); }
    void removeDirectory(const QString &path) override { backend_->removeSftpDirectory(path); }
    void renamePath(const QString &sourcePath, const QString &destinationPath) override
    {
        backend_->renameSftpPath(sourcePath, destinationPath);
    }
    void chmodPath(const QString &path, quint32 mode) override
    {
        backend_->chmodSftpPath(path, mode);
    }

private:
    struct PendingTransfer {
        bool upload = false;
        QString localPath;
        QString remotePath;
        qint64 totalSize = -1;
        bool allowOverwrite = false;
        QString tempPath;
        bool resume = false;
    };

    struct PendingList {
        QString path;
        bool resolveSymlinks = true;
    };

    void resetReconnectState()
    {
        if (reconnectTimer_)
            reconnectTimer_->stop();
        reconnectActive_ = false;
        reconnectPending_ = false;
        reconnectStarting_ = false;
        backendStopWait_ = false;
        reconnectAttempt_ = 0;
        reconnectAnnounced_ = false;
        connected_ = false;
        lastConnectionError_.clear();
    }

    void handleSftpReady(const QString &homePath)
    {
        connected_ = true;
        const bool recovered = everReady_;
        everReady_ = true;
        homePath_ = homePath;
        reconnectActive_ = false;
        reconnectPending_ = false;
        reconnectStarting_ = false;
        backendStopWait_ = false;
        reconnectAttempt_ = 0;
        reconnectAnnounced_ = false;
        reconnectTimer_->stop();
        if (recovered)
            emit connectionRecovered(homePath);
        else
            emit ready(homePath);
        startNextMkdir();
        startNextList();
        startNextTransfer();
        startStaleRemoteCleanup();
    }

    void startNextList()
    {
        if (stopping_ || !connected_ || listActive_ || currentList_
            || listQueue_.isEmpty()) {
            return;
        }
        currentList_ = listQueue_.dequeue();
        listActive_ = true;
        backend_->listSftpDirectory(currentList_->path, currentList_->resolveSymlinks);
    }

    void startNextMkdir()
    {
        if (stopping_ || !connected_ || mkdirActive_ || mkdirQueue_.isEmpty())
            return;
        currentMkdir_ = mkdirQueue_.dequeue();
        mkdirActive_ = true;
        backend_->createSftpDirectory(currentMkdir_);
    }

    void handleListFinished(const QString &path, const SftpEntryList &entries,
                            const QString &error)
    {
        if (!currentList_ || currentList_->path != path)
            return;
        const PendingList request = *currentList_;
        currentList_.reset();
        listActive_ = false;
        if (!error.isEmpty() && isTransientSftpConnectionError(error)
            && spec_.autoReconnect && !stopping_) {
            listQueue_.prepend(request);
            saveCurrentTransferForReconnect();
            saveCurrentMkdirForReconnect();
            beginReconnect(error);
            return;
        }
        emit directoryListed(path, entries, error);
        startNextList();
    }

    void startNextTransfer()
    {
        if (stopping_ || !connected_ || currentTransfer_ || transferQueue_.isEmpty())
            return;
        currentTransfer_ = transferQueue_.dequeue();
        const PendingTransfer pending = *currentTransfer_;
        if (pending.upload) {
            backend_->uploadSftpFile(pending.localPath, pending.remotePath,
                                     pending.allowOverwrite, pending.tempPath,
                                     pending.resume, true);
        } else {
            backend_->downloadSftpFile(pending.remotePath, pending.localPath,
                                       pending.allowOverwrite, pending.tempPath,
                                       pending.resume, true);
        }
    }

    void handleTransferFinished(bool success, const QString &localPath,
                                const QString &remotePath, const QString &error)
    {
        if (!currentTransfer_ || currentTransfer_->localPath != localPath
            || currentTransfer_->remotePath != remotePath) {
            return;
        }
        PendingTransfer finished = *currentTransfer_;
        currentTransfer_.reset();
        if (success) {
            emit transferFinished(true, localPath, remotePath, QString());
            startNextTransfer();
            return;
        }
        if (!error.isEmpty() && isTransientSftpConnectionError(error)
            && spec_.autoReconnect && !stopping_) {
            finished.resume = true;
            transferQueue_.prepend(finished);
            saveCurrentListForReconnect();
            saveCurrentMkdirForReconnect();
            beginReconnect(error);
            return;
        }
        emit transferFinished(false, localPath, remotePath, error);
        startNextTransfer();
    }

    void saveCurrentListForReconnect()
    {
        if (!currentList_)
            return;
        listQueue_.prepend(*currentList_);
        currentList_.reset();
        listActive_ = false;
    }

    void saveCurrentMkdirForReconnect()
    {
        if (!mkdirActive_ || currentMkdir_.isEmpty())
            return;
        mkdirQueue_.prepend(currentMkdir_);
        currentMkdir_.clear();
        mkdirActive_ = false;
    }

    void rememberStaleRemoteTemps()
    {
        auto add = [this](const PendingTransfer &pending) {
            if (pending.upload && !pending.tempPath.isEmpty()
                && !staleRemoteTemps_.contains(pending.tempPath)) {
                staleRemoteTemps_.append(pending.tempPath);
            }
        };
        if (currentTransfer_)
            add(*currentTransfer_);
        for (const PendingTransfer &pending : transferQueue_)
            add(pending);
    }

    void startStaleRemoteCleanup()
    {
        if (stopping_ || !connected_ || staleRemoteTemps_.isEmpty())
            return;
        const QStringList paths = staleRemoteTemps_;
        for (const QString &path : paths)
            backend_->removeSftpFile(path);
    }

    void saveCurrentTransferForReconnect()
    {
        if (!currentTransfer_)
            return;
        PendingTransfer pending = *currentTransfer_;
        pending.resume = true;
        transferQueue_.prepend(pending);
        currentTransfer_.reset();
    }

    void beginReconnect(const QString &reason)
    {
        if (stopping_)
            return;
        if (!reconnectActive_) {
            reconnectActive_ = true;
            lastConnectionError_ = reason;
            if (everReady_ && !reconnectAnnounced_) {
                reconnectAnnounced_ = true;
                emit connectionLost(reason);
            }
        }
        connected_ = false;
        reconnectPending_ = true;
        reconnectStarting_ = false;
        if (!spec_.autoReconnect) {
            finalizeConnection(lastConnectionError_);
            return;
        }
        if (backend_->isRunning()) {
            backendStopWait_ = true;
            backend_->stop();
        } else {
            backendStopWait_ = false;
            scheduleReconnectAttempt();
        }
    }

    void scheduleReconnectAttempt()
    {
        if (stopping_ || !reconnectActive_)
            return;
        const int maxAttempts = qMax(1, spec_.reconnectMaxAttempts);
        if (reconnectAttempt_ >= maxAttempts) {
            finalizeConnection(lastConnectionError_);
            return;
        }
        ++reconnectAttempt_;
        const int base = qMax(1, spec_.reconnectIntervalMs);
        int delay = base;
        for (int i = 1; i < reconnectAttempt_ && delay < 60000; ++i)
            delay = qMin(60000, delay * 2);
        reconnectPending_ = true;
        emit reconnectScheduled(reconnectAttempt_, maxAttempts, delay,
                                lastConnectionError_);
        reconnectTimer_->start(delay);
    }

    void reconnectTimerFired()
    {
        if (stopping_ || !reconnectActive_)
            return;
        if (backend_->isRunning()) {
            backendStopWait_ = true;
            backend_->stop();
            return;
        }
        reconnectPending_ = false;
        reconnectStarting_ = true;
        QString error;
        if (!backend_->startSftp(plan_, &error)) {
            reconnectStarting_ = false;
            lastConnectionError_ = error;
            reconnectPending_ = true;
            scheduleReconnectAttempt();
        }
    }

    void handleBackendStopped()
    {
        if (stopping_ || !reconnectActive_ || !backendStopWait_)
            return;
        backendStopWait_ = false;
        scheduleReconnectAttempt();
    }

    void handleBackendFinished(const QString &message)
    {
        if (stopping_)
            return;
        connected_ = false;
        if (reconnectActive_) {
            reconnectStarting_ = false;
            lastConnectionError_ = message;
            if (isTransientSftpConnectionError(message) && spec_.autoReconnect) {
                reconnectPending_ = true;
                scheduleReconnectAttempt();
            } else {
                finalizeConnection(message);
            }
            return;
        }
        saveCurrentListForReconnect();
        saveCurrentTransferForReconnect();
        saveCurrentMkdirForReconnect();
        if (isTransientSftpConnectionError(message) && spec_.autoReconnect) {
            beginReconnect(message);
        } else {
            finalizeConnection(message);
        }
    }

    void clearPendingTransferTemps()
    {
        if (currentTransfer_ && !currentTransfer_->upload)
            QFile::remove(currentTransfer_->tempPath);
        for (const PendingTransfer &pending : transferQueue_) {
            if (!pending.upload)
                QFile::remove(pending.tempPath);
        }
    }

    void finalizeConnection(const QString &message)
    {
        if (reconnectTimer_)
            reconnectTimer_->stop();
        reconnectActive_ = false;
        reconnectPending_ = false;
        reconnectStarting_ = false;
        backendStopWait_ = false;
        connected_ = false;
        reconnectAttempt_ = 0;
        reconnectAnnounced_ = false;
        if (backend_->isRunning())
            backend_->stop();
        rememberStaleRemoteTemps();
        clearPendingTransferTemps();
        transferQueue_.clear();
        currentTransfer_.reset();
        listQueue_.clear();
        currentList_.reset();
        listActive_ = false;
        mkdirQueue_.clear();
        currentMkdir_.clear();
        mkdirActive_ = false;
        emit connectionClosed(message);
    }

    SftpLaunchSpec spec_;
    BuiltinSshPlan plan_;
    BuiltinSshBackend *backend_ = nullptr;
    QQueue<PendingTransfer> transferQueue_;
    std::optional<PendingTransfer> currentTransfer_;
    QQueue<PendingList> listQueue_;
    std::optional<PendingList> currentList_;
    bool listActive_ = false;
    QQueue<QString> mkdirQueue_;
    QString currentMkdir_;
    bool mkdirActive_ = false;
    QStringList staleRemoteTemps_;
    bool connected_ = false;
    bool everReady_ = false;
    QString homePath_;
    bool stopping_ = false;
    bool reconnectActive_ = false;
    bool reconnectPending_ = false;
    bool reconnectStarting_ = false;
    bool backendStopWait_ = false;
    bool reconnectAnnounced_ = false;
    int reconnectAttempt_ = 0;
    QString lastConnectionError_;
    QTimer *reconnectTimer_ = nullptr;
};

class SystemSftpClient : public SftpClient {
public:
    explicit SystemSftpClient(const SftpLaunchSpec &spec, QObject *parent = nullptr)
        : SftpClient(parent)
        , spec_(spec)
    {
        transferTimer_ = new QTimer(this);
        transferTimer_->setInterval(300);
        connect(transferTimer_, &QTimer::timeout, this,
                [this]() { pollTransferProgress(); });
        reconnectTimer_ = new QTimer(this);
        reconnectTimer_->setSingleShot(true);
        connect(reconnectTimer_, &QTimer::timeout, this, [this]() {
            reconnectTimerFired();
        });
    }
    ~SystemSftpClient() override { stop(); }

    bool start(QString *error) override
    {
        if (error)
            error->clear();
        if (started_) {
            if (error)
                *error = QStringLiteral("SFTP 会话已经启动");
            return false;
        }
        QString program = spec_.sftpProgram;
        if (program.isEmpty())
            program = QStandardPaths::findExecutable(QStringLiteral("sftp"));
        if (program.isEmpty()) {
            if (error)
                *error = QStringLiteral("未找到 sftp 命令，请先安装 OpenSSH 客户端");
            return false;
        }

        SshBuildOptions options;
        options.inheritOpenSshConfig = true;
        options.systemConfigPath = QStringLiteral("/etc/ssh/ssh_config");
        const QString userConfig = QDir(QDir::homePath()).filePath(QStringLiteral(".ssh/config"));
        if (QFileInfo::exists(userConfig) && QFileInfo(userConfig).isFile())
            options.userConfigPath = userConfig;
        options.sftp = true;
        options.controlPath = spec_.controlPath.isEmpty()
            ? SshCommandBuilder::sharedControlPath(spec_.profile, spec_.jumpHosts)
            : spec_.controlPath;
        options.reuseControlMaster = true;
        options.knownHostsPath = spec_.knownHostsPath;

        const SshBuildResult build = SshCommandBuilder::build(
            spec_.profile, spec_.jumpHosts, spec_.sshSettings, program, options);
        if (!build.ok) {
            if (error)
                *error = build.error;
            return false;
        }
        QStringList args = build.args;
        if (args.isEmpty()) {
            if (error)
                *error = QStringLiteral("生成 SFTP 命令失败");
            return false;
        }
        const QString target = args.takeLast();
        QString separator;
        if (!args.isEmpty() && args.last() == QLatin1String("--"))
            separator = args.takeLast();
        args.append(QStringList{QStringLiteral("-b"), QStringLiteral("-"),
                                QStringLiteral("-o"), QStringLiteral("BatchMode=yes")});
        if (build.usesConfigFile) {
            QString configError;
            configFile_ = materializeConfig(build.configText, &configError);
            if (!configFile_) {
                if (error)
                    *error = configError;
                return false;
            }
            args.prepend(configFile_->fileName());
            args.prepend(QStringLiteral("-F"));
        }
        if (!separator.isEmpty())
            args.append(separator);
        args.append(target);

        program_ = program;
        args_ = args;
        started_ = true;
        stopping_ = false;
        reconnectPending_ = false;
        reconnectTimer_->stop();
        reconnectAttempt_ = 0;
        reconnectAnnounced_ = false;
        everReady_ = false;
        homePath_.clear();
        queue_.clear();
        queue_.enqueue(Job{JobType::Pwd, QString(), QString(), QString()});
        runNext();
        return true;
    }

    bool reconnect(QString *error) override
    {
        if (error)
            error->clear();
        if (!started_)
            return start(error);
        if (reconnectPending_) {
            reconnectAttempt_ = 0;
            reconnectTimer_->start(0);
        }
        return true;
    }

    void updateLaunchSpec(const SftpLaunchSpec &spec) override
    {
        spec_ = spec;
        if (reconnectPending_ && reconnectTimer_)
            reconnectTimer_->start(0);
    }

    void stop() override
    {
        if (stopping_)
            return;
        reconnectPending_ = false;
        if (reconnectTimer_)
            reconnectTimer_->stop();
        reconnectAttempt_ = 0;
        reconnectAnnounced_ = false;
        everReady_ = false;
        QStringList canceledDownloadTemps;
        auto collectDownloadTemp = [&canceledDownloadTemps](const QString &path) {
            if (!path.isEmpty() && !canceledDownloadTemps.contains(path))
                canceledDownloadTemps.append(path);
        };
        if (currentJob_.type == JobType::Download && jobActive_) {
            collectDownloadTemp(currentJob_.tempLocalPath);
            currentJob_.tempLocalPath.clear();
            currentJob_.downloadCommandSent = false;
        }

        const bool canCleanRemote = started_ && !program_.isEmpty();
        QStringList remoteTemps;
        auto collectJobTemp = [&remoteTemps](const Job &job) {
            QString path;
            if (job.type == JobType::UploadPut || job.type == JobType::UploadCheck
                || job.type == JobType::UploadRename) {
                path = job.tempRemotePath;
            } else if (job.type == JobType::CleanupTemp) {
                path = job.path;
            }
            if (!path.isEmpty() && !remoteTemps.contains(path))
                remoteTemps.append(path);
        };
        if (process_ || jobActive_)
            collectJobTemp(currentJob_);
        for (const Job &job : queue_) {
            collectJobTemp(job);
            if (job.type == JobType::Download)
                collectDownloadTemp(job.tempLocalPath);
        }
        jobActive_ = false;

        stopping_ = true;
        started_ = false;
        queue_.clear();
        processStdout_.clear();
        processStderr_.clear();
        pollOutput_.clear();
        stopTransferMonitor();
        if (currentJob_.type == JobType::UploadStage && stageState_) {
            int phase = stageState_->phase.load();
            if (phase == static_cast<int>(LocalStagePhase::Running)) {
                int expected = phase;
                if (!stageState_->phase.compare_exchange_strong(
                        expected, static_cast<int>(LocalStagePhase::Cancelled))) {
                    phase = expected;
                } else {
                    phase = static_cast<int>(LocalStagePhase::Cancelled);
                }
            }
            // Once HandedOff is observed the worker has closed both files and
            // will not touch the path again.  In every other phase the worker
            // remains the sole owner of the final unlink.
            if (phase == static_cast<int>(LocalStagePhase::HandedOff))
                QFile::remove(currentJob_.stagedLocalPath);
        }
        if (stageWatcher_) {
            stageWatcher_->disconnect(this);
            stageWatcher_->deleteLater();
            stageWatcher_ = nullptr;
        }
        if (listParseWatcher_) {
            listParseWatcher_->disconnect(this);
            listParseWatcher_->deleteLater();
            listParseWatcher_ = nullptr;
        }
        stageInProgress_ = false;
        stageState_.reset();
        if (process_) {
            QProcess *proc = process_;
            process_ = nullptr;
            QObject::disconnect(proc, nullptr, this, nullptr);
            std::function<void()> cleanup;
            if (!canceledDownloadTemps.isEmpty()) {
                cleanup = [canceledDownloadTemps]() {
                    for (const QString &temp : canceledDownloadTemps)
                        QFile::remove(temp);
                };
            }
            finishKilledProcess(proc, shutdownStopWaitMs(1000), std::move(cleanup));
        } else {
            for (const QString &temp : canceledDownloadTemps)
                QFile::remove(temp);
        }
        for (const QString &stage : localUploadStages_)
            QFile::remove(stage);
        localUploadStages_.clear();

        if (canCleanRemote && !remoteTemps.isEmpty()) {
            for (const QString &path : remoteTemps) {
                if (!pendingRemoteCleanupPaths_.contains(path))
                    pendingRemoteCleanupPaths_.append(path);
            }
            QPointer<SystemSftpClient> self(this);
            scheduleRemoteCleanup(remoteTemps, [self, remoteTemps](bool success) {
                if (!self || !success)
                    return;
                for (const QString &path : remoteTemps)
                    self->pendingRemoteCleanupPaths_.removeAll(path);
            });
        }
        configFile_.reset();
    }

    void cancelTransfers() override
    {
        if (stopping_)
            return;
        transferCancelUpTo_ = nextTransferId_;
        const quint64 currentTransferId =
            (jobActive_ && currentJob_.transferId != 0
             && currentJob_.transferId <= transferCancelUpTo_)
            ? currentJob_.transferId : 0;
        QQueue<Job> remaining;
        QSet<quint64> canceledQueuedIds;
        QStringList canceledRemoteTemps;
        while (!queue_.isEmpty()) {
            Job job = queue_.dequeue();
            if (job.transferId == 0 || job.transferId > transferCancelUpTo_) {
                remaining.enqueue(job);
                continue;
            }
            if (job.transferId == currentTransferId)
                continue;
            if (!job.stagedLocalPath.isEmpty()
                && localUploadStages_.contains(job.stagedLocalPath)) {
                QFile::remove(job.stagedLocalPath);
                localUploadStages_.remove(job.stagedLocalPath);
            }
            if (job.type == JobType::Download && !job.tempLocalPath.isEmpty())
                QFile::remove(job.tempLocalPath);
            if ((job.type == JobType::UploadPut || job.type == JobType::UploadCheck
                 || job.type == JobType::UploadRename)
                && !job.tempRemotePath.isEmpty()
                && !canceledRemoteTemps.contains(job.tempRemotePath)) {
                canceledRemoteTemps.append(job.tempRemotePath);
            }
            if (!canceledQueuedIds.contains(job.transferId)) {
                canceledQueuedIds.insert(job.transferId);
                const QString localPath = job.localPath;
                const QString remotePath = job.remotePath;
                QTimer::singleShot(0, this, [this, localPath, remotePath]() {
                    emit transferFinished(false, localPath, remotePath,
                                          QStringLiteral("传输已取消"));
                });
            }
        }
        queue_ = remaining;
        if (!canceledRemoteTemps.isEmpty())
            scheduleRemoteCleanup(canceledRemoteTemps);

        if (jobActive_ && currentJob_.transferId != 0
            && currentJob_.transferId <= transferCancelUpTo_) {
            if (currentJob_.type == JobType::UploadStage) {
                if (stageState_) {
                    int expected = static_cast<int>(LocalStagePhase::Running);
                    stageState_->phase.compare_exchange_strong(
                        expected, static_cast<int>(LocalStagePhase::Cancelled));
                }
            } else if (process_) {
                process_->kill();
            }
        }
        if (!jobActive_ && !process_ && !stageInProgress_)
            runNext();
    }

    void scheduleRemoteCleanup(const QStringList &paths,
                               std::function<void(bool)> done = {})
    {
        if (paths.isEmpty() || program_.isEmpty())
            return;
        struct CleanupState {
            QStringList paths;
            std::function<void(bool)> done;
            std::shared_ptr<QFile> config;
            int offset = 0;
            bool allOk = true;
            std::function<void(const std::shared_ptr<CleanupState> &)> startNext;
        };
        auto state = std::make_shared<CleanupState>();
        state->paths = paths;
        state->done = std::move(done);
        state->config = configFile_;
        g_pendingRemoteCleanups.fetch_add(1);
        const QString program = program_;
        const QStringList args = args_;
        state->startNext = [program, args](const std::shared_ptr<CleanupState> &current) {
            if (!current)
                return;
            if (current->offset >= current->paths.size()) {
                g_pendingRemoteCleanups.fetch_sub(1);
                auto done = std::move(current->done);
                current->done = {};
                if (done)
                    done(current->allOk);
                return;
            }
            constexpr int kPathsPerBatch = 200;
            const int offset = current->offset;
            const int end = qMin(offset + kPathsPerBatch, current->paths.size());
            current->offset = end;
            QByteArray batch;
            for (int i = offset; i < end; ++i) {
                batch += QStringLiteral("-rm %1\n")
                             .arg(quoteSftpArgument(current->paths.at(i))).toUtf8();
            }
            auto *cleanup = new QProcess(QCoreApplication::instance());
            const auto completed = std::make_shared<std::atomic<bool>>(false);
            auto finishChunk = [current, cleanup, completed](bool success) {
                if (completed->exchange(true))
                    return;
                if (!success)
                    current->allOk = false;
                cleanup->deleteLater();
                if (current->offset < current->paths.size()) {
                    QTimer::singleShot(0, QCoreApplication::instance(),
                                       [current]() {
                                           if (current->offset < current->paths.size()
                                               && current->startNext) {
                                               current->startNext(current);
                                           }
                                       });
                } else {
                    g_pendingRemoteCleanups.fetch_sub(1);
                    auto done = std::move(current->done);
                    current->done = {};
                    if (done)
                        done(current->allOk);
                }
            };
            cleanup->setProcessChannelMode(QProcess::SeparateChannels);
            cleanup->setStandardOutputFile(QProcess::nullDevice());
            cleanup->setStandardErrorFile(QProcess::nullDevice());
            cleanup->setProcessEnvironment(sftpProcessEnvironment());
            connect(cleanup, &QProcess::started, cleanup, [cleanup, batch]() {
                cleanup->write(batch);
                cleanup->closeWriteChannel();
            });
            connect(cleanup, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                    cleanup, [finishChunk](int exitCode, QProcess::ExitStatus status) {
                        finishChunk(status == QProcess::NormalExit && exitCode == 0);
                    });
            connect(cleanup, &QProcess::errorOccurred, cleanup,
                    [finishChunk](QProcess::ProcessError error) {
                        if (error == QProcess::FailedToStart)
                            finishChunk(false);
                    });
            QTimer::singleShot(5000, cleanup, [cleanup]() {
                if (cleanup->state() != QProcess::NotRunning)
                    cleanup->kill();
            });
            cleanup->start(program, args);
        };
        state->startNext(state);
    }

    void retryPendingRemoteCleanup()
    {
        if (pendingRemoteCleanupPaths_.isEmpty() || program_.isEmpty())
            return;
        const QStringList paths = pendingRemoteCleanupPaths_;
        QPointer<SystemSftpClient> self(this);
        scheduleRemoteCleanup(paths, [self, paths](bool success) {
            if (!self || !success)
                return;
            for (const QString &path : paths)
                self->pendingRemoteCleanupPaths_.removeAll(path);
        });
    }

    void listDirectory(const QString &path, bool resolveSymlinks) override
    {
        Job job;
        job.type = JobType::List;
        job.path = path;
        job.resolveSymlinks = resolveSymlinks;
        enqueue(job);
    }
    void resolveSymlink(const QString &path) override
    {
        Job job;
        job.type = JobType::ResolveSymlink;
        job.path = path;
        enqueue(job);
    }
    void uploadFile(const QString &localPath, const QString &remotePath,
                    bool allowOverwrite) override
    {
        Job job;
        job.transferId = ++nextTransferId_;
        job.localPath = localPath;
        job.remotePath = remotePath;
        job.allowOverwrite = allowOverwrite;
        job.tempRemotePath = transferTempPath(remotePath);
        job.type = JobType::UploadStage;
        job.stagedLocalPath = transferTempPath(
            QDir(QDir::tempPath()).filePath(QStringLiteral("zerminal-upload")));
        enqueue(job);
    }
    void downloadFile(const QString &remotePath, const QString &localPath, qint64 totalSize,
                      bool allowOverwrite) override
    {
        Job job;
        job.transferId = ++nextTransferId_;
        job.type = JobType::Download;
        job.localPath = localPath;
        job.remotePath = remotePath;
        job.allowOverwrite = allowOverwrite;
        job.totalSize = totalSize;
        job.tempLocalPath = transferTempPath(localPath);
        enqueue(job);
    }
    void createDirectory(const QString &path) override
    {
        enqueue(Job{JobType::Mkdir, path, QString(), QString()});
    }
    void removeFile(const QString &path) override
    {
        enqueue(Job{JobType::Unlink, path, QString(), QString()});
    }
    void removeDirectory(const QString &path) override
    {
        enqueue(Job{JobType::Rmdir, path, QString(), QString()});
    }
    void renamePath(const QString &sourcePath, const QString &destinationPath) override
    {
        enqueue(Job{JobType::RenameCheck, sourcePath, QString(), destinationPath});
    }
    void chmodPath(const QString &path, quint32 mode) override
    {
        Job job;
        job.type = JobType::Chmod;
        job.path = path;
        job.targetMode = octalPermissions(mode);
        enqueue(job);
    }

private:
    enum class JobType {
        Pwd,
        List,
        ResolveSymlinks,
        ResolveSymlink,
        UploadStage,
        UploadPut,
        UploadCheck,
        UploadRename,
        Download,
        Mkdir,
        MkdirCheck,
        Unlink,
        Rmdir,
        Chmod,
        RenameCheck,
        Rename,
        CleanupTemp,
    };
    struct Job {
        JobType type = JobType::Pwd;
        QString path;
        QString localPath;
        QString remotePath;
        qint64 totalSize = -1;
        QString tempLocalPath;
        QString tempRemotePath;
        bool allowOverwrite = false;
        bool resolveSymlinks = true;
        bool downloadCommandSent = false;
        bool resumeTransfer = false;
        QString sourceMode;
        QString stagedLocalPath;
        QString targetMode;
        SftpEntryList listEntries;
        QStringList symlinkPaths;
        QVector<int> symlinkEntryIndexes;
        int symlinkIndex = 0;
        quint64 transferId = 0;
        int transferRetry = 0;
        bool reconnectProbe = false;
        bool reportTransferAfterCleanup = false;
    };

    void enqueue(const Job &job)
    {
        if (!started_ || stopping_) {
            emitFailure(job, QStringLiteral("SFTP 会话尚未连接"));
            return;
        }
        if (!batchSafe(job.path) || !batchSafe(job.localPath) || !batchSafe(job.remotePath)) {
            emitFailure(job, QStringLiteral("路径包含非法字符"));
            return;
        }
        queue_.enqueue(job);
        runNext();
    }

    void emitFailure(const Job &job, const QString &message)
    {
        switch (job.type) {
        case JobType::Pwd:
            emit connectionClosed(message);
            break;
        case JobType::List:
        case JobType::ResolveSymlinks:
            emit directoryListed(job.path, SftpEntryList(), message);
            break;
        case JobType::ResolveSymlink:
            emit symlinkResolved(job.path, false, message);
            break;
        case JobType::UploadStage:
        case JobType::UploadPut:
        case JobType::UploadCheck:
        case JobType::UploadRename:
        case JobType::Download:
            emit transferFinished(false, job.localPath, job.remotePath, message);
            break;
        case JobType::Mkdir:
            emit operationFinished(QStringLiteral("mkdir"), false, job.path, message);
            break;
        case JobType::MkdirCheck:
            emit operationFinished(QStringLiteral("mkdir"), false, job.path, message);
            break;
        case JobType::Unlink:
            emit operationFinished(QStringLiteral("unlink"), false, job.path, message);
            break;
        case JobType::Rmdir:
            emit operationFinished(QStringLiteral("rmdir"), false, job.path, message);
            break;
        case JobType::Chmod:
            emit operationFinished(QStringLiteral("chmod"), false, job.path, message);
            break;
        case JobType::RenameCheck:
        case JobType::Rename:
            emit operationFinished(QStringLiteral("rename"), false, job.path, message);
            break;
        case JobType::CleanupTemp:
            break;
        }
    }

    QString batchCommand(const Job &job) const
    {
        switch (job.type) {
        case JobType::Pwd:
            return QStringLiteral("pwd\n");
        case JobType::List:
            return QStringLiteral("ls -la %1\n").arg(quoteSftpArgument(job.path));
        case JobType::ResolveSymlinks:
            return QStringLiteral("ls -la %1\n")
                .arg(quoteSftpArgument(job.symlinkPaths.at(job.symlinkIndex)));
        case JobType::ResolveSymlink:
            return QStringLiteral("ls -la %1\n").arg(quoteSftpArgument(job.path));
        case JobType::UploadStage:
            return QString();
        case JobType::UploadPut:
            return QStringLiteral("put -p%1 %2 %3\n")
                .arg(job.resumeTransfer ? QStringLiteral(" -a") : QString(),
                     quoteSftpArgument(job.stagedLocalPath.isEmpty()
                                           ? job.localPath : job.stagedLocalPath),
                     quoteSftpArgument(job.tempRemotePath));
        case JobType::UploadCheck:
            return QStringLiteral("ls -la %1\n")
                .arg(quoteSftpArgument(remoteParentPath(job.remotePath)));
        case JobType::UploadRename: {
            QString commands;
            if (!job.targetMode.isEmpty()) {
                commands += QStringLiteral("chmod %1 %2\n")
                                .arg(job.targetMode,
                                     quoteSftpArgument(job.tempRemotePath));
            }
            if (job.allowOverwrite) {
                commands += QStringLiteral("rename %1 %2\n")
                                .arg(quoteSftpArgument(job.tempRemotePath),
                                     quoteSftpArgument(job.remotePath));
            } else {
                // Use the server-side hard-link operation for a commit that
                // cannot replace an existing target.  Ordinary sftp rename
                // overwrites on OpenSSH, so it is only allowed after an
                // explicit overwrite confirmation.
                commands += QStringLiteral("ln %1 %2\n")
                                .arg(quoteSftpArgument(job.tempRemotePath),
                                     quoteSftpArgument(job.remotePath));
            }
            return commands;
        }
        case JobType::Download:
            return QStringLiteral("get%1 %2 %3\n")
                .arg(job.resumeTransfer ? QStringLiteral(" -a") : QString(),
                     quoteSftpArgument(job.remotePath),
                     quoteSftpArgument(job.tempLocalPath.isEmpty()
                                           ? job.localPath : job.tempLocalPath));
        case JobType::Mkdir:
            return QStringLiteral("mkdir %1\n").arg(quoteSftpArgument(job.path));
        case JobType::MkdirCheck:
            return QStringLiteral("ls -la %1\n")
                .arg(quoteSftpArgument(remoteParentPath(job.path)));
        case JobType::Unlink:
            return QStringLiteral("rm %1\n").arg(quoteSftpArgument(job.path));
        case JobType::Rmdir:
            return QStringLiteral("rmdir %1\n").arg(quoteSftpArgument(job.path));
        case JobType::Chmod:
            return QStringLiteral("chmod %1 %2\n")
                .arg(job.targetMode, quoteSftpArgument(job.path));
        case JobType::RenameCheck:
            return QStringLiteral("ls -la %1\n")
                .arg(quoteSftpArgument(remoteParentPath(job.remotePath)));
        case JobType::Rename:
            return QStringLiteral("rename %1 %2\n")
                .arg(quoteSftpArgument(job.path),
                     quoteSftpArgument(job.remotePath));
        case JobType::CleanupTemp:
            return QStringLiteral("rm %1\n").arg(quoteSftpArgument(job.path));
        }
        return QString();
    }

    void runNext()
    {
        if (stopping_ || process_ || jobActive_ || stageInProgress_ || reconnectPending_
            || queue_.isEmpty())
            return;
        currentJob_ = queue_.dequeue();
        jobActive_ = true;
        const bool isTransfer = currentJob_.type == JobType::UploadPut
            || currentJob_.type == JobType::Download;
        transferJob_ = isTransfer ? currentJob_ : Job();
        transferTotal_ = 0;
        transferDone_ = 0;
        if (isTransfer) {
            if (currentJob_.type == JobType::UploadPut) {
                const QString source = currentJob_.stagedLocalPath.isEmpty()
                    ? currentJob_.localPath : currentJob_.stagedLocalPath;
                transferTotal_ = qMax<qint64>(0, QFileInfo(source).size());
            } else {
                transferTotal_ = qMax<qint64>(0, currentJob_.totalSize);
                if (currentJob_.resumeTransfer && !currentJob_.tempLocalPath.isEmpty())
                    transferDone_ = qMax<qint64>(
                        0, QFileInfo(currentJob_.tempLocalPath).size());
                if (transferTotal_ > 0)
                    transferDone_ = qBound<qint64>(0, transferDone_, transferTotal_);
            }
            emit transferProgress(currentJob_.localPath, currentJob_.remotePath,
                                  transferDone_, transferTotal_);
        }
        if (stopping_)
            return;
        if (currentJob_.type == JobType::UploadStage) {
            stageInProgress_ = true;
            stageState_ = std::make_shared<LocalStageState>();
            auto *watcher = new QFutureWatcher<void>(this);
            stageWatcher_ = watcher;
            const QString source = currentJob_.localPath;
            const QString target = currentJob_.stagedLocalPath;
            const auto state = stageState_;
            connect(watcher, &QFutureWatcher<void>::finished, this,
                    [this, watcher, state]() {
                        if (stageWatcher_ != watcher)
                            return;
                        watcher->deleteLater();
                        stageWatcher_ = nullptr;
                        stageState_.reset();
                        stageInProgress_ = false;
                        if (stopping_)
                            return;
                        currentJob_.sourceMode = state->sourceMode;
                        if (state->success)
                            localUploadStages_.insert(currentJob_.stagedLocalPath);
                        finishJob(state->success, QByteArray(),
                                  state->error.toLocal8Bit(), state->success ? 0 : -1);
                        runNext();
                    });
            watcher->setFuture(QtConcurrent::run([source, target, state]() {
                stageLocalRegularFile(source, target, state);
            }));
            return;
        }
        QString program = program_;
        QStringList args = args_;
        QByteArray batch = batchCommand(currentJob_).toUtf8();

        process_ = new QProcess(this);
        processStdout_.clear();
        processStderr_.clear();
        process_->setProcessChannelMode(QProcess::SeparateChannels);
        process_->setProcessEnvironment(sftpProcessEnvironment());
        QProcess *const proc = process_;
        connect(proc, &QProcess::readyReadStandardOutput, this, [this, proc]() {
            if (process_ != proc)
                return;
            drainQProcessChannel(proc, QProcess::StandardOutput, &processStdout_,
                                 kMaxSftpProcessOutputBytes);
        });
        connect(proc, &QProcess::readyReadStandardError, this, [this, proc]() {
            if (process_ != proc)
                return;
            drainQProcessChannel(proc, QProcess::StandardError, &processStderr_,
                                 kMaxSftpProcessErrorBytes);
        });
        connect(process_, &QProcess::started, this, [this, batch]() {
            if (!process_)
                return;
            if (currentJob_.transferId != 0
                && currentJob_.transferId <= transferCancelUpTo_) {
                process_->kill();
                return;
            }
            if (currentJob_.type == JobType::Download)
                currentJob_.downloadCommandSent = true;
            process_->write(batch);
            process_->closeWriteChannel();
            if (currentJob_.type == JobType::UploadPut || currentJob_.type == JobType::Download)
                transferTimer_->start();
        });
        connect(process_, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
                [this](int exitCode, QProcess::ExitStatus status) {
                    finishProcess(exitCode, status);
                });
        connect(process_, &QProcess::errorOccurred, this,
                [this](QProcess::ProcessError error) {
                    if (error == QProcess::FailedToStart && process_)
                        finishFailedToStart();
                });
        process_->start(program, args);
    }

    void finishProcess(int exitCode, QProcess::ExitStatus status)
    {
        QProcess *proc = process_;
        if (!proc)
            return;
        process_ = nullptr;
        drainQProcessChannel(proc, QProcess::StandardOutput, &processStdout_,
                             kMaxSftpProcessOutputBytes);
        drainQProcessChannel(proc, QProcess::StandardError, &processStderr_,
                             kMaxSftpProcessErrorBytes);
        QByteArray out;
        out.swap(processStdout_);
        QByteArray err;
        err.swap(processStderr_);
        proc->deleteLater();
        if (stopping_)
            return;
        const bool transferCanceled = currentJob_.transferId != 0
            && currentJob_.transferId <= transferCancelUpTo_;
        const bool ok = !transferCanceled
            && (status == QProcess::NormalExit && exitCode == 0);
        if (currentJob_.type == JobType::UploadPut || currentJob_.type == JobType::Download) {
            if (ok)
                emit transferProgress(currentJob_.localPath, currentJob_.remotePath,
                                      transferTotal_, transferTotal_);
            stopTransferMonitor();
        }
        if (stopping_)
            return;
        finishJob(ok, out, err, exitCode);
        runNext();
    }

    void finishFailedToStart()
    {
        QProcess *proc = process_;
        if (!proc)
            return;
        process_ = nullptr;
        processStdout_.clear();
        processStderr_.clear();
        const QString message = proc->errorString();
        proc->deleteLater();
        if (stopping_)
            return;
        if (currentJob_.type == JobType::UploadPut || currentJob_.type == JobType::Download)
            stopTransferMonitor();
        finishJob(false, QByteArray(), message.toLocal8Bit(), -1);
        runNext();
    }

    void pollTransferProgress()
    {
        if (stopping_ || !transferTimer_ || !transferTimer_->isActive())
            return;
        if (transferJob_.type == JobType::Download) {
            if (transferTotal_ <= 0)
                return;
            const QString localPath = transferJob_.tempLocalPath.isEmpty()
                ? transferJob_.localPath : transferJob_.tempLocalPath;
            const qint64 done = qMin<qint64>(transferTotal_,
                                             QFileInfo(localPath).size());
            if (done > transferDone_) {
                transferDone_ = done;
                emit transferProgress(transferJob_.localPath, transferJob_.remotePath,
                                      transferDone_, transferTotal_);
            }
            return;
        }
        if (transferJob_.type == JobType::UploadPut && transferTotal_ > 0 && !pollProcess_)
            startUploadSizePoll();
    }

    void startUploadSizePoll()
    {
        auto *proc = new QProcess(this);
        pollProcess_ = proc;
        pollOutput_.clear();
        proc->setProcessChannelMode(QProcess::SeparateChannels);
        proc->setStandardErrorFile(QProcess::nullDevice());
        proc->setProcessEnvironment(sftpProcessEnvironment());
        const QString pollRemote = transferJob_.tempRemotePath.isEmpty()
            ? transferJob_.remotePath : transferJob_.tempRemotePath;
        const QByteArray batch = QStringLiteral("ls -l %1\n")
                                     .arg(quoteSftpArgument(pollRemote))
                                     .toUtf8();
        connect(proc, &QProcess::started, this, [proc, batch]() {
            proc->write(batch);
            proc->closeWriteChannel();
        });
        connect(proc, &QProcess::readyReadStandardOutput, this, [this, proc]() {
            if (pollProcess_ != proc)
                return;
            drainQProcessChannel(proc, QProcess::StandardOutput, &pollOutput_, 256 * 1024);
        });
        connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
                [this, proc, pollRemote](int exitCode, QProcess::ExitStatus status) {
                    drainQProcessChannel(proc, QProcess::StandardOutput, &pollOutput_, 256 * 1024);
                    const QByteArray output = pollOutput_;
                    pollOutput_.clear();
                    proc->deleteLater();
                    if (pollProcess_ == proc)
                        pollProcess_ = nullptr;
                    if (stopping_ || status != QProcess::NormalExit || exitCode != 0)
                        return;
                    const SftpEntryList entries = parseListing(output);
                    const QString remote = pollRemote;
                    const QString name = remote.section(QLatin1Char('/'), -1);
                    for (const SftpEntry &entry : entries) {
                        if (entry.name != name && entry.name != remote)
                            continue;
                        const qint64 done = qMin<qint64>(
                            transferTotal_, static_cast<qint64>(entry.size));
                        if (done > transferDone_) {
                            transferDone_ = done;
                            emit transferProgress(transferJob_.localPath,
                                                  transferJob_.remotePath,
                                                  transferDone_, transferTotal_);
                        }
                        break;
                    }
                });
        connect(proc, &QProcess::errorOccurred, this,
                [this, proc](QProcess::ProcessError error) {
                    if (error == QProcess::FailedToStart) {
                        proc->deleteLater();
                        if (pollProcess_ == proc)
                            pollProcess_ = nullptr;
                    }
                });
        proc->start(program_, args_);
    }

    void stopTransferMonitor()
    {
        if (transferTimer_)
            transferTimer_->stop();
        if (pollProcess_) {
            QProcess *proc = pollProcess_;
            pollProcess_ = nullptr;
            QObject::disconnect(proc, nullptr, this, nullptr);
            finishKilledProcess(proc, shutdownStopWaitMs(300));
        }
        pollOutput_.clear();
        transferJob_ = Job();
        transferTotal_ = 0;
        transferDone_ = 0;
    }

    void deliverListedEntries(const Job &job, SftpEntryList entries)
    {
        if (!job.resolveSymlinks) {
            emit directoryListed(job.path, entries, QString());
            return;
        }
        Job resolve;
        resolve.type = JobType::ResolveSymlinks;
        resolve.path = job.path;
        resolve.listEntries = std::move(entries);
        for (int i = 0; i < resolve.listEntries.size(); ++i) {
            const SftpEntry &entry = resolve.listEntries.at(i);
            if (!entry.isSymlink)
                continue;
            resolve.symlinkPaths.append(remoteChildPath(resolve.path, entry.name));
            resolve.symlinkEntryIndexes.append(i);
        }
        if (resolve.symlinkPaths.isEmpty()) {
            emit directoryListed(job.path, resolve.listEntries, QString());
            return;
        }
        queue_.enqueue(resolve);
    }

    bool retryJobAfterConnectionLoss(const Job &job) const
    {
        switch (job.type) {
        case JobType::Pwd:
        case JobType::List:
        case JobType::ResolveSymlinks:
        case JobType::ResolveSymlink:
        case JobType::UploadPut:
        case JobType::UploadCheck:
        case JobType::UploadRename:
        case JobType::Download:
        case JobType::Mkdir:
        case JobType::MkdirCheck:
            return true;
        default:
            return false;
        }
    }

    int reconnectDelayMs(int attempt) const
    {
        const int base = qMax(1, spec_.reconnectIntervalMs);
        int delay = base;
        for (int i = 1; i < attempt && delay < 60000; ++i)
            delay = qMin(60000, delay * 2);
        return delay;
    }

    void reconnectTimerFired()
    {
        if (!started_ || stopping_ || !reconnectPending_)
            return;
        reconnectPending_ = false;
        runNext();
    }

    void giveUpConnection(const QString &reason)
    {
        reconnectPending_ = false;
        reconnectAttempt_ = 0;
        reconnectAnnounced_ = false;
        if (reconnectTimer_)
            reconnectTimer_->stop();
        if (started_ || process_ || jobActive_ || !queue_.isEmpty())
            stop();
        stopping_ = false;
        started_ = false;
        jobActive_ = false;
        everReady_ = false;
        emit connectionClosed(reason);
    }

    void scheduleReconnect(const QString &reason)
    {
        const int maxAttempts = qMax(1, spec_.reconnectMaxAttempts);
        if (everReady_ && !reconnectAnnounced_) {
            reconnectAnnounced_ = true;
            emit connectionLost(reason);
        }
        if (!spec_.autoReconnect || stopping_ || !started_
            || reconnectAttempt_ >= maxAttempts) {
            giveUpConnection(reason);
            return;
        }
        ++reconnectAttempt_;
        reconnectPending_ = true;
        const int delay = reconnectDelayMs(reconnectAttempt_);
        emit reconnectScheduled(reconnectAttempt_, maxAttempts, delay, reason);
        reconnectTimer_->start(delay);
    }

    void finishJob(bool success, const QByteArray &out, const QByteArray &err, int exitCode)
    {
        QString error = success ? QString() : sftpFailureText(out, err, exitCode);
        const bool transferCanceled = currentJob_.transferId != 0
            && currentJob_.transferId <= transferCancelUpTo_;
        if (transferCanceled) {
            success = false;
            error = QStringLiteral("传输已取消");
            if (currentJob_.type == JobType::UploadStage
                && !currentJob_.stagedLocalPath.isEmpty()
                && localUploadStages_.contains(currentJob_.stagedLocalPath)) {
                QFile::remove(currentJob_.stagedLocalPath);
                localUploadStages_.remove(currentJob_.stagedLocalPath);
            }
        }
        const bool retryableType = currentJob_.type == JobType::UploadPut
            || currentJob_.type == JobType::Download;
        const bool retryTransfer = !success && !transferCanceled && !stopping_
            && retryableType
            && currentJob_.transferRetry < kSftpTransferMaxRetries;
        const bool transientConnectionFailure = !success && !transferCanceled
            && isTransientSftpConnectionError(error);
        const bool retryAfterReconnect = transientConnectionFailure
            && spec_.autoReconnect && started_ && !stopping_ && !retryTransfer
            && retryJobAfterConnectionLoss(currentJob_);
        if (retryAfterReconnect) {
            Job failed = currentJob_;
            if (failed.type == JobType::UploadPut || failed.type == JobType::Download)
                failed.resumeTransfer = true;
            if (failed.type == JobType::Mkdir)
                failed.type = JobType::MkdirCheck;
            jobActive_ = false;
            currentJob_ = Job();
            if (failed.type == JobType::Pwd || !everReady_) {
                queue_.prepend(failed);
            } else {
                Job probe;
                probe.type = JobType::Pwd;
                probe.reconnectProbe = true;
                queue_.prepend(failed);
                queue_.prepend(probe);
            }
            scheduleReconnect(error);
            return;
        }
        if (currentJob_.reconnectProbe && !success) {
            giveUpConnection(error);
            return;
        }
        if (currentJob_.type == JobType::Download) {
            const QString downloadTemp = currentJob_.tempLocalPath;
            currentJob_.downloadCommandSent = false;
            if (!retryTransfer) {
                currentJob_.tempLocalPath.clear();
                if (!downloadTemp.isEmpty()) {
                    if (success) {
                        QString replaceError;
                        if (!commitLocalTransferFile(downloadTemp,
                                                     currentJob_.localPath,
                                                     currentJob_.allowOverwrite,
                                                     &replaceError)) {
                            success = false;
                            error = QStringLiteral("无法保存下载文件 %1：%2")
                                        .arg(currentJob_.localPath, replaceError);
                            QFile::remove(downloadTemp);
                        }
                    } else {
                        QFile::remove(downloadTemp);
                    }
                }
            }
        }
        if (currentJob_.type == JobType::UploadPut
            && !currentJob_.stagedLocalPath.isEmpty() && !retryTransfer) {
            QFile::remove(currentJob_.stagedLocalPath);
            localUploadStages_.remove(currentJob_.stagedLocalPath);
            currentJob_.stagedLocalPath.clear();
        }
        auto queueCleanupTemp = [this]() {
            if (currentJob_.tempRemotePath.isEmpty())
                return;
            Job cleanup;
            cleanup.type = JobType::CleanupTemp;
            cleanup.path = currentJob_.tempRemotePath;
            queue_.enqueue(cleanup);
        };
        switch (currentJob_.type) {
        case JobType::Pwd: {
            if (!success) {
                QString message = error;
                if (message.contains(QStringLiteral("Permission denied"), Qt::CaseInsensitive)
                    || message.contains(QStringLiteral("BatchMode"), Qt::CaseInsensitive)
                    || message.contains(QStringLiteral("Host key verification failed"),
                                        Qt::CaseInsensitive)) {
                    message += QStringLiteral(
                        "\n\n提示：OpenSSH SFTP 会复用当前主机的终端连接。请先连接该主机的终端后再打开 SFTP，"
                        "并检查私钥与 known_hosts。");
                }
                emit connectionClosed(message);
                queue_.clear();
                started_ = false;
                jobActive_ = false;
                return;
            }
            const QString home = parsePwd(out);
            const QString homePath =
                home.isEmpty() ? QStringLiteral("/") : home;
            homePath_ = homePath;
            reconnectAttempt_ = 0;
            reconnectPending_ = false;
            retryPendingRemoteCleanup();
            if (currentJob_.reconnectProbe) {
                reconnectAnnounced_ = false;
                emit connectionRecovered(homePath);
                jobActive_ = false;
                return;
            }
            everReady_ = true;
            emit ready(homePath);
            jobActive_ = false;
            return;
        }
        case JobType::List: {
            if (!success) {
                emit directoryListed(currentJob_.path, SftpEntryList(), error);
                break;
            }
            const Job listJob = currentJob_;
            auto *watcher = new QFutureWatcher<SftpEntryList>(this);
            listParseWatcher_ = watcher;
            connect(watcher, &QFutureWatcherBase::finished, this,
                    [this, watcher, listJob]() {
                        if (listParseWatcher_ != watcher)
                            return;
                        watcher->deleteLater();
                        listParseWatcher_ = nullptr;
                        if (stopping_)
                            return;
                        SftpEntryList parsed;
                        try {
                            parsed = watcher->result();
                        } catch (const std::exception &) {
                            emit directoryListed(listJob.path, SftpEntryList(),
                                                 QStringLiteral("解析目录列表失败"));
                            jobActive_ = false;
                            runNext();
                            return;
                        } catch (...) {
                            emit directoryListed(listJob.path, SftpEntryList(),
                                                 QStringLiteral("解析目录列表失败"));
                            jobActive_ = false;
                            runNext();
                            return;
                        }
                        deliverListedEntries(listJob, std::move(parsed));
                        jobActive_ = false;
                        runNext();
                    });
            watcher->setFuture(QtConcurrent::run([out]() { return parseListing(out); }));
            return;
        }
        case JobType::ResolveSymlinks: {
            if (success
                && currentJob_.symlinkIndex >= 0
                && currentJob_.symlinkIndex < currentJob_.symlinkEntryIndexes.size()) {
                const int entryIndex = currentJob_.symlinkEntryIndexes.at(currentJob_.symlinkIndex);
                if (entryIndex >= 0 && entryIndex < currentJob_.listEntries.size()
                    && listingFollowsToDirectory(out)) {
                    SftpEntry &entry = currentJob_.listEntries[entryIndex];
                    entry.isDirectory = true;
                    entry.isRegularFile = false;
                }
            }
            const int next = currentJob_.symlinkIndex + 1;
            if (next < currentJob_.symlinkPaths.size()) {
                Job nextJob = currentJob_;
                nextJob.symlinkIndex = next;
                queue_.enqueue(nextJob);
                break;
            }
            emit directoryListed(currentJob_.path, currentJob_.listEntries, QString());
            break;
        }
        case JobType::ResolveSymlink:
            if (!success)
                emit symlinkResolved(currentJob_.path, false, error);
            else
                emit symlinkResolved(currentJob_.path,
                                     listingFollowsToDirectory(out), QString());
            break;
        case JobType::UploadStage: {
            if (!success) {
                localUploadStages_.remove(currentJob_.stagedLocalPath);
                emit transferFinished(false, currentJob_.localPath,
                                      currentJob_.remotePath, error);
                break;
            }
            Job upload = currentJob_;
            upload.type = JobType::UploadPut;
            queue_.enqueue(upload);
            break;
        }
        case JobType::UploadPut: {
            if (!success) {
                if (retryTransfer) {
                    ++currentJob_.transferRetry;
                    currentJob_.resumeTransfer = true;
                    emit transferRetrying(currentJob_.localPath, currentJob_.remotePath,
                                          currentJob_.transferRetry,
                                          kSftpTransferMaxRetries, error);
                    queue_.enqueue(currentJob_);
                    break;
                }
                queueCleanupTemp();
                emit transferFinished(false, currentJob_.localPath,
                                      currentJob_.remotePath, error);
                break;
            }
            Job check = currentJob_;
            check.type = JobType::UploadCheck;
            check.targetMode.clear();
            queue_.enqueue(check);
            break;
        }
        case JobType::UploadCheck: {
            if (!success) {
                queueCleanupTemp();
                emit transferFinished(false, currentJob_.localPath,
                                      currentJob_.remotePath, error);
                break;
            }
            const SftpEntryList entries = parseListing(out);
            const QString targetName = remoteBaseName(currentJob_.remotePath);
            bool targetFound = false;
            SftpEntry targetEntry;
            for (const SftpEntry &entry : entries) {
                if (entry.name == targetName) {
                    targetFound = true;
                    targetEntry = entry;
                    break;
                }
            }
            if (targetFound && targetEntry.isDirectory) {
                queueCleanupTemp();
                emit transferFinished(
                    false, currentJob_.localPath, currentJob_.remotePath,
                    QStringLiteral("远端目标是目录，无法用文件覆盖：%1")
                        .arg(currentJob_.remotePath));
                break;
            }
            if (targetFound && !targetEntry.isRegularFile) {
                queueCleanupTemp();
                emit transferFinished(
                    false, currentJob_.localPath, currentJob_.remotePath,
                    QStringLiteral("远端目标不是普通文件，拒绝覆盖：%1")
                        .arg(currentJob_.remotePath));
                break;
            }
            if (targetFound && !currentJob_.allowOverwrite) {
                queueCleanupTemp();
                emit transferFinished(
                    false, currentJob_.localPath, currentJob_.remotePath,
                    QStringLiteral("远端文件已存在，未确认覆盖：%1")
                        .arg(currentJob_.remotePath));
                break;
            }
            Job commit = currentJob_;
            commit.type = JobType::UploadRename;
            commit.allowOverwrite = targetFound && currentJob_.allowOverwrite;
            commit.targetMode = targetFound
                ? octalPermissions(targetEntry.permissions)
                : currentJob_.sourceMode;
            queue_.enqueue(commit);
            break;
        }
        case JobType::UploadRename:
            if (success && !currentJob_.allowOverwrite) {
                // Hard-link commit leaves the staging path behind.  Finish the
                // cleanup job before reporting success so callers observing
                // transferFinished never see a stale remote temp file.  A
                // cleanup failure still does not undo the committed target.
                Job cleanup;
                cleanup.type = JobType::CleanupTemp;
                cleanup.path = currentJob_.tempRemotePath;
                cleanup.localPath = currentJob_.localPath;
                cleanup.remotePath = currentJob_.remotePath;
                cleanup.reportTransferAfterCleanup = true;
                queue_.prepend(cleanup);
                break;
            }
            if (!success || !currentJob_.allowOverwrite)
                queueCleanupTemp();
            emit transferFinished(success, currentJob_.localPath, currentJob_.remotePath, error);
            break;
        case JobType::Download:
            if (!success && retryTransfer) {
                ++currentJob_.transferRetry;
                currentJob_.resumeTransfer = true;
                emit transferRetrying(currentJob_.localPath, currentJob_.remotePath,
                                      currentJob_.transferRetry,
                                      kSftpTransferMaxRetries, error);
                queue_.enqueue(currentJob_);
                break;
            }
            emit transferFinished(success, currentJob_.localPath, currentJob_.remotePath,
                                  error);
            break;
        case JobType::MkdirCheck: {
            if (!success) {
                emit operationFinished(QStringLiteral("mkdir"), false,
                                       currentJob_.path, error);
                break;
            }
            const QString targetName = remoteBaseName(currentJob_.path);
            bool targetFound = false;
            SftpEntry targetEntry;
            for (const SftpEntry &entry : parseListing(out)) {
                if (entry.name == targetName) {
                    targetFound = true;
                    targetEntry = entry;
                    break;
                }
            }
            if (targetFound) {
                if (targetEntry.isDirectory)
                    emit operationFinished(QStringLiteral("mkdir"), true,
                                           currentJob_.path, QString());
                else
                    emit operationFinished(
                        QStringLiteral("mkdir"), false, currentJob_.path,
                        QStringLiteral("远端路径已存在且不是目录：%1")
                            .arg(currentJob_.path));
                break;
            }
            Job mkdir;
            mkdir.type = JobType::Mkdir;
            mkdir.path = currentJob_.path;
            queue_.enqueue(mkdir);
            break;
        }
        case JobType::Mkdir:
            emit operationFinished(QStringLiteral("mkdir"), success, currentJob_.path, error);
            break;
        case JobType::Unlink:
            emit operationFinished(QStringLiteral("unlink"), success, currentJob_.path, error);
            break;
        case JobType::Rmdir:
            emit operationFinished(QStringLiteral("rmdir"), success, currentJob_.path, error);
            break;
        case JobType::Chmod:
            emit operationFinished(QStringLiteral("chmod"), success, currentJob_.path, error);
            break;
        case JobType::RenameCheck: {
            if (!success) {
                emit operationFinished(QStringLiteral("rename"), false, currentJob_.path,
                                       error);
                break;
            }
            const QString targetName = remoteBaseName(currentJob_.remotePath);
            bool targetExists = false;
            for (const SftpEntry &entry : parseListing(out)) {
                if (entry.name == targetName) {
                    targetExists = true;
                    break;
                }
            }
            if (targetExists) {
                emit operationFinished(
                    QStringLiteral("rename"), false, currentJob_.path,
                    QStringLiteral("目标名称已存在，未覆盖：%1").arg(currentJob_.remotePath));
                break;
            }
            Job rename = currentJob_;
            rename.type = JobType::Rename;
            queue_.enqueue(rename);
            break;
        }
        case JobType::Rename:
            emit operationFinished(QStringLiteral("rename"), success, currentJob_.path,
                                   error);
            break;
        case JobType::CleanupTemp:
            if (currentJob_.reportTransferAfterCleanup) {
                emit transferFinished(true, currentJob_.localPath,
                                      currentJob_.remotePath, QString());
            }
            break;
        }
        jobActive_ = false;
    }

    SftpLaunchSpec spec_;
    QString program_;
    QStringList args_;
    QQueue<Job> queue_;
    QProcess *process_ = nullptr;
    QByteArray processStdout_;
    QByteArray processStderr_;
    QTimer *reconnectTimer_ = nullptr;
    bool reconnectPending_ = false;
    int reconnectAttempt_ = 0;
    bool reconnectAnnounced_ = false;
    bool everReady_ = false;
    QString homePath_;
    Job currentJob_;
    QTimer *transferTimer_ = nullptr;
    QProcess *pollProcess_ = nullptr;
    QByteArray pollOutput_;
    Job transferJob_;
    qint64 transferTotal_ = 0;
    qint64 transferDone_ = 0;
    bool started_ = false;
    bool stopping_ = false;
    bool jobActive_ = false;
    bool stageInProgress_ = false;
    quint64 nextTransferId_ = 0;
    quint64 transferCancelUpTo_ = 0;
    std::shared_ptr<LocalStageState> stageState_;
    QFutureWatcher<void> *stageWatcher_ = nullptr;
    QFutureWatcher<SftpEntryList> *listParseWatcher_ = nullptr;
    QSet<QString> localUploadStages_;
    QStringList pendingRemoteCleanupPaths_;
    std::shared_ptr<QFile> configFile_;
};

} // namespace

SftpClient *SftpClient::create(const SftpLaunchSpec &spec, SftpPromptHandler promptHandler,
                               QObject *parent)
{
    qRegisterMetaType<SftpEntryList>("SftpEntryList");
    qRegisterMetaType<SftpEntryList>("zerminal::SftpEntryList");
    if (spec.useSystemSftp)
        return new SystemSftpClient(spec, parent);
    return new Libssh2SftpClient(spec, std::move(promptHandler), parent);
}

int pendingRemoteCleanupCount()
{
    return g_pendingRemoteCleanups.load();
}

void beginRemoteCleanupShutdown(int timeoutMs)
{
    g_shutdownBudgetMs = qMax(0, timeoutMs);
    g_shutdownBudgetTimer.start();
    g_shutdownBudgetActive = true;
}

void waitForPendingRemoteCleanup()
{
    if (!g_shutdownBudgetActive || !QCoreApplication::instance())
        return;
    if (g_pendingRemoteCleanups.load() <= 0)
        return;
    const qint64 remaining = g_shutdownBudgetMs - g_shutdownBudgetTimer.elapsed();
    if (remaining <= 0)
        return;
    QEventLoop loop;
    QTimer pollTimer;
    pollTimer.setInterval(25);
    QObject::connect(&pollTimer, &QTimer::timeout, &loop, [&loop]() {
        const qint64 left = g_shutdownBudgetMs - g_shutdownBudgetTimer.elapsed();
        if (g_pendingRemoteCleanups.load() <= 0 || left <= 0)
            loop.quit();
    });
    QTimer timeoutTimer;
    timeoutTimer.setSingleShot(true);
    QObject::connect(&timeoutTimer, &QTimer::timeout, &loop, &QEventLoop::quit);
    pollTimer.start();
    timeoutTimer.start(static_cast<int>(qMin<qint64>(remaining, 600000)));
    if (g_pendingRemoteCleanups.load() > 0)
        loop.exec(QEventLoop::ExcludeUserInputEvents);
    pollTimer.stop();
    timeoutTimer.stop();
}

void waitForPendingRemoteCleanup(int timeoutMs)
{
    if (!g_shutdownBudgetActive)
        beginRemoteCleanupShutdown(timeoutMs);
    waitForPendingRemoteCleanup();
}

SftpLaunchSpec sftpLaunchSpecForSession(const LaunchSpec &launch,
                                        const QString &initialDirectory)
{
    SftpLaunchSpec spec;
    if (!launch.hasSshSnapshot)
        return spec;
    spec.profile = launch.sshProfile;
    spec.jumpHosts = launch.sshJumpHosts;
    spec.sshSettings = launch.sshSettings;
    spec.controlPath = launch.sshControlPath;
    spec.initialDirectory = initialDirectory;
    const QByteArray knownHostsOverride = qgetenv("ZERMINAL_KNOWN_HOSTS");
    if (!knownHostsOverride.isEmpty())
        spec.knownHostsPath = QString::fromLocal8Bit(knownHostsOverride);
    if (launch.backend == LaunchBackend::BuiltinSsh) {
        spec.useSystemSftp = false;
        spec.builtinPlan = launch.builtinSsh;
    } else {
        spec.useSystemSftp = true;
    }
    return spec;
}

} // namespace zerminal
