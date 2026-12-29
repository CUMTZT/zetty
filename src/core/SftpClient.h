#pragma once

#include "core/Models.h"
#include "core/SftpTypes.h"
#include "core/SshPrompt.h"

#include <QObject>
#include <QString>
#include <atomic>
#include <functional>
#include <optional>

namespace zerminal {

/// Everything needed to open an SFTP browser. OpenSSH profiles use the system
/// sftp client (and share the terminal's authenticated OpenSSH session when it
/// exists); built-in profiles use the libssh2 SFTP implementation.
struct SftpLaunchSpec {
    bool useSystemSftp = false;
    BuiltinSshPlan builtinPlan;
    SshProfile profile;
    QVector<JumpHost> jumpHosts;
    SshSettings sshSettings;
    /// Exact OpenSSH ControlPath captured with the terminal's SSH snapshot.
    QString controlPath;
    QString sftpProgram;
    QString knownHostsPath;
    /// Initial remote directory reported by the terminal (OSC 7 / OSC 1337).
    /// Empty means fall back to the SFTP home directory.
    QString initialDirectory;
    /// Automatic reconnection policy for transient connection failures.
    bool autoReconnect = false;
    int reconnectMaxAttempts = 3;
    int reconnectIntervalMs = 2000;
};

using SftpPromptHandler = SshPromptHandler;

/// Backend-independent SFTP operations consumed by the SFTP panel.
class SftpClient : public QObject {
    Q_OBJECT

public:
    explicit SftpClient(QObject *parent = nullptr)
        : QObject(parent)
    {
        qRegisterMetaType<SftpRequestId>("SftpRequestId");
        qRegisterMetaType<SftpRequestId>("zerminal::SftpRequestId");
    }
    ~SftpClient() override = default;

    virtual bool start(QString *error = nullptr) = 0;
    virtual void stop() = 0;
    /// Reconnects after a connection loss, retaining queued transfers and
    /// their staging files so interrupted transfers can resume.
    virtual bool reconnect(QString *error = nullptr) = 0;
    /// Replaces the endpoint snapshot used by a later reconnect attempt.
    virtual void updateLaunchSpec(const SftpLaunchSpec &spec) = 0;
    /// Cancels the in-flight and queued upload/download requests without
    /// closing the SFTP session.  Cancelled requests still finish through
    /// transferFinished(false, ..., "传输已取消").
    virtual void cancelTransfers() = 0;
    /// `resolveSymlinks` controls whether all symlink targets are probed to
    /// mark directory links as navigable.  The SFTP browser and scan callers
    /// disable it to avoid one remote query per symlink; the browser resolves
    /// individual links on activation via resolveSymlink().
    /// Every asynchronous method returns a unique request id; completion
    /// signals carry the same id as their last argument.  Implementations
    /// must deliver completion/progress signals asynchronously and never emit
    /// them synchronously before the request method returns, so callers can
    /// record the returned id before matching signals arrive.
    virtual SftpRequestId listDirectory(const QString &path, bool resolveSymlinks = true) = 0;
    /// Resolves one symlink target type on demand (used by lazy UI activation)
    /// without probing every symlink in its parent directory.
    virtual SftpRequestId resolveSymlink(const QString &path) = 0;
    virtual SftpRequestId uploadFile(const QString &localPath, const QString &remotePath,
                                     bool allowOverwrite = false) = 0;
    virtual SftpRequestId downloadFile(const QString &remotePath, const QString &localPath,
                                       qint64 totalSize = -1,
                                       bool allowOverwrite = false) = 0;
    virtual SftpRequestId createDirectory(const QString &path) = 0;
    virtual SftpRequestId removeFile(const QString &path) = 0;
    virtual SftpRequestId removeDirectory(const QString &path) = 0;
    virtual SftpRequestId renamePath(const QString &sourcePath,
                                     const QString &destinationPath) = 0;
    virtual SftpRequestId chmodPath(const QString &path, quint32 mode) = 0;

    static SftpClient *create(const SftpLaunchSpec &spec, SftpPromptHandler promptHandler,
                              QObject *parent = nullptr);

protected:
    SftpRequestId nextRequestId();

signals:
    void ready(const QString &homePath);
    void directoryListed(const QString &path, const SftpEntryList &entries,
                         const QString &error, SftpRequestId requestId);
    void symlinkResolved(const QString &path, bool isDirectory, const QString &error,
                         SftpRequestId requestId);
    void transferProgress(const QString &localPath, const QString &remotePath,
                          qint64 done, qint64 total, SftpRequestId requestId);
    void transferFinished(bool success, const QString &localPath,
                          const QString &remotePath, const QString &error,
                          SftpRequestId requestId);
    /// Emitted before automatically retrying a failed upload/download.  The
    /// staging files are kept so the retry resumes from the current offset.
    void transferRetrying(const QString &localPath, const QString &remotePath,
                          int attempt, int maxAttempts, const QString &error,
                          SftpRequestId requestId);
    void operationFinished(const QString &action, bool success, const QString &path,
                           const QString &error, SftpRequestId requestId);
    /// The live SFTP connection was lost; automatic reconnection is pending.
    void connectionLost(const QString &message);
    /// An automatic reconnect attempt has been scheduled.
    void reconnectScheduled(int attempt, int maxAttempts, int delayMs,
                            const QString &reason);
    /// A reconnect attempt succeeded; queued work resumes automatically.
    void connectionRecovered(const QString &homePath);
    void connectionClosed(const QString &message);

private:
    std::atomic<SftpRequestId> nextRequestId_{0};
};

/// Builds an SFTP launch spec from the immutable SSH snapshot of a terminal
/// session.  The result uses the profile, jump chain, backend, settings and
/// built-in connection plan captured when the terminal was started, so a
/// running pane's terminal and SFTP sidebar always target the same endpoint.
SftpLaunchSpec sftpLaunchSpecForSession(const LaunchSpec &launch,
                                        const QString &initialDirectory = QString());

struct SshResolvedConfig;

/// Only offer a separate interactive SFTP connection when the server
/// explicitly advertises it and the effective OpenSSH endpoint matches.
std::optional<BuiltinSshPlan> interactiveSftpPlan(const SftpLaunchSpec &spec,
                                                 const QString &failure,
                                                 const SshResolvedConfig &resolved);

/// Number of background remote staging-cleanup processes still pending.
int pendingRemoteCleanupCount();
/// Starts the one shared SFTP close-phase budget used by both per-panel stop
/// waits and the final background-cleanup flush.
void beginRemoteCleanupShutdown(int timeoutMs);
/// Gives the event loop the remaining shared budget to finish SFTP cleanup.
void waitForPendingRemoteCleanup();
/// Convenience overload: starts a shutdown budget when none is active.
void waitForPendingRemoteCleanup(int timeoutMs);

} // namespace zerminal
