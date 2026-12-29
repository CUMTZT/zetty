#include "core/SystemSftpSupport.h"

#include "core/ProcessRunner.h"
#include "core/SftpClientInternal.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTimer>

#include <cerrno>
#include <cstring>
#if defined(Q_OS_LINUX)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <dirent.h>
#endif

namespace zerminal {

using namespace sftpInternal;

namespace {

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

} // namespace

QString systemSftpBatchCommand(const SystemSftpJob &job)
{
    using JobType = SystemSftpJobType;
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

SystemSftpTransferMonitor::SystemSftpTransferMonitor(QObject *parent)
    : QObject(parent)
{
    timer_ = new QTimer(this);
    timer_->setInterval(300);
    connect(timer_, &QTimer::timeout, this, [this]() { poll(); });
}

void SystemSftpTransferMonitor::beginTransfer(
    bool upload, const QString &localPath, const QString &remotePath,
    qint64 totalSize, qint64 initialDone, const QString &sourcePath,
    const QString &tempRemotePath, bool resumeTransfer, SftpRequestId requestId)
{
    stop();
    upload_ = upload;
    localPath_ = localPath;
    remotePath_ = remotePath;
    total_ = qMax<qint64>(0, totalSize);
    done_ = qBound<qint64>(0, initialDone, total_);
    sourcePath_ = sourcePath;
    tempRemotePath_ = tempRemotePath;
    resumeTransfer_ = resumeTransfer;
    requestId_ = requestId;
    active_ = true;
}

void SystemSftpTransferMonitor::startPolling(const QString &program,
                                             const QStringList &args,
                                             QProcess *process)
{
    if (!active_)
        return;
    program_ = program;
    args_ = args;
    uploadProcess_ = process;
    timer_->start();
}

void SystemSftpTransferMonitor::finish(bool success)
{
    if (!active_)
        return;
    if (success) {
        done_ = total_;
        emit progress(localPath_, remotePath_, total_, total_, requestId_);
    }
    stop();
}

void SystemSftpTransferMonitor::stop()
{
    if (timer_)
        timer_->stop();
    if (pollProcess_) {
        QProcess *proc = pollProcess_;
        pollProcess_ = nullptr;
        QObject::disconnect(proc, nullptr, this, nullptr);
        ProcessRunner::finishKilledProcess(proc, shutdownStopWaitMs(300));
    }
    pollOutput_.clear();
    uploadProcess_ = nullptr;
    program_.clear();
    args_.clear();
    localPath_.clear();
    remotePath_.clear();
    sourcePath_.clear();
    tempRemotePath_.clear();
    total_ = 0;
    done_ = 0;
    requestId_ = kInvalidSftpRequestId;
    upload_ = false;
    resumeTransfer_ = false;
    active_ = false;
}

void SystemSftpTransferMonitor::poll()
{
    if (!active_ || !timer_ || !timer_->isActive())
        return;
    if (!upload_) {
        if (total_ <= 0)
            return;
        const QString watchPath = sourcePath_.isEmpty() ? localPath_ : sourcePath_;
        const qint64 done = qMin<qint64>(total_, QFileInfo(watchPath).size());
        if (done > done_) {
            done_ = done;
            emit progress(localPath_, remotePath_, done_, total_, requestId_);
        }
        return;
    }
    if (total_ > 0) {
#if defined(Q_OS_LINUX)
        const qint64 pid = uploadProcess_ ? uploadProcess_->processId() : 0;
        if (!resumeTransfer_ && pid > 0) {
            const qint64 offset = childUploadedOffset(pid, sourcePath_);
            if (offset != -2) {
                if (offset >= 0) {
                    const qint64 cap = total_ > 1 ? total_ - 1 : total_;
                    const qint64 done = qBound<qint64>(0, offset, cap);
                    if (done > done_) {
                        done_ = done;
                        emit progress(localPath_, remotePath_, done_, total_, requestId_);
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

void SystemSftpTransferMonitor::startUploadSizePoll()
{
    auto *proc = new QProcess(this);
    pollProcess_ = proc;
    pollOutput_.clear();
    proc->setProcessChannelMode(QProcess::SeparateChannels);
    proc->setStandardErrorFile(QProcess::nullDevice());
    proc->setProcessEnvironment(sftpProcessEnvironment());
    const QString pollRemote = tempRemotePath_.isEmpty() ? remotePath_ : tempRemotePath_;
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
        ProcessRunner::drainChannel(proc, QProcess::StandardOutput, &pollOutput_,
                                    256 * 1024, ProcessRunner::BufferPolicy::KeepHead);
    });
    connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, proc, pollRemote](int exitCode, QProcess::ExitStatus status) {
                ProcessRunner::drainChannel(proc, QProcess::StandardOutput, &pollOutput_,
                                            256 * 1024, ProcessRunner::BufferPolicy::KeepHead);
                const QByteArray output = pollOutput_;
                pollOutput_.clear();
                proc->deleteLater();
                if (pollProcess_ == proc)
                    pollProcess_ = nullptr;
                if (!active_ || status != QProcess::NormalExit || exitCode != 0)
                    return;
                const SftpEntryList entries = parseListing(output);
                const QString remote = pollRemote;
                const QString name = remote.section(QLatin1Char('/'), -1);
                for (const SftpEntry &entry : entries) {
                    if (entry.name != name && entry.name != remote)
                        continue;
                    const qint64 done = qMin<qint64>(
                        total_, static_cast<qint64>(entry.size));
                    if (done > done_) {
                        done_ = done;
                        emit progress(localPath_, remotePath_, done_, total_,
                                      requestId_);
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

} // namespace zerminal
