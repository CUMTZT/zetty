#pragma once

#include "core/ITerminalTransport.h"
#include "core/Models.h"
#include "core/SftpTypes.h"
#include "core/SshDiagnostics.h"
#include "core/SshPrompt.h"

#include <QObject>
#include <QString>

#include <functional>
#include <memory>

namespace zerminal {

struct BuiltinSshSession;

/// Asynchronous libssh2-backed terminal/SFTP/tunnel transports for the built-in
/// SSH backend.
///
/// The worker thread handles socket I/O and libssh2. Password/passphrase/host
/// key/MFA prompts are marshalled to the GUI thread through a prompt handler.
class BuiltinSshBackend : public QObject, public ITerminalTransport {
    Q_OBJECT

public:
    using PromptHandler = SshPromptHandler;

    explicit BuiltinSshBackend(QObject *parent = nullptr);
    ~BuiltinSshBackend() override;

    void setPromptHandler(PromptHandler handler) { promptHandler_ = std::move(handler); }

    bool start(const BuiltinSshPlan &plan, int cols, int rows, QString *error = nullptr);
    bool startSftp(const BuiltinSshPlan &plan, QString *error = nullptr);
    bool startTunnel(const BuiltinSshPlan &plan, const SshTunnel &tunnel,
                     QString *error = nullptr);
    void write(const QByteArray &data);
    bool sendInput(const QByteArray &data) override
    {
        write(data);
        return true;
    }
    qint64 writeCapacity() const override { return maxInputBufferBytes(); }
    bool isAsyncWriteManaged() const override { return true; }
    /// Upper bound for buffered terminal input in the worker.
    static qint64 maxInputBufferBytes();
    /// Bytes accepted from the UI but not yet written to the remote shell.
    qint64 pendingWriteBytes() const;
    void resize(int cols, int rows);
    void resizeTransport(int cols, int rows) override { resize(cols, rows); }
    void stop();
    void stopTransport() override { stop(); }
    bool isTransportRunning() const override { return isRunning(); }

    /// SFTP operations (valid after sftpReady()).
    void listSftpDirectory(const QString &path, bool resolveSymlinks = true,
                           SftpRequestId requestId = kInvalidSftpRequestId);
    void resolveSftpPath(const QString &path,
                         SftpRequestId requestId = kInvalidSftpRequestId);
    void uploadSftpFile(const QString &localPath, const QString &remotePath,
                        bool allowOverwrite = false,
                        const QString &tempRemotePath = QString(),
                        bool resume = false,
                        bool keepTempOnFailure = false,
                        SftpRequestId requestId = kInvalidSftpRequestId);
    void downloadSftpFile(const QString &remotePath, const QString &localPath,
                          bool allowOverwrite = false,
                          const QString &tempLocalPath = QString(),
                          bool resume = false,
                          bool keepTempOnFailure = false,
                          SftpRequestId requestId = kInvalidSftpRequestId);
    void cancelSftpTransfers();
    void createSftpDirectory(const QString &path,
                             SftpRequestId requestId = kInvalidSftpRequestId);
    void removeSftpFile(const QString &path,
                        SftpRequestId requestId = kInvalidSftpRequestId);
    void removeSftpDirectory(const QString &path,
                             SftpRequestId requestId = kInvalidSftpRequestId);
    void renameSftpPath(const QString &sourcePath, const QString &destinationPath,
                        SftpRequestId requestId = kInvalidSftpRequestId);
    void chmodSftpPath(const QString &path, quint32 mode,
                       SftpRequestId requestId = kInvalidSftpRequestId);

    bool isRunning() const { return session_ != nullptr; }

signals:
    void connected();
    void connectionProgress(const zerminal::SshConnectionDiagnostic &progress);
    void dataReceived(const QByteArray &data);
    void finished(int exitCode, bool normalExit, const QString &message);
    /// Emitted whenever the worker thread releases the active session,
    /// including intentional stops where `finished` is suppressed.
    void stopped();
    /// A write was refused because the queued input already reached its
    /// safety bound.  Previously accepted bytes are preserved.
    void writeRejected();
    /// Worker-reported terminal input buffer size after accepting or sending
    /// bytes.  `acceptedBytes` is nonzero only for a newly accepted write.
    void inputBufferChanged(qint64 pendingBytes, qint64 acceptedBytes);

    void sftpReady(const QString &homePath);
    void sftpDirectoryListed(const QString &path, const zerminal::SftpEntryList &entries,
                             const QString &error, zerminal::SftpRequestId requestId);
    void sftpPathResolved(const QString &path, bool isDirectory, const QString &error,
                          zerminal::SftpRequestId requestId);
    void sftpTransferProgress(const QString &localPath, const QString &remotePath,
                              qint64 done, qint64 total,
                              zerminal::SftpRequestId requestId);
    void sftpTransferFinished(bool success, const QString &localPath,
                              const QString &remotePath, const QString &error,
                              zerminal::SftpRequestId requestId);
    void sftpTransferRetrying(const QString &localPath, const QString &remotePath,
                              int attempt, int maxAttempts, const QString &error,
                              zerminal::SftpRequestId requestId);
    void sftpOperationFinished(const QString &action, bool success, const QString &path,
                               const QString &error,
                               zerminal::SftpRequestId requestId);

private:
    enum class WorkerMode {
        Terminal,
        Sftp,
        Tunnel,
    };
    bool startWorker(const BuiltinSshPlan &plan, int cols, int rows, WorkerMode mode,
                     const SshTunnel &tunnel, QString *error);
    bool acceptsRequests() const;

    Q_SIGNAL void stopRequested();
    Q_SIGNAL void outputDrained();
    Q_SIGNAL void writeRequested(const QByteArray &data);
    Q_SIGNAL void resizeRequested(int cols, int rows);
    Q_SIGNAL void listRequested(const QString &path, bool resolveSymlinks,
                                SftpRequestId requestId);
    Q_SIGNAL void resolveRequested(const QString &path, SftpRequestId requestId);
    Q_SIGNAL void uploadRequested(const QString &localPath, const QString &remotePath,
                                  bool allowOverwrite, quint64 transferId,
                                  const QString &tempRemotePath, bool resume,
                                  bool keepTempOnFailure, SftpRequestId requestId);
    Q_SIGNAL void downloadRequested(const QString &remotePath, const QString &localPath,
                                    bool allowOverwrite, quint64 transferId,
                                    const QString &tempLocalPath, bool resume,
                                    bool keepTempOnFailure, SftpRequestId requestId);
    Q_SIGNAL void mkdirRequested(const QString &path, SftpRequestId requestId);
    Q_SIGNAL void unlinkRequested(const QString &path, SftpRequestId requestId);
    Q_SIGNAL void rmdirRequested(const QString &path, SftpRequestId requestId);
    Q_SIGNAL void renameRequested(const QString &sourcePath, const QString &destinationPath,
                                  SftpRequestId requestId);
    Q_SIGNAL void chmodRequested(const QString &path, quint32 mode,
                                 SftpRequestId requestId);

    PromptHandler promptHandler_;
    std::shared_ptr<BuiltinSshSession> session_;
    quint64 nextSftpTransferId_ = 0;
};

} // namespace zerminal
