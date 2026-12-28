#pragma once

#include "core/SftpTypes.h"

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

class QProcess;
class QTimer;

namespace zerminal {

enum class SystemSftpJobType {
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

struct SystemSftpJob {
    SystemSftpJobType type = SystemSftpJobType::Pwd;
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

QString systemSftpBatchCommand(const SystemSftpJob &job);

/// Transfer progress tracker for the system sftp backend.  On Linux it reads
/// /proc/<pid>/fdinfo to estimate upload progress; other platforms (or when
/// /proc is unavailable) fall back to a short `ls -l` probe.
class SystemSftpTransferMonitor : public QObject {
    Q_OBJECT

public:
    explicit SystemSftpTransferMonitor(QObject *parent = nullptr);

    void beginTransfer(bool upload, const QString &localPath,
                       const QString &remotePath, qint64 totalSize,
                       qint64 initialDone, const QString &sourcePath,
                       const QString &tempRemotePath, bool resumeTransfer,
                       SftpRequestId requestId);
    void startPolling(const QString &program, const QStringList &args,
                      QProcess *process);
    void finish(bool success);
    void stop();

    qint64 done() const { return done_; }
    qint64 total() const { return total_; }

signals:
    void progress(const QString &localPath, const QString &remotePath,
                  qint64 done, qint64 total, SftpRequestId requestId);

private:
    void poll();
    void startUploadSizePoll();

    QTimer *timer_ = nullptr;
    QProcess *uploadProcess_ = nullptr;
    QProcess *pollProcess_ = nullptr;
    QByteArray pollOutput_;
    QString program_;
    QStringList args_;
    QString localPath_;
    QString remotePath_;
    QString sourcePath_;
    QString tempRemotePath_;
    qint64 total_ = 0;
    qint64 done_ = 0;
    SftpRequestId requestId_ = kInvalidSftpRequestId;
    bool upload_ = false;
    bool resumeTransfer_ = false;
    bool active_ = false;
};

} // namespace zerminal
