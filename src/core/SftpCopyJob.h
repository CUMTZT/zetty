#pragma once

#include "core/SftpClient.h"
#include "core/SftpTreeScanner.h"
#include "core/SftpTypes.h"

#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

#include <memory>

class QTemporaryDir;

namespace zerminal {

/// Copies files and directories between remote SFTP locations through local
/// temporary storage.  The job is driven by SftpClient callbacks so both SFTP
/// backends share the same recursive copy and progress behavior.
class SftpCopyJob : public QObject {
    Q_OBJECT

public:
    struct Source {
        QString remotePath;
        QString targetPath;
        bool directory = false;
        qint64 size = 0;
    };

    explicit SftpCopyJob(SftpClient *client, const QVector<Source> &sources,
                         int initialSkipped = 0, QObject *parent = nullptr);
    ~SftpCopyJob() override;

    void start();
    void cancel();
    void abort();
    bool isActive() const;

    /// Returns the original name when it is free; otherwise adds a Chinese
    /// copy suffix while preserving a file extension.  The chosen name is
    /// inserted into used if provided.
    static QString availableCopyName(const QString &name, bool directory,
                                     QSet<QString> *used);

    void handleDirectoryListed(const QString &path, const QVector<SftpEntry> &entries,
                               const QString &error, SftpRequestId requestId);
    void handleTransferProgress(const QString &localPath, const QString &remotePath,
                                qint64 done, qint64 total, SftpRequestId requestId);
    void handleTransferFinished(bool success, const QString &localPath,
                                const QString &remotePath, const QString &error,
                                SftpRequestId requestId);
    void handleOperationFinished(const QString &action, bool success, const QString &path,
                                 const QString &error, SftpRequestId requestId);

signals:
    void statusChanged(const QString &status);
    void progress(const QString &name, qint64 done, qint64 total);
    void finished(bool success, const QString &message, int skipped);
    void canceled(const QString &message, int skipped);

private:
    enum class Phase {
        Idle,
        Scanning,
        Downloading,
        CreatingDirectories,
        Uploading,
        Cleaning,
        Finished,
    };

    struct Directory {
        QString source;
        QString target;
        int depth = 0;
    };

    struct File {
        QString source;
        QString target;
        QString localPath;
        qint64 size = 0;
    };

    void requestNextDirectory();
    void requestNextMkdir();
    void beginDownloads();
    void beginCreateDirectories();
    void beginUploads();
    void beginFailureCleanup();
    void finishFailure();
    void finishCanceled();
    void finish(bool success, const QString &message);
    void cleanup();
    QString nextLocalPath();

    QPointer<SftpClient> client_;
    QVector<Source> sources_;
    SftpBfsQueue<Directory> pendingDirectories_;
    QVector<Directory> directories_;
    QVector<File> files_;
    QStringList createdFiles_;
    QStringList createdDirectories_;
    SftpBfsQueue<Directory> pendingMkdirs_;
    QString scanCurrentSource_;
    QString scanCurrentTarget_;
    int scanCurrentDepth_ = 0;
    SftpRequestId scanRequestId_ = kInvalidSftpRequestId;
    SftpRequestId mkdirRequestId_ = kInvalidSftpRequestId;
    QSet<SftpRequestId> activeTransferIds_;
    QSet<SftpRequestId> cleanupRequestIds_;
    std::unique_ptr<QTemporaryDir> temp_;
    Phase phase_ = Phase::Idle;
    int downloadRemaining_ = 0;
    int uploadRemaining_ = 0;
    int cleanupRemaining_ = 0;
    int skipped_ = 0;
    qint64 totalScannedBytes_ = 0;
    bool cleanupFailed_ = false;
    bool cancelRequested_ = false;
    QString firstError_;
};

} // namespace zerminal
