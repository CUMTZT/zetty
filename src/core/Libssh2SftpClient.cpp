#include "core/QtCompat.h"
#include "core/SftpClient.h"

#include "core/BoundedIo.h"
#include "core/BuiltinSshBackend.h"
#include "core/LocalStage.h"
#include "core/Logging.h"
#include "core/RemoteTempTracker.h"
#include "core/SftpRetryPolicy.h"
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
#include <memory>

#include "core/SftpClientInternal.h"

namespace zetty {

namespace {

using namespace sftpInternal;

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
                [this](const QString &path, const SftpEntryList &entries,
                       const QString &error, SftpRequestId requestId) {
                    handleListFinished(path, entries, error, requestId);
                });
        connect(backend_, &BuiltinSshBackend::sftpPathResolved, this,
                [this](const QString &path, bool isDirectory, const QString &error,
                       SftpRequestId requestId) {
                    emit symlinkResolved(path, isDirectory, error, requestId);
                });
        connect(backend_, &BuiltinSshBackend::sftpTransferProgress, this,
                [this](const QString &local, const QString &remote, qint64 done,
                       qint64 total, SftpRequestId requestId) {
                    emit transferProgress(local, remote, done, total, requestId);
                });
        connect(backend_, &BuiltinSshBackend::sftpTransferFinished, this,
                [this](bool success, const QString &local, const QString &remote,
                       const QString &error, SftpRequestId requestId) {
                    handleTransferFinished(success, local, remote, error, requestId);
                });
        connect(backend_, &BuiltinSshBackend::sftpTransferRetrying, this,
                [this](const QString &local, const QString &remote, int attempt,
                       int maxAttempts, const QString &error,
                       SftpRequestId requestId) {
                    emit transferRetrying(local, remote, attempt, maxAttempts, error,
                                          requestId);
                });
        connect(backend_, &BuiltinSshBackend::sftpOperationFinished, this,
                [this](const QString &action, bool success, const QString &path,
                       const QString &error, SftpRequestId requestId) {
                    if (action == QLatin1String("unlink")
                        && requestId == kInvalidSftpRequestId
                        && staleRemoteTemps_.contains(path)) {
                        if (success || !isTransientSftpConnectionError(error))
                            staleRemoteTemps_.remove(path);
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
                        if (!mkdirActive_ || !currentMkdir_
                            || currentMkdir_->path != path
                            || currentMkdir_->requestId != requestId) {
                            return;
                        }
                        if (!success && isTransientSftpConnectionError(error)
                            && spec_.autoReconnect && !stopping_) {
                            const PendingMkdir retry = *currentMkdir_;
                            currentMkdir_.reset();
                            mkdirActive_ = false;
                            mkdirQueue_.prepend(retry);
                            saveCurrentListForReconnect();
                            saveCurrentTransferForReconnect();
                            beginReconnect(error);
                            return;
                        }
                        currentMkdir_.reset();
                        mkdirActive_ = false;
                        emit operationFinished(action, success, path, error,
                                               requestId);
                        startNextMkdir();
                        return;
                    }
                    emit operationFinished(action, success, path, error, requestId);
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
                *error = QCoreApplication::translate("zetty", "内置 SSH 连接仍在进行中");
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
        currentMkdir_.reset();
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
        currentMkdir_.reset();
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
                *error = QCoreApplication::translate("zetty", "SFTP 会话已停止");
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
        lastConnectionError_ = QCoreApplication::translate("zetty", "手动重新连接");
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
                                  QCoreApplication::translate("zetty", "传输已取消"), pending.requestId);
        }
        if (currentTransfer_) {
            if (backend_->isRunning()) {
                backend_->cancelSftpTransfers();
            } else {
                const PendingTransfer pending = *currentTransfer_;
                currentTransfer_.reset();
                emit transferFinished(false, pending.localPath, pending.remotePath,
                                      QCoreApplication::translate("zetty", "传输已取消"), pending.requestId);
            }
        }
    }

    SftpRequestId listDirectory(const QString &path, bool resolveSymlinks) override
    {
        const SftpRequestId requestId = nextRequestId();
        listQueue_.enqueue(PendingList{path, resolveSymlinks, requestId});
        startNextList();
        return requestId;
    }
    SftpRequestId resolveSymlink(const QString &path) override
    {
        const SftpRequestId requestId = nextRequestId();
        backend_->resolveSftpPath(path, requestId);
        return requestId;
    }
    SftpRequestId uploadFile(const QString &localPath, const QString &remotePath,
                             bool allowOverwrite) override
    {
        PendingTransfer pending;
        pending.requestId = nextRequestId();
        pending.upload = true;
        pending.localPath = localPath;
        pending.remotePath = remotePath;
        pending.allowOverwrite = allowOverwrite;
        pending.tempPath = transferTempPath(remotePath);
        transferQueue_.enqueue(pending);
        startNextTransfer();
        return pending.requestId;
    }
    SftpRequestId downloadFile(const QString &remotePath, const QString &localPath,
                               qint64 totalSize, bool allowOverwrite) override
    {
        PendingTransfer pending;
        pending.requestId = nextRequestId();
        pending.totalSize = totalSize;
        pending.localPath = localPath;
        pending.remotePath = remotePath;
        pending.allowOverwrite = allowOverwrite;
        pending.tempPath = transferTempPath(QDir::fromNativeSeparators(localPath));
        transferQueue_.enqueue(pending);
        startNextTransfer();
        return pending.requestId;
    }
    SftpRequestId createDirectory(const QString &path) override
    {
        const SftpRequestId requestId = nextRequestId();
        mkdirQueue_.enqueue(PendingMkdir{path, requestId});
        startNextMkdir();
        return requestId;
    }
    SftpRequestId removeFile(const QString &path) override
    {
        const SftpRequestId requestId = nextRequestId();
        backend_->removeSftpFile(path, requestId);
        return requestId;
    }
    SftpRequestId removeDirectory(const QString &path) override
    {
        const SftpRequestId requestId = nextRequestId();
        backend_->removeSftpDirectory(path, requestId);
        return requestId;
    }
    SftpRequestId renamePath(const QString &sourcePath,
                             const QString &destinationPath) override
    {
        const SftpRequestId requestId = nextRequestId();
        backend_->renameSftpPath(sourcePath, destinationPath, requestId);
        return requestId;
    }
    SftpRequestId chmodPath(const QString &path, quint32 mode) override
    {
        const SftpRequestId requestId = nextRequestId();
        backend_->chmodSftpPath(path, mode, requestId);
        return requestId;
    }

private:
    struct PendingTransfer {
        SftpRequestId requestId = kInvalidSftpRequestId;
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
        SftpRequestId requestId = kInvalidSftpRequestId;
    };

    struct PendingMkdir {
        QString path;
        SftpRequestId requestId = kInvalidSftpRequestId;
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
        if (recovered) {
            qCInfo(lcSftp) << "Builtin SFTP connection recovered:" << homePath;
            emit connectionRecovered(homePath);
        } else {
            qCInfo(lcSftp) << "Builtin SFTP ready:" << homePath;
            emit ready(homePath);
        }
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
        backend_->listSftpDirectory(currentList_->path, currentList_->resolveSymlinks,
                                    currentList_->requestId);
    }

    void startNextMkdir()
    {
        if (stopping_ || !connected_ || mkdirActive_ || mkdirQueue_.isEmpty())
            return;
        currentMkdir_ = mkdirQueue_.dequeue();
        mkdirActive_ = true;
        backend_->createSftpDirectory(currentMkdir_->path, currentMkdir_->requestId);
    }

    void handleListFinished(const QString &path, const SftpEntryList &entries,
                            const QString &error, SftpRequestId requestId)
    {
        if (!currentList_ || currentList_->requestId != requestId)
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
        emit directoryListed(path, entries, error, request.requestId);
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
                                     pending.resume, true, pending.requestId);
        } else {
            backend_->downloadSftpFile(pending.remotePath, pending.localPath,
                                       pending.allowOverwrite, pending.tempPath,
                                       pending.resume, true, pending.requestId);
        }
    }

    void handleTransferFinished(bool success, const QString &localPath,
                                const QString &remotePath, const QString &error,
                                SftpRequestId requestId)
    {
        if (!currentTransfer_ || currentTransfer_->requestId != requestId)
            return;
        PendingTransfer finished = *currentTransfer_;
        currentTransfer_.reset();
        if (success) {
            emit transferFinished(true, localPath, remotePath, QString(),
                                  finished.requestId);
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
        emit transferFinished(false, localPath, remotePath, error,
                              finished.requestId);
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
        if (!mkdirActive_ || !currentMkdir_)
            return;
        mkdirQueue_.prepend(*currentMkdir_);
        currentMkdir_.reset();
        mkdirActive_ = false;
    }

    void rememberStaleRemoteTemps()
    {
        auto add = [this](const PendingTransfer &pending) {
            if (pending.upload && !pending.tempPath.isEmpty())
                staleRemoteTemps_.add(pending.tempPath);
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
        const QStringList paths = staleRemoteTemps_.paths();
        for (const QString &path : paths)
            backend_->removeSftpFile(path, kInvalidSftpRequestId);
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
            qCWarning(lcSftp) << "Builtin SFTP connection lost:" << reason;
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
        const int maxAttempts = SftpRetryPolicy::maxAttempts(spec_.reconnectMaxAttempts);
        if (reconnectAttempt_ >= maxAttempts) {
            finalizeConnection(lastConnectionError_);
            return;
        }
        ++reconnectAttempt_;
        const int delay =
            SftpRetryPolicy::backoffDelayMs(spec_.reconnectIntervalMs, reconnectAttempt_);
        reconnectPending_ = true;
        qCDebug(lcSftp) << "Builtin SFTP reconnect scheduled:" << reconnectAttempt_
                        << "/" << maxAttempts << "delayMs=" << delay;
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
        currentMkdir_.reset();
        mkdirActive_ = false;
        qCWarning(lcSftp) << "Builtin SFTP connection closed:" << message;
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
    QQueue<PendingMkdir> mkdirQueue_;
    std::optional<PendingMkdir> currentMkdir_;
    bool mkdirActive_ = false;
    RemoteTempTracker staleRemoteTemps_;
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

} // namespace

namespace sftpInternal {

SftpClient *createLibssh2SftpClient(const SftpLaunchSpec &spec,
                                    SftpPromptHandler promptHandler,
                                    QObject *parent)
{
    return new Libssh2SftpClient(spec, std::move(promptHandler), parent);
}

} // namespace sftpInternal

} // namespace zetty
