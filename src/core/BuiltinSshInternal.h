#pragma once

#include "core/SocketCompat.h"

#include "core/ByteQueue.h"
#include "core/CredentialVaultKey.h"
#include "core/DnsResolver.h"
#include "core/Models.h"
#include "core/SftpTypes.h"
#include "core/Socks5Protocol.h"
#include "core/SshDiagnostics.h"
#include "core/SshPrompt.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QTimer>

#include <libssh2.h>
#include <libssh2_sftp.h>


#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <vector>

class QSocketNotifier;

namespace zerminal {

// Shared by the GUI and worker, so cancelling never depends on either QObject
// still being alive, nor on the worker servicing a queued event.
struct BuiltinSshSession {
    std::atomic<bool> cancelled{false};
    // All upload/download requests with an id at or below this value are
    // cancelled.  New requests receive larger ids, so cancelling a batch does
    // not poison later transfers on the same connection.
    std::atomic<quint64> sftpTransferCancelUpTo{0};
    std::atomic<int> queuedOutputBytes{0};
    std::atomic<int> queuedInputBytes{0};
    std::mutex mutex;
    std::condition_variable promptReady;
    std::optional<SshPromptResponse> response;
    std::set<SocketHandle> sockets;

    bool cancel();
    bool watchSocket(SocketHandle fd);
    void closeSocket(SocketHandle fd);
    void answerPrompt(SshPromptResponse answer);
};

namespace builtin_ssh {

constexpr int kKeepAliveDispatchMs = 15000;
constexpr size_t kMaxRelayBuffer = 512 * 1024;
constexpr size_t kMaxTunnelBuffer = 256 * 1024;
constexpr int kMaxTunnelClients = 32;
constexpr int kTunnelPollIntervalMs = 250;
constexpr int kMaxSocksHandshake = 1024;
constexpr int kMaxOutputPerPump = 64 * 1024;
constexpr int kMaxQueuedOutput = 256 * 1024;
constexpr qint64 kMaxInputBufferBytes = 16 * 1024 * 1024;
constexpr int kKeepAliveIntervalSeconds = 30;
#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
constexpr int kSendFlags = 0;
#else
constexpr int kSendFlags = MSG_NOSIGNAL;
#endif

using TunnelAddress = ResolvedAddress;

void ensureLibssh2();
QString sessionError(LIBSSH2_SESSION *session, const QString &fallback);
QString sftpError(LIBSSH2_SESSION *session, LIBSSH2_SFTP *sftp,
                  const QString &fallback);
bool createSocketPair(SocketHandle fds[2]);
SocketHandle connectTcp(const QString &host, int port, int timeoutMs,
               const std::atomic<bool> &cancel, QString *error);
SocketHandle createTunnelListener(const QString &address, int port, int *errorCode,
                         QString *error);
QString hostKeyTypeName(const char *key, size_t keyLen);
QString hostKeyFingerprint(const char *key, size_t keyLen);
bool keyFileLooksEncrypted(const QString &path);

// Jump relay: bridges a direct-tcpip channel on one libssh2 session to a
// socketpair so each libssh2 session stays single-threaded.
class Relay {
public:
    Relay(LIBSSH2_SESSION *session, LIBSSH2_CHANNEL *channel, SocketHandle sessionFd);
    ~Relay();

    bool start(QString *error);
    SocketHandle takePeerFd();
    LIBSSH2_CHANNEL *channel() const { return channel_; }
    LIBSSH2_SESSION *session() const { return session_; }
    void stop();

private:
    void run();

    LIBSSH2_SESSION *session_ = nullptr;
    LIBSSH2_CHANNEL *channel_ = nullptr;
    SocketHandle sessionFd_ = invalidSocket;
    SocketHandle peerFd_ = invalidSocket;
    SocketHandle clientFd_ = invalidSocket;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

} // namespace builtin_ssh

class BuiltinSshWorker : public QObject {
    Q_OBJECT

public:
    explicit BuiltinSshWorker(std::shared_ptr<BuiltinSshSession> session);
    ~BuiltinSshWorker() override;

public slots:
    void startConnection(zerminal::BuiltinSshPlan plan, int cols, int rows);
    void startSftp(zerminal::BuiltinSshPlan plan);
    void startTunnel(zerminal::BuiltinSshPlan plan, zerminal::SshTunnel tunnel);
    void writeData(const QByteArray &data);
    void resizePty(int cols, int rows);
    void requestStop();
    void listSftpDirectory(const QString &path, bool resolveSymlinks,
                           zerminal::SftpRequestId requestId);
    void resolveSftpPath(const QString &path, zerminal::SftpRequestId requestId);
    void uploadSftpFile(const QString &localPath, const QString &remotePath,
                        bool allowOverwrite, quint64 transferId,
                        const QString &tempRemotePath, bool resume,
                        bool keepTempOnFailure, zerminal::SftpRequestId requestId);
    void downloadSftpFile(const QString &remotePath, const QString &localPath,
                          bool allowOverwrite, quint64 transferId,
                          const QString &tempLocalPath, bool resume,
                          bool keepTempOnFailure, zerminal::SftpRequestId requestId);
    void createSftpDirectory(const QString &path, zerminal::SftpRequestId requestId);
    void removeSftpFile(const QString &path, zerminal::SftpRequestId requestId);
    void removeSftpDirectory(const QString &path, zerminal::SftpRequestId requestId);
    void renameSftpPath(const QString &sourcePath, const QString &destinationPath,
                        zerminal::SftpRequestId requestId);
    void chmodSftpPath(const QString &path, quint32 mode,
                       zerminal::SftpRequestId requestId);
    void onOutputDrained();

signals:
    void promptRequested(const zerminal::SshPromptRequest &request);
    void connected();
    void connectionProgress(const zerminal::SshConnectionDiagnostic &progress);
    void dataReceived(const QByteArray &data);
    void finished(int exitCode, bool normalExit, const QString &message);
    void writeRejected();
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

private slots:
    void pump();

private:
    bool sftpTransferCanceled(quint64 transferId) const
    {
        return transferId != 0 && session_
            && session_->sftpTransferCancelUpTo.load() >= transferId;
    }

    struct Node {
        LIBSSH2_SESSION *session = nullptr;
        SocketHandle fd = invalidSocket;
        bool authenticated = false;
    };
    struct TunnelClient {
        SocketHandle fd = invalidSocket;
        LIBSSH2_CHANNEL *channel = nullptr;
        QByteArray handshake;
        ByteQueue toRemote;
        ByteQueue toClient;
        Socks5Stage socksStage = Socks5Stage::None;
        QByteArray channelHost;
        int channelPort = 0;
        int nextTunnelAddress = 0;
        QElapsedTimer connectTimer;
        QElapsedTimer channelOpenTimer;
        bool channelOpenRequested = false;
        bool channelOpenActive = false;
        bool channelOpenCanceled = false;
        bool channelReplyToSocks = false;
        bool localConnectPending = false;
        bool localReadClosed = false;
        bool remoteReadClosed = false;
        bool remoteWriteClosed = false;
        bool fatal = false;
        bool socksFailed = false;
    };
    enum class TunnelOpenState {
        Pending,
        Opened,
        Failed,
    };

    enum class AuthStatus {
        Ok,
        Failed,
        Unavailable,
        Aborted,
    };
    struct AuthResult {
        AuthStatus status = AuthStatus::Failed;
        QString message;
    };

    int nodeCount() const { return plan_.jumps.size() + 1; }
    const BuiltinSshHop &hopAt(int index) const;
    QString hopTitle(int index) const;
    QString hopVaultKey(int index, CredentialVaultKey::Kind kind) const;
    QString hopFallbackVaultKey(int index, CredentialVaultKey::Kind kind) const;

    bool connectNode(int index, SocketHandle relayFd, QString *error);
    bool connectAll(QString *error);
    bool authenticateNode(int index, LIBSSH2_SESSION *session, QString *error);
    bool verifyHostKey(int index, LIBSSH2_SESSION *session, QString *error);
    void emitConnectionProgress(int index, SshConnectionStage stage,
                                SshConnectionState state,
                                const QString &detail = QString());
    bool appendKnownHost(const BuiltinSshHop &hop, const QString &keyType,
                         const QByteArray &keyBlob, QString *error);
    bool setupShell(int cols, int rows, QString *error);

    AuthResult tryAgent(int index, LIBSSH2_SESSION *session);
    AuthResult tryPublicKey(int index, LIBSSH2_SESSION *session);
    AuthResult tryPassword(int index, LIBSSH2_SESSION *session);
    AuthResult tryKeyboardInteractive(int index, LIBSSH2_SESSION *session);
    void handleKeyboardInteractive(const char *instruction, int instructionLength,
                                   int numPrompts,
                                   const LIBSSH2_USERAUTH_KBDINT_PROMPT *prompts,
                                   LIBSSH2_USERAUTH_KBDINT_RESPONSE *responses);
    static void keyboardInteractiveCallback(
        const char *name, int nameLength, const char *instruction, int instructionLength,
        int numPrompts, const LIBSSH2_USERAUTH_KBDINT_PROMPT *prompts,
        LIBSSH2_USERAUTH_KBDINT_RESPONSE *responses, void **abstract);
    SshPromptResponse ask(const SshPromptRequest &request);

    void finish(int exitCode, bool normalExit, const QString &message);
    void cleanupChain();
    void cleanupTunnel();
    bool setupTunnelForwarding(QString *error);
    bool runTunnelLoop(QString *error);
    void pumpTunnel();
    TunnelOpenState pumpTunnelChannelOpen(TunnelClient &client);
    void dispatchTunnelChannelOpens();
    void beginTunnelChannelOpen(TunnelClient &client, const QByteArray &host, int port,
                                bool replyToSocks);
    void finishTunnelChannelOpen(TunnelClient &client);
    void failTunnelChannelOpen(TunnelClient &client);
    void noteTunnelBlockDirections();
    bool startTunnelLocalConnect(TunnelClient &client);
    void pumpTunnelLocalConnect(TunnelClient &client);
    void processTunnelSocks(TunnelClient &client);
    void releaseTunnelClient(TunnelClient &client);
    void dropFinishedTunnelClients();

    std::shared_ptr<BuiltinSshSession> session_;
    BuiltinSshPlan plan_;
    std::vector<Node> nodes_;
    std::vector<std::unique_ptr<builtin_ssh::Relay>> relays_;
    LIBSSH2_CHANNEL *channel_ = nullptr;
    LIBSSH2_SFTP *sftp_ = nullptr;
    std::vector<builtin_ssh::TunnelAddress> tunnelTargetAddresses_;
    LIBSSH2_SESSION *finalSession_ = nullptr;
    SocketHandle finalFd_ = invalidSocket;
    int cols_ = 80;
    int rows_ = 24;
    int pendingCols_ = 80;
    int pendingRows_ = 24;
    bool resizePending_ = false;
    ByteQueue writeBuffer_;
    QTimer *ioTimer_ = nullptr;
    QSocketNotifier *readNotifier_ = nullptr;
    QSocketNotifier *writeNotifier_ = nullptr;
    QElapsedTimer keepAliveTimer_;
    bool keepAlive_ = true;
    bool finished_ = false;
    int keyboardInteractiveNode_ = -1;
    int keyboardInteractiveRounds_ = 0;
    bool keyboardInteractiveAborted_ = false;
    QString keyboardInteractiveAbortReason_;
    SshTunnel tunnel_;
    QString socksUsername_;
    QString socksPassword_;
    bool socksAuthEnabled_ = false;
    SocketHandle tunnelListenFd_ = invalidSocket;
    LIBSSH2_LISTENER *tunnelForwardListener_ = nullptr;
    std::vector<TunnelClient> tunnelClients_;
    int tunnelBlockDirections_ = 0;
    QString tunnelFatalError_;
};

} // namespace zerminal
