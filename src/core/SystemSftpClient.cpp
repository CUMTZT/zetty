#include "core/QtCompat.h"
#include "core/SftpClient.h"

#include "core/BoundedIo.h"
#include "core/BuiltinSshBackend.h"
#include "core/LocalStage.h"
#include "core/Logging.h"
#include "core/ProcessRunner.h"
#include "core/SftpRetryPolicy.h"
#include "core/SftpTransfer.h"
#include "core/SshCommandBuilder.h"
#include "core/TempConfigFile.h"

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
#if defined(Q_OS_LINUX)
#include <dirent.h>
#endif

#include "core/SftpClientInternal.h"

namespace zerminal {

namespace {

using namespace sftpInternal;

#if defined(Q_OS_LINUX)
// Returns the highest open-file offset for `sourcePath` in a child process.
// -2 means /proc is unavailable for that pid; -1 means the source file is not
// currently open yet.
qint64 childUploadedOffset(qint64 pid, const QString &sourcePath)
{
    struct stat sourceStat {};
    if (::stat(QFile::encodeName(sourcePath).constData(), &sourceStat) != 0)
        return -2;

    const QByteArray fdDirNative =
        QFile::encodeName(QStringLiteral("/proc/%1/fd").arg(pid));
    DIR *dir = ::opendir(fdDirNative.constData());
    if (!dir)
        return -2;
    qint64 best = -1;
    for (;;) {
        errno = 0;
        const struct dirent *entry = ::readdir(dir);
        if (!entry) {
            if (errno != 0) {
                best = -2;
                break;
            }
            break;
        }
        bool numeric = false;
        const QString name = QString::fromLocal8Bit(entry->d_name);
        name.toInt(&numeric);
        if (!numeric)
            continue;
        const QByteArray linkPath = fdDirNative + '/' + QByteArray(entry->d_name);
        char target[4096];
        const ssize_t length = ::readlink(linkPath.constData(), target,
                                          sizeof(target) - 1);
        if (length < 0) {
            if (errno == ENOENT)
                continue;
            best = -2;
            break;
        }
        target[length] = '\0';
        struct stat targetStat {};
        if (::stat(target, &targetStat) != 0) {
            if (errno == ENOENT)
                continue;
            best = -2;
            break;
        }
        if (targetStat.st_dev != sourceStat.st_dev
            || targetStat.st_ino != sourceStat.st_ino) {
            continue;
        }
        const QByteArray fdinfoPath = QFile::encodeName(
            QStringLiteral("/proc/%1/fdinfo/%2").arg(pid).arg(name));
        const int infoFd = ::open(fdinfoPath.constData(), O_RDONLY | O_CLOEXEC);
        if (infoFd < 0) {
            if (errno == ENOENT)
                continue;
            best = -2;
            break;
        }
        char buffer[4096];
        const ssize_t readLength = ::read(infoFd, buffer, sizeof(buffer) - 1);
        const int readError = errno;
        ::close(infoFd);
        if (readLength < 0) {
            if (readError == ENOENT)
                continue;
            best = -2;
            break;
        }
        const QByteArray content(buffer, static_cast<int>(readLength));
        int offset = 0;
        while (offset < content.size()) {
            int lineEnd = content.indexOf('\n', offset);
            if (lineEnd < 0)
                lineEnd = content.size();
            if (content.mid(offset, lineEnd - offset).startsWith("pos:")) {
                bool posOk = false;
                const qint64 pos =
                    content.mid(offset + 4, lineEnd - offset - 4).trimmed().toLongLong(&posOk);
                if (posOk && pos > best)
                    best = pos;
                break;
            }
            offset = lineEnd + 1;
        }
    }
    ::closedir(dir);
    return best;
}
#endif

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
            configFile_ = TempConfigFile::materialize(
                QStringLiteral("zerminal-sftp-XXXXXX"), QStringLiteral("SFTP"),
                build.configText, &configError);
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
        qCDebug(lcSftp) << "System SFTP session starting:" << program_;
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
            ProcessRunner::finishKilledProcess(proc, shutdownStopWaitMs(1000), std::move(cleanup));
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
                const SftpRequestId requestId = job.requestId;
                QTimer::singleShot(0, this, [this, localPath, remotePath, requestId]() {
                    emit transferFinished(false, localPath, remotePath,
                                          QStringLiteral("传输已取消"), requestId);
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

    SftpRequestId listDirectory(const QString &path, bool resolveSymlinks) override
    {
        Job job;
        job.type = JobType::List;
        job.path = path;
        job.resolveSymlinks = resolveSymlinks;
        job.requestId = nextRequestId();
        enqueue(job);
        return job.requestId;
    }
    SftpRequestId resolveSymlink(const QString &path) override
    {
        Job job;
        job.type = JobType::ResolveSymlink;
        job.path = path;
        job.requestId = nextRequestId();
        enqueue(job);
        return job.requestId;
    }
    SftpRequestId uploadFile(const QString &localPath, const QString &remotePath,
                             bool allowOverwrite) override
    {
        Job job;
        job.requestId = nextRequestId();
        job.transferId = ++nextTransferId_;
        job.localPath = localPath;
        job.remotePath = remotePath;
        job.allowOverwrite = allowOverwrite;
        job.tempRemotePath = transferTempPath(remotePath);
        job.type = JobType::UploadStage;
        job.stagedLocalPath = transferTempPath(
            QDir(QDir::tempPath()).filePath(QStringLiteral("zerminal-upload")));
        enqueue(job);
        return job.requestId;
    }
    SftpRequestId downloadFile(const QString &remotePath, const QString &localPath,
                               qint64 totalSize, bool allowOverwrite) override
    {
        Job job;
        job.requestId = nextRequestId();
        job.transferId = ++nextTransferId_;
        job.type = JobType::Download;
        job.localPath = localPath;
        job.remotePath = remotePath;
        job.allowOverwrite = allowOverwrite;
        job.totalSize = totalSize;
        job.tempLocalPath = transferTempPath(localPath);
        enqueue(job);
        return job.requestId;
    }
    SftpRequestId createDirectory(const QString &path) override
    {
        Job job;
        job.type = JobType::Mkdir;
        job.path = path;
        job.requestId = nextRequestId();
        enqueue(job);
        return job.requestId;
    }
    SftpRequestId removeFile(const QString &path) override
    {
        Job job;
        job.type = JobType::Unlink;
        job.path = path;
        job.requestId = nextRequestId();
        enqueue(job);
        return job.requestId;
    }
    SftpRequestId removeDirectory(const QString &path) override
    {
        Job job;
        job.type = JobType::Rmdir;
        job.path = path;
        job.requestId = nextRequestId();
        enqueue(job);
        return job.requestId;
    }
    SftpRequestId renamePath(const QString &sourcePath,
                             const QString &destinationPath) override
    {
        Job job;
        job.type = JobType::RenameCheck;
        job.path = sourcePath;
        job.remotePath = destinationPath;
        job.requestId = nextRequestId();
        enqueue(job);
        return job.requestId;
    }
    SftpRequestId chmodPath(const QString &path, quint32 mode) override
    {
        Job job;
        job.type = JobType::Chmod;
        job.path = path;
        job.targetMode = octalPermissions(mode);
        job.requestId = nextRequestId();
        enqueue(job);
        return job.requestId;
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
        SftpRequestId requestId = kInvalidSftpRequestId;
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
            emit directoryListed(job.path, SftpEntryList(), message, job.requestId);
            break;
        case JobType::ResolveSymlink:
            emit symlinkResolved(job.path, false, message, job.requestId);
            break;
        case JobType::UploadStage:
        case JobType::UploadPut:
        case JobType::UploadCheck:
        case JobType::UploadRename:
        case JobType::Download:
            emit transferFinished(false, job.localPath, job.remotePath, message,
                                  job.requestId);
            break;
        case JobType::Mkdir:
        case JobType::MkdirCheck:
            emit operationFinished(QStringLiteral("mkdir"), false, job.path, message,
                                   job.requestId);
            break;
        case JobType::Unlink:
            emit operationFinished(QStringLiteral("unlink"), false, job.path, message,
                                   job.requestId);
            break;
        case JobType::Rmdir:
            emit operationFinished(QStringLiteral("rmdir"), false, job.path, message,
                                   job.requestId);
            break;
        case JobType::Chmod:
            emit operationFinished(QStringLiteral("chmod"), false, job.path, message,
                                   job.requestId);
            break;
        case JobType::RenameCheck:
        case JobType::Rename:
            emit operationFinished(QStringLiteral("rename"), false, job.path, message,
                                   job.requestId);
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
                                  transferDone_, transferTotal_, currentJob_.requestId);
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
            ProcessRunner::drainChannel(proc, QProcess::StandardOutput, &processStdout_, kMaxSftpProcessOutputBytes, ProcessRunner::BufferPolicy::KeepHead);
        });
        connect(proc, &QProcess::readyReadStandardError, this, [this, proc]() {
            if (process_ != proc)
                return;
            ProcessRunner::drainChannel(proc, QProcess::StandardError, &processStderr_, kMaxSftpProcessErrorBytes, ProcessRunner::BufferPolicy::KeepHead);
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
        ProcessRunner::drainChannel(proc, QProcess::StandardOutput, &processStdout_, kMaxSftpProcessOutputBytes, ProcessRunner::BufferPolicy::KeepHead);
        ProcessRunner::drainChannel(proc, QProcess::StandardError, &processStderr_, kMaxSftpProcessErrorBytes, ProcessRunner::BufferPolicy::KeepHead);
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
                                      transferTotal_, transferTotal_,
                                      currentJob_.requestId);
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
                                      transferDone_, transferTotal_,
                                      transferJob_.requestId);
            }
            return;
        }
        if (transferJob_.type == JobType::UploadPut && transferTotal_ > 0) {
#if defined(Q_OS_LINUX)
            const qint64 pid = process_ ? process_->processId() : 0;
            if (!transferJob_.resumeTransfer && pid > 0) {
                const QString source = transferJob_.stagedLocalPath.isEmpty()
                    ? transferJob_.localPath : transferJob_.stagedLocalPath;
                const qint64 offset = childUploadedOffset(pid, source);
                if (offset != -2) {
                    if (offset >= 0) {
                        const qint64 cap = transferTotal_ > 1
                            ? transferTotal_ - 1 : transferTotal_;
                        const qint64 done = qBound<qint64>(0, offset, cap);
                        if (done > transferDone_) {
                            transferDone_ = done;
                            emit transferProgress(transferJob_.localPath,
                                                  transferJob_.remotePath,
                                                  transferDone_, transferTotal_,
                                                  transferJob_.requestId);
                        }
                    }
                    return;
                }
            }
#endif
            if (!pollProcess_)
                startUploadSizePoll();
        }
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
            ProcessRunner::drainChannel(proc, QProcess::StandardOutput, &pollOutput_, 256 * 1024, ProcessRunner::BufferPolicy::KeepHead);
        });
        connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
                [this, proc, pollRemote](int exitCode, QProcess::ExitStatus status) {
                    ProcessRunner::drainChannel(proc, QProcess::StandardOutput, &pollOutput_, 256 * 1024, ProcessRunner::BufferPolicy::KeepHead);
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
                                                  transferDone_, transferTotal_,
                                                  transferJob_.requestId);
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
            ProcessRunner::finishKilledProcess(proc, shutdownStopWaitMs(300));
        }
        pollOutput_.clear();
        transferJob_ = Job();
        transferTotal_ = 0;
        transferDone_ = 0;
    }

    void deliverListedEntries(const Job &job, SftpEntryList entries)
    {
        if (!job.resolveSymlinks) {
            emit directoryListed(job.path, entries, QString(), job.requestId);
            return;
        }
        Job resolve;
        resolve.type = JobType::ResolveSymlinks;
        resolve.path = job.path;
        resolve.requestId = job.requestId;
        resolve.listEntries = std::move(entries);
        for (int i = 0; i < resolve.listEntries.size(); ++i) {
            const SftpEntry &entry = resolve.listEntries.at(i);
            if (!entry.isSymlink)
                continue;
            resolve.symlinkPaths.append(remoteChildPath(resolve.path, entry.name));
            resolve.symlinkEntryIndexes.append(i);
        }
        if (resolve.symlinkPaths.isEmpty()) {
            emit directoryListed(job.path, resolve.listEntries, QString(),
                                 job.requestId);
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
        return SftpRetryPolicy::backoffDelayMs(spec_.reconnectIntervalMs, attempt);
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
        qCWarning(lcSftp) << "System SFTP connection closed:" << reason;
        emit connectionClosed(reason);
    }

    void scheduleReconnect(const QString &reason)
    {
        const int maxAttempts = SftpRetryPolicy::maxAttempts(spec_.reconnectMaxAttempts);
        if (everReady_ && !reconnectAnnounced_) {
            reconnectAnnounced_ = true;
            qCWarning(lcSftp) << "System SFTP connection lost:" << reason;
            emit connectionLost(reason);
        }
        if (!SftpRetryPolicy::shouldScheduleReconnect(
                spec_.autoReconnect, stopping_ || !started_,
                reconnectAttempt_, spec_.reconnectMaxAttempts)) {
            giveUpConnection(reason);
            return;
        }
        ++reconnectAttempt_;
        reconnectPending_ = true;
        const int delay = reconnectDelayMs(reconnectAttempt_);
        qCDebug(lcSftp) << "System SFTP reconnect scheduled:" << reconnectAttempt_
                        << "/" << maxAttempts << "delayMs=" << delay;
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
            cleanup.requestId = currentJob_.requestId;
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
                qCWarning(lcSftp) << "System SFTP session failed:" << message;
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
                qCInfo(lcSftp) << "System SFTP connection recovered:" << homePath;
                emit connectionRecovered(homePath);
                jobActive_ = false;
                return;
            }
            everReady_ = true;
            qCInfo(lcSftp) << "System SFTP ready:" << homePath;
            emit ready(homePath);
            jobActive_ = false;
            return;
        }
        case JobType::List: {
            if (!success) {
                emit directoryListed(currentJob_.path, SftpEntryList(), error,
                                     currentJob_.requestId);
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
                                                 QStringLiteral("解析目录列表失败"),
                                                 listJob.requestId);
                            jobActive_ = false;
                            runNext();
                            return;
                        } catch (...) {
                            emit directoryListed(listJob.path, SftpEntryList(),
                                                 QStringLiteral("解析目录列表失败"),
                                                 listJob.requestId);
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
            emit directoryListed(currentJob_.path, currentJob_.listEntries, QString(),
                                 currentJob_.requestId);
            break;
        }
        case JobType::ResolveSymlink:
            if (!success) {
                emit symlinkResolved(currentJob_.path, false, error,
                                     currentJob_.requestId);
            } else {
                emit symlinkResolved(currentJob_.path,
                                     listingFollowsToDirectory(out), QString(),
                                     currentJob_.requestId);
            }
            break;
        case JobType::UploadStage: {
            if (!success) {
                localUploadStages_.remove(currentJob_.stagedLocalPath);
                emit transferFinished(false, currentJob_.localPath,
                                      currentJob_.remotePath, error,
                                      currentJob_.requestId);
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
                                          kSftpTransferMaxRetries, error,
                                          currentJob_.requestId);
                    queue_.enqueue(currentJob_);
                    break;
                }
                queueCleanupTemp();
                emit transferFinished(false, currentJob_.localPath,
                                      currentJob_.remotePath, error,
                                      currentJob_.requestId);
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
                                      currentJob_.remotePath, error,
                                      currentJob_.requestId);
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
                        .arg(currentJob_.remotePath),
                    currentJob_.requestId);
                break;
            }
            if (targetFound && !targetEntry.isRegularFile) {
                queueCleanupTemp();
                emit transferFinished(
                    false, currentJob_.localPath, currentJob_.remotePath,
                    QStringLiteral("远端目标不是普通文件，拒绝覆盖：%1")
                        .arg(currentJob_.remotePath),
                    currentJob_.requestId);
                break;
            }
            if (targetFound && !currentJob_.allowOverwrite) {
                queueCleanupTemp();
                emit transferFinished(
                    false, currentJob_.localPath, currentJob_.remotePath,
                    QStringLiteral("远端文件已存在，未确认覆盖：%1")
                        .arg(currentJob_.remotePath),
                    currentJob_.requestId);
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
                cleanup.requestId = currentJob_.requestId;
                cleanup.reportTransferAfterCleanup = true;
                queue_.prepend(cleanup);
                break;
            }
            if (!success || !currentJob_.allowOverwrite)
                queueCleanupTemp();
            emit transferFinished(success, currentJob_.localPath,
                                  currentJob_.remotePath, error,
                                  currentJob_.requestId);
            break;
        case JobType::Download:
            if (!success && retryTransfer) {
                ++currentJob_.transferRetry;
                currentJob_.resumeTransfer = true;
                emit transferRetrying(currentJob_.localPath, currentJob_.remotePath,
                                      currentJob_.transferRetry,
                                      kSftpTransferMaxRetries, error,
                                      currentJob_.requestId);
                queue_.enqueue(currentJob_);
                break;
            }
            emit transferFinished(success, currentJob_.localPath,
                                  currentJob_.remotePath, error,
                                  currentJob_.requestId);
            break;
        case JobType::MkdirCheck: {
            if (!success) {
                emit operationFinished(QStringLiteral("mkdir"), false,
                                       currentJob_.path, error,
                                       currentJob_.requestId);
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
                                           currentJob_.path, QString(),
                                           currentJob_.requestId);
                else
                    emit operationFinished(
                        QStringLiteral("mkdir"), false, currentJob_.path,
                        QStringLiteral("远端路径已存在且不是目录：%1")
                            .arg(currentJob_.path),
                        currentJob_.requestId);
                break;
            }
            Job mkdir;
            mkdir.type = JobType::Mkdir;
            mkdir.path = currentJob_.path;
            mkdir.requestId = currentJob_.requestId;
            queue_.enqueue(mkdir);
            break;
        }
        case JobType::Mkdir:
            emit operationFinished(QStringLiteral("mkdir"), success, currentJob_.path,
                                   error, currentJob_.requestId);
            break;
        case JobType::Unlink:
            emit operationFinished(QStringLiteral("unlink"), success, currentJob_.path,
                                   error, currentJob_.requestId);
            break;
        case JobType::Rmdir:
            emit operationFinished(QStringLiteral("rmdir"), success, currentJob_.path,
                                   error, currentJob_.requestId);
            break;
        case JobType::Chmod:
            emit operationFinished(QStringLiteral("chmod"), success, currentJob_.path,
                                   error, currentJob_.requestId);
            break;
        case JobType::RenameCheck: {
            if (!success) {
                emit operationFinished(QStringLiteral("rename"), false,
                                       currentJob_.path, error,
                                       currentJob_.requestId);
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
                    QStringLiteral("目标名称已存在，未覆盖：%1")
                        .arg(currentJob_.remotePath),
                    currentJob_.requestId);
                break;
            }
            Job rename = currentJob_;
            rename.type = JobType::Rename;
            queue_.enqueue(rename);
            break;
        }
        case JobType::Rename:
            emit operationFinished(QStringLiteral("rename"), success,
                                   currentJob_.path, error,
                                   currentJob_.requestId);
            break;
        case JobType::CleanupTemp:
            if (currentJob_.reportTransferAfterCleanup) {
                emit transferFinished(true, currentJob_.localPath,
                                      currentJob_.remotePath, QString(),
                                      currentJob_.requestId);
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

namespace sftpInternal {

SftpClient *createSystemSftpClient(const SftpLaunchSpec &spec, QObject *parent)
{
    return new SystemSftpClient(spec, parent);
}

} // namespace sftpInternal

} // namespace zerminal
