#include "core/BuiltinSshBackend.h"

#include "Version.h"
#include "core/ConfigStore.h"
#include "core/PosixError.h"
#include "core/SecureMemory.h"
#include "core/SftpTransfer.h"
#include "core/SshKeyboardInteractive.h"
#include "core/UnixFd.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
#include <QThread>
#include <QTimer>

#include <libssh2.h>
#include <libssh2_sftp.h>
#include <openssl/evp.h>

#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <memory>
#include <mutex>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <optional>
#include <poll.h>
#include <set>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

#include <atomic>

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
    std::set<int> sockets;

    bool cancel()
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (cancelled.exchange(true))
            return false;
        if (response) {
            cleanseString(&response->secret);
            response.reset();
        }
        // Interrupt blocking libssh2 calls without closing a descriptor still
        // owned by the worker or a relay. Only the worker closes descriptors.
        for (const int fd : sockets)
            ::shutdown(fd, SHUT_RDWR);
        promptReady.notify_one();
        return true;
    }

    bool watchSocket(int fd)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (cancelled.load())
            return false;
        sockets.insert(fd);
        return true;
    }

    void closeSocket(int fd)
    {
        std::lock_guard<std::mutex> lock(mutex);
        sockets.erase(fd);
        ::close(fd);
    }

    void answerPrompt(SshPromptResponse answer)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (cancelled.load()) {
            cleanseString(&answer.secret);
            return;
        }
        if (response)
            cleanseString(&response->secret);
        response = std::move(answer);
        promptReady.notify_one();
    }
};

struct ActiveSshThread {
    QPointer<QThread> thread;
    std::weak_ptr<BuiltinSshSession> session;
};

struct ActiveSshRegistry {
    std::mutex mutex;
    QVector<ActiveSshThread> threads;
    std::mutex installMutex;
    bool quitDrainInstalled = false;
};

ActiveSshRegistry &activeSshRegistry()
{
    static ActiveSshRegistry *registry = new ActiveSshRegistry;
    return *registry;
}

void registerActiveSshThread(QThread *thread, const std::shared_ptr<BuiltinSshSession> &session)
{
    if (!thread)
        return;
    ActiveSshRegistry &registry = activeSshRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    ActiveSshThread entry;
    entry.thread = thread;
    entry.session = session;
    registry.threads.append(entry);
}

void unregisterActiveSshThread(QThread *thread)
{
    ActiveSshRegistry &registry = activeSshRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    for (int i = registry.threads.size() - 1; i >= 0; --i) {
        if (registry.threads.at(i).thread.data() == thread)
            registry.threads.removeAt(i);
    }
}

void installQuitThreadDrain()
{
    ActiveSshRegistry &registry = activeSshRegistry();
    std::lock_guard<std::mutex> lock(registry.installMutex);
    if (registry.quitDrainInstalled)
        return;
    QCoreApplication *app = QCoreApplication::instance();
    if (!app)
        return;
    registry.quitDrainInstalled = true;
    QObject::connect(app, &QCoreApplication::aboutToQuit, app, []() {
        ActiveSshRegistry &registry = activeSshRegistry();
        QVector<ActiveSshThread> active;
        {
            std::lock_guard<std::mutex> lock(registry.mutex);
            active = registry.threads;
        }
        for (const ActiveSshThread &entry : active) {
            if (auto session = entry.session.lock())
                session->cancel();
        }
        QElapsedTimer deadline;
        deadline.start();
        constexpr qint64 kMaxWaitMs = 1500;
        for (const ActiveSshThread &entry : active) {
            QThread *thread = entry.thread.data();
            if (!thread || !thread->isRunning())
                continue;
            const qint64 remaining = kMaxWaitMs - deadline.elapsed();
            if (remaining <= 0)
                break;
            thread->wait(static_cast<unsigned long>(remaining));
        }
    });
}

namespace {

constexpr int kIoIntervalMs = 8;
constexpr size_t kMaxRelayBuffer = 512 * 1024;
constexpr size_t kMaxTunnelBuffer = 256 * 1024;
constexpr int kMaxTunnelClients = 32;
constexpr int kTunnelPollIntervalMs = 250;
constexpr int kMaxSocksHandshake = 1024;
constexpr int kMaxOutputPerPump = 64 * 1024;
constexpr int kMaxQueuedOutput = 256 * 1024;
constexpr qint64 kMaxInputBufferBytes = 16 * 1024 * 1024;
constexpr int kKeepAliveIntervalSeconds = 30;
#ifdef Q_OS_MACOS
constexpr int kSendFlags = 0; // SO_NOSIGPIPE is set on the socket.
#else
constexpr int kSendFlags = MSG_NOSIGNAL;
#endif

void ensureLibssh2()
{
    static std::once_flag once;
    std::call_once(once, []() { libssh2_init(0); });
}

QString joinRemoteChild(const QString &parent, const QString &name)
{
    if (name.startsWith(QLatin1Char('/')))
        return name;
    if (parent.isEmpty() || parent == QLatin1String("/"))
        return QLatin1Char('/') + name;
    if (parent.endsWith(QLatin1Char('/')))
        return parent + name;
    return parent + QLatin1Char('/') + name;
}

QString sessionError(LIBSSH2_SESSION *session, const QString &fallback)
{
    if (!session)
        return fallback;
    char *message = nullptr;
    int length = 0;
    libssh2_session_last_error(session, &message, &length, 0);
    if (message && length > 0)
        return QStringLiteral("%1：%2").arg(fallback, QString::fromUtf8(message, length));
    return fallback;
}

QString sftpError(LIBSSH2_SESSION *session, LIBSSH2_SFTP *sftp, const QString &fallback)
{
    QString message = sessionError(session, fallback);
    const unsigned long code = sftp ? libssh2_sftp_last_error(sftp) : 0;
    if (code != 0)
        message += QStringLiteral("（SFTP %1）").arg(code);
    return message;
}

bool setNonBlocking(int fd, bool enabled)
{
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0)
        return false;
    const int wanted = enabled ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
    return ::fcntl(fd, F_SETFL, wanted) == 0;
}

#ifdef Q_OS_MACOS
int configureSocket(int fd)
{
    if (fd < 0)
        return -1;
    const int flags = ::fcntl(fd, F_GETFD);
    const int one = 1;
    if (flags >= 0 && ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == 0
        && ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)) == 0)
        return fd;
    const int saved = errno;
    ::close(fd);
    errno = saved;
    return -1;
}
#endif

int createSocket(int family, int type, int protocol)
{
#ifdef Q_OS_MACOS
    std::lock_guard<std::mutex> guard(socketForkMutex);
    return configureSocket(::socket(family, type, protocol));
#else
    return ::socket(family, type | SOCK_CLOEXEC, protocol);
#endif
}

int acceptSocket(int listener)
{
#ifdef Q_OS_MACOS
    std::lock_guard<std::mutex> guard(socketForkMutex);
    return configureSocket(::accept(listener, nullptr, nullptr));
#else
    return ::accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
#endif
}

int connectTcp(const QString &host, int port, int timeoutMs,
               const std::atomic<bool> &cancel, QString *error)
{
    if (error)
        error->clear();
    const QByteArray hostBytes = host.toUtf8();
    const QByteArray portBytes = QByteArray::number(port);
    struct addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    struct addrinfo *results = nullptr;
    const int gai = ::getaddrinfo(hostBytes.constData(), portBytes.constData(), &hints, &results);
    if (gai != 0) {
        if (error)
            *error = QStringLiteral("无法解析主机 %1：%2").arg(host, QString::fromLocal8Bit(gai_strerror(gai)));
        return -1;
    }

    const qint64 deadline = timeoutMs > 0 ? timeoutMs : 15000;
    QElapsedTimer elapsed;
    elapsed.start();
    QString lastError;
    int connectedFd = -1;
    for (struct addrinfo *ai = results; ai; ai = ai->ai_next) {
        if (cancel.load())
            break;
        const int remaining = qMax(200, static_cast<int>(deadline - elapsed.elapsed()));
        const int fd = createSocket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            lastError = posixErrorString(errno);
            continue;
        }
        setNonBlocking(fd, true);
        int rc = ::connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc != 0 && errno != EINPROGRESS) {
            lastError = posixErrorString(errno);
            ::close(fd);
            continue;
        }
        if (rc != 0) {
            struct pollfd pfd;
            pfd.fd = fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            bool ready = false;
            QElapsedTimer wait;
            wait.start();
            while (!cancel.load()) {
                const int left = remaining - static_cast<int>(wait.elapsed());
                if (left <= 0)
                    break;
                const int pr = ::poll(&pfd, 1, qMin(left, 100));
                if (pr > 0) {
                    ready = true;
                    break;
                }
                if (pr < 0 && errno != EINTR)
                    break;
            }
            if (!ready) {
                lastError = cancel.load() ? QStringLiteral("连接已取消")
                                          : QStringLiteral("连接超时（%1 秒）").arg(timeoutMs / 1000);
                ::close(fd);
                continue;
            }
            int soError = 0;
            socklen_t soLen = sizeof(soError);
            if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soError, &soLen) != 0 || soError != 0) {
                lastError = posixErrorString(soError != 0 ? soError : errno);
                ::close(fd);
                continue;
            }
        }
        // Back to blocking mode for the libssh2 handshake.
        setNonBlocking(fd, false);
        int one = 1;
        ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        ::setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
        connectedFd = fd;
        break;
    }
    ::freeaddrinfo(results);
    if (connectedFd < 0 && error) {
        *error = lastError.isEmpty()
            ? QStringLiteral("无法连接到 %1:%2").arg(host).arg(port)
            : QStringLiteral("无法连接到 %1:%2：%3").arg(host).arg(port).arg(lastError);
    }
    return connectedFd;
}

int createTunnelListener(const QString &address, int port, int *errorCode, QString *error)
{
    if (errorCode)
        *errorCode = 0;
    if (error)
        error->clear();
    const QString bindHost =
        address.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : address.trimmed();
    const QByteArray hostBytes = bindHost.toUtf8();
    const QByteArray portBytes = QByteArray::number(port);
    struct addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags = AI_PASSIVE;

    struct addrinfo *results = nullptr;
    const int gai =
        ::getaddrinfo(hostBytes.constData(), portBytes.constData(), &hints, &results);
    if (gai != 0) {
        if (error) {
            *error = QStringLiteral("无法解析监听地址 %1：%2")
                         .arg(bindHost, QString::fromLocal8Bit(gai_strerror(gai)));
        }
        return -1;
    }

    int lastError = 0;
    QString lastMessage;
    for (struct addrinfo *ai = results; ai; ai = ai->ai_next) {
        const int fd = createSocket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            lastError = errno;
            lastMessage = posixErrorString(errno);
            continue;
        }
        int one = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        if (::bind(fd, ai->ai_addr, ai->ai_addrlen) != 0 || ::listen(fd, 16) != 0) {
            lastError = errno;
            lastMessage = posixErrorString(errno);
            ::close(fd);
            continue;
        }
        if (!setNonBlocking(fd, true)) {
            lastError = errno;
            lastMessage = posixErrorString(errno);
            ::close(fd);
            continue;
        }
        ::freeaddrinfo(results);
        return fd;
    }
    ::freeaddrinfo(results);
    if (errorCode)
        *errorCode = lastError;
    if (error) {
        if (lastError == EADDRINUSE) {
            *error = QStringLiteral("本地端口 %1 已被占用").arg(port);
        } else if (lastError == EACCES) {
            *error = QStringLiteral("本地端口 %1 无权限监听").arg(port);
        } else {
            *error = QStringLiteral("无法监听 %1:%2：%3")
                         .arg(bindHost)
                         .arg(port)
                         .arg(lastMessage.isEmpty() ? QStringLiteral("未知错误") : lastMessage);
        }
    }
    return -1;
}

QString hostKeyTypeName(const char *key, size_t keyLen)
{
    if (!key || keyLen < 4)
        return QStringLiteral("ssh-unknown");
    const auto *bytes = reinterpret_cast<const unsigned char *>(key);
    const uint32_t nameLen = (static_cast<uint32_t>(bytes[0]) << 24)
        | (static_cast<uint32_t>(bytes[1]) << 16)
        | (static_cast<uint32_t>(bytes[2]) << 8)
        | static_cast<uint32_t>(bytes[3]);
    if (nameLen == 0 || nameLen > 256
        || static_cast<size_t>(nameLen) > keyLen - 4) {
        return QStringLiteral("ssh-unknown");
    }
    for (size_t i = 0; i < nameLen; ++i) {
        const unsigned char ch = static_cast<unsigned char>(key[4 + i]);
        const bool valid = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')
            || (ch >= '0' && ch <= '9') || ch == '@' || ch == '.' || ch == '_'
            || ch == '+' || ch == '-';
        if (!valid)
            return QStringLiteral("ssh-unknown");
    }
    return QString::fromLatin1(key + 4, static_cast<int>(nameLen));
}

QString hostKeyFingerprint(const char *key, size_t keyLen)
{
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int digestLen = 0;
    if (EVP_Digest(key, keyLen, digest, &digestLen, EVP_sha256(), nullptr) != 1)
        return QString();
    QByteArray raw(reinterpret_cast<const char *>(digest), static_cast<int>(digestLen));
    return QStringLiteral("SHA256:") + QString::fromLatin1(raw.toBase64(QByteArray::OmitTrailingEquals));
}

bool keyFileLooksEncrypted(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    QByteArray data = file.read(8 * 1024);
    file.close();
    ByteArrayCleanser dataCleanser(&data);
    if (data.contains("BEGIN ENCRYPTED PRIVATE KEY")
        || data.contains("Proc-Type: 4,ENCRYPTED")) {
        return true;
    }
    const QByteArray header = "-----BEGIN OPENSSH PRIVATE KEY-----";
    const int begin = data.indexOf(header);
    if (begin < 0)
        return false;
    const int bodyStart = begin + header.size();
    const int end = data.indexOf("-----END OPENSSH PRIVATE KEY-----", bodyStart);
    QByteArray body;
    if (end >= bodyStart)
        body = data.mid(bodyStart, end - bodyStart);
    else
        body = data.mid(bodyStart); // Large key: decode the available header prefix.
    ByteArrayCleanser bodyCleanser(&body);
    body.replace('\n', "").replace('\r', "");
    body = body.trimmed();
    if (end < bodyStart) {
        const int usable = body.size() - (body.size() % 4);
        body.truncate(usable);
    }
    QByteArray decoded = QByteArray::fromBase64(body);
    ByteArrayCleanser decodedCleanser(&decoded);
    if (decoded.startsWith(QByteArrayLiteral("openssh-key-v1\0"))) {
        int pos = 15;
        auto readString = [&decoded, &pos](QByteArray *out) -> bool {
            if (!out || pos < 0 || pos + 4 > decoded.size())
                return false;
            const auto *bytes = reinterpret_cast<const unsigned char *>(
                decoded.constData() + pos);
            const quint32 length = (static_cast<quint32>(bytes[0]) << 24)
                | (static_cast<quint32>(bytes[1]) << 16)
                | (static_cast<quint32>(bytes[2]) << 8)
                | static_cast<quint32>(bytes[3]);
            if (length > 1024 * 1024
                || static_cast<qint64>(pos) + 4 + length > decoded.size()) {
                return false;
            }
            *out = decoded.mid(pos + 4, static_cast<int>(length));
            pos += 4 + static_cast<int>(length);
            return true;
        };
        QByteArray cipherName;
        QByteArray kdfName;
        if (readString(&cipherName) && readString(&kdfName)) {
            ByteArrayCleanser cipherCleanser(&cipherName);
            ByteArrayCleanser kdfCleanser(&kdfName);
            return cipherName != "none" || kdfName != "none";
        }
    }
    return decoded.contains("bcrypt");
}

QByteArray socks5Reply(quint8 code)
{
    const char response[10] = {
        5, static_cast<char>(code), 0, 1, 0, 0, 0, 0, 0, 0,
    };
    return QByteArray(response, static_cast<int>(sizeof(response)));
}

bool constantTimeEquals(const QByteArray &left, const QByteArray &right)
{
    if (left.size() != right.size())
        return false;
    unsigned char difference = 0;
    for (int i = 0; i < left.size(); ++i) {
        difference |= static_cast<unsigned char>(left.at(i))
            ^ static_cast<unsigned char>(right.at(i));
    }
    return difference == 0;
}

// ---------------------------------------------------------------------------
// Jump relay: bridges a direct-tcpip channel on one libssh2 session to a local
// loopback listener. The next hop (or final target) connects its own libssh2
// session to that local port. This keeps each libssh2 session single-threaded:
// the relay thread owns the parent session/channel exclusively.
// ---------------------------------------------------------------------------
class Relay {
public:
    Relay(LIBSSH2_SESSION *session, LIBSSH2_CHANNEL *channel, int sessionFd)
        : session_(session)
        , channel_(channel)
        , sessionFd_(sessionFd)
    {
    }

    ~Relay() { stop(); }

    bool start(QString *error)
    {
        listenFd_ = createSocket(AF_INET, SOCK_STREAM, 0);
        if (listenFd_ < 0) {
            if (error)
                *error = QStringLiteral("无法创建本地隧道套接字：%1")
                             .arg(posixErrorString(errno));
            return false;
        }
        int one = 1;
        ::setsockopt(listenFd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        struct sockaddr_in addr;
        std::memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (::bind(listenFd_, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0
            || ::listen(listenFd_, 1) != 0 || !setNonBlocking(listenFd_, true)) {
            if (error)
                *error = QStringLiteral("无法监听本地隧道：%1")
                             .arg(posixErrorString(errno));
            ::close(listenFd_);
            listenFd_ = -1;
            return false;
        }
        socklen_t len = sizeof(addr);
        ::getsockname(listenFd_, reinterpret_cast<struct sockaddr *>(&addr), &len);
        port_ = ntohs(addr.sin_port);
        try {
            thread_ = std::thread([this]() { run(); });
        } catch (const std::exception &) {
            if (error)
                *error = QStringLiteral("无法启动隧道线程");
            ::close(listenFd_);
            listenFd_ = -1;
            return false;
        }
        return true;
    }

    int port() const { return port_; }
    LIBSSH2_CHANNEL *channel() const { return channel_; }
    LIBSSH2_SESSION *session() const { return session_; }

    void stop()
    {
        stop_.store(true);
        if (thread_.joinable())
            thread_.join();
    }

private:
    void run()
    {
        setNonBlocking(sessionFd_, true);
        libssh2_session_set_blocking(session_, 0);

        // Accept exactly one connection: the next hop's libssh2 session.
        while (!stop_.load() && clientFd_ < 0) {
            struct pollfd pfd;
            pfd.fd = listenFd_;
            pfd.events = POLLIN;
            pfd.revents = 0;
            const int pr = ::poll(&pfd, 1, 80);
            if (pr > 0 && (pfd.revents & POLLIN)) {
                clientFd_ = acceptSocket(listenFd_);
                if (clientFd_ >= 0)
                    setNonBlocking(clientFd_, true);
            }
        }
        if (listenFd_ >= 0) {
            ::close(listenFd_);
            listenFd_ = -1;
        }
        if (clientFd_ < 0)
            return;

        QByteArray toClient;
        QByteArray toChannel;
        bool clientReadClosed = false;
        bool remoteReadClosed = false;
        bool remoteWriteClosed = false;
        bool clientWriteClosed = false;
        bool fatal = false;

        while (!stop_.load()) {
            // Remote channel -> local client.
            if (!remoteReadClosed && toClient.size() < static_cast<int>(kMaxRelayBuffer)) {
                char buffer[32768];
                for (;;) {
                    const ssize_t n = libssh2_channel_read(channel_, buffer, sizeof(buffer));
                    if (n > 0) {
                        toClient.append(buffer, static_cast<int>(n));
                        if (toClient.size() >= static_cast<int>(kMaxRelayBuffer))
                            break;
                        continue;
                    }
                    if (n == 0) {
                        if (libssh2_channel_eof(channel_))
                            remoteReadClosed = true;
                        break;
                    }
                    if (n == LIBSSH2_ERROR_EAGAIN)
                        break;
                    if (libssh2_channel_eof(channel_)) {
                        remoteReadClosed = true;
                    } else {
                        fatal = true;
                    }
                    break;
                }
            }

            // Flush buffered bytes toward the local client.
            while (!toClient.isEmpty()) {
                const ssize_t n = ::send(clientFd_, toClient.constData(),
                                         static_cast<size_t>(toClient.size()), kSendFlags);
                if (n > 0) {
                    toClient.remove(0, static_cast<int>(n));
                    continue;
                }
                if (n < 0 && errno == EINTR)
                    continue;
                if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                    break;
                fatal = true;
                break;
            }
            if (remoteReadClosed && toClient.isEmpty() && !clientWriteClosed) {
                ::shutdown(clientFd_, SHUT_WR);
                clientWriteClosed = true;
            }

            // Local client -> buffer.
            if (!clientReadClosed && toChannel.size() < static_cast<int>(kMaxRelayBuffer)) {
                char buffer[32768];
                for (;;) {
                    const ssize_t n = ::recv(clientFd_, buffer, sizeof(buffer), 0);
                    if (n > 0) {
                        toChannel.append(buffer, static_cast<int>(n));
                        if (toChannel.size() >= static_cast<int>(kMaxRelayBuffer))
                            break;
                        continue;
                    }
                    if (n == 0) {
                        clientReadClosed = true;
                        break;
                    }
                    if (errno == EINTR)
                        continue;
                    if (errno == EAGAIN || errno == EWOULDBLOCK)
                        break;
                    clientReadClosed = true;
                    break;
                }
            }

            // Write buffered bytes into the remote channel.
            while (!toChannel.isEmpty()) {
                const ssize_t n = libssh2_channel_write(channel_, toChannel.constData(),
                                                        static_cast<size_t>(toChannel.size()));
                if (n > 0) {
                    toChannel.remove(0, static_cast<int>(n));
                    continue;
                }
                if (n == LIBSSH2_ERROR_EAGAIN)
                    break;
                fatal = true;
                break;
            }

            // Propagate a half close from the client to the remote channel.
            if (clientReadClosed && toChannel.isEmpty() && !remoteWriteClosed) {
                const int rc = libssh2_channel_send_eof(channel_);
                if (rc == 0)
                    remoteWriteClosed = true;
                else if (rc != LIBSSH2_ERROR_EAGAIN)
                    remoteWriteClosed = true;
            }

            if (fatal)
                break;
            // The remote side ended and every byte has been delivered.
            if (remoteReadClosed && toClient.isEmpty())
                break;

            short clientEvents = 0;
            if (!clientReadClosed && toChannel.size() < static_cast<int>(kMaxRelayBuffer))
                clientEvents |= POLLIN;
            if (!toClient.isEmpty())
                clientEvents |= POLLOUT;
            short sessionEvents = 0;
            if (!remoteReadClosed)
                sessionEvents |= POLLIN;
            if (!toChannel.isEmpty()
                || (clientReadClosed && toChannel.isEmpty() && !remoteWriteClosed)) {
                sessionEvents |= POLLOUT;
            }
            const int dirs = libssh2_session_block_directions(session_);
            if (dirs & LIBSSH2_SESSION_BLOCK_INBOUND)
                sessionEvents |= POLLIN;
            if (dirs & LIBSSH2_SESSION_BLOCK_OUTBOUND)
                sessionEvents |= POLLOUT;
            if (fatal)
                break;

            struct pollfd fds[2];
            fds[0].fd = clientFd_;
            fds[0].events = clientEvents;
            fds[0].revents = 0;
            fds[1].fd = sessionFd_;
            fds[1].events = sessionEvents;
            fds[1].revents = 0;
            const int pr = ::poll(fds, 2, 60);
            if (pr < 0 && errno != EINTR)
                break;
        }

        ::close(clientFd_);
        clientFd_ = -1;
    }

    LIBSSH2_SESSION *session_ = nullptr;
    LIBSSH2_CHANNEL *channel_ = nullptr;
    int sessionFd_ = -1;
    int listenFd_ = -1;
    int clientFd_ = -1;
    int port_ = 0;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

} // namespace

// The worker is declared in this translation unit; its moc output is included
// at the bottom of the file.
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
    void listSftpDirectory(const QString &path, bool resolveSymlinks);
    void resolveSftpPath(const QString &path);
    void uploadSftpFile(const QString &localPath, const QString &remotePath,
                        bool allowOverwrite, quint64 transferId,
                        const QString &tempRemotePath, bool resume,
                        bool keepTempOnFailure);
    void downloadSftpFile(const QString &remotePath, const QString &localPath,
                          bool allowOverwrite, quint64 transferId,
                          const QString &tempLocalPath, bool resume,
                          bool keepTempOnFailure);
    void createSftpDirectory(const QString &path);
    void removeSftpFile(const QString &path);
    void removeSftpDirectory(const QString &path);
    void renameSftpPath(const QString &sourcePath, const QString &destinationPath);
    void chmodSftpPath(const QString &path, quint32 mode);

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
                             const QString &error);
    void sftpPathResolved(const QString &path, bool isDirectory, const QString &error);
    void sftpTransferProgress(const QString &localPath, const QString &remotePath,
                              qint64 done, qint64 total);
    void sftpTransferFinished(bool success, const QString &localPath,
                              const QString &remotePath, const QString &error);
    void sftpTransferRetrying(const QString &localPath, const QString &remotePath,
                              int attempt, int maxAttempts, const QString &error);
    void sftpOperationFinished(const QString &action, bool success, const QString &path,
                               const QString &error);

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
        int fd = -1;
        bool authenticated = false;
    };
    struct TunnelClient {
        enum class SocksStage {
            None,
            Greeting,
            Auth,
            Request,
            Connected,
            Failed,
        };

        int fd = -1;
        LIBSSH2_CHANNEL *channel = nullptr;
        QByteArray handshake;
        QByteArray toRemote;
        QByteArray toClient;
        SocksStage socksStage = SocksStage::None;
        bool localReadClosed = false;
        bool remoteReadClosed = false;
        bool remoteWriteClosed = false;
        bool fatal = false;
        bool socksFailed = false;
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
    QString hopVaultPrefix(int index) const;
    QString hopVaultKey(int index, const QString &kind) const;

    bool connectNode(int index, int localPort, QString *error);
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
    bool openTunnelChannel(TunnelClient &client, const QString &host, int port,
                           QString *error);
    void processTunnelSocks(TunnelClient &client);
    void releaseTunnelClient(TunnelClient &client);
    void dropFinishedTunnelClients();

    std::shared_ptr<BuiltinSshSession> session_;
    BuiltinSshPlan plan_;
    std::vector<Node> nodes_;
    std::vector<std::unique_ptr<Relay>> relays_;
    LIBSSH2_CHANNEL *channel_ = nullptr;
    LIBSSH2_SFTP *sftp_ = nullptr;
    LIBSSH2_SESSION *finalSession_ = nullptr;
    int finalFd_ = -1;
    int cols_ = 80;
    int rows_ = 24;
    int pendingCols_ = 80;
    int pendingRows_ = 24;
    bool resizePending_ = false;
    QByteArray writeBuffer_;
    QTimer *ioTimer_ = nullptr;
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
    int tunnelListenFd_ = -1;
    LIBSSH2_LISTENER *tunnelForwardListener_ = nullptr;
    std::vector<TunnelClient> tunnelClients_;
};

BuiltinSshWorker::BuiltinSshWorker(std::shared_ptr<BuiltinSshSession> session)
    : session_(std::move(session))
{
    ensureLibssh2();
}

BuiltinSshWorker::~BuiltinSshWorker()
{
    cleanupChain();
}

const BuiltinSshHop &BuiltinSshWorker::hopAt(int index) const
{
    if (index < plan_.jumps.size())
        return plan_.jumps.at(index);
    return plan_.target;
}

QString BuiltinSshWorker::hopTitle(int index) const
{
    const BuiltinSshHop &hop = hopAt(index);
    const QString name = hop.name.isEmpty() ? hop.host : hop.name;
    if (index < plan_.jumps.size())
        return QStringLiteral("跳板机 %1 · %2").arg(index + 1).arg(name);
    return QStringLiteral("目标主机 · %1").arg(name);
}

QString BuiltinSshWorker::hopVaultPrefix(int index) const
{
    const BuiltinSshHop &hop = hopAt(index);
    return (index < plan_.jumps.size() ? QStringLiteral("jump:") : QStringLiteral("profile:"))
        + hop.id;
}

QString BuiltinSshWorker::hopVaultKey(int index, const QString &kind) const
{
    return hopVaultPrefix(index) + QLatin1Char(':') + kind;
}

void BuiltinSshWorker::emitConnectionProgress(int index, SshConnectionStage stage,
                                              SshConnectionState state,
                                              const QString &detail)
{
    const BuiltinSshHop &hop = hopAt(index);
    SshConnectionDiagnostic progress;
    progress.hopIndex = index;
    progress.isTarget = index >= plan_.jumps.size();
    progress.name = hop.name;
    progress.host = hop.host;
    progress.user = hop.user;
    progress.port = hop.port;
    progress.stage = stage;
    progress.state = state;
    progress.detail = detail;
    emit connectionProgress(progress);
}

SshPromptResponse BuiltinSshWorker::ask(const SshPromptRequest &request)
{
    if (session_->cancelled.load())
        return {};
    emit promptRequested(request);
    std::unique_lock<std::mutex> lock(session_->mutex);
    session_->promptReady.wait(lock, [this]() {
        return session_->cancelled.load() || session_->response.has_value();
    });
    if (session_->cancelled.load())
        return {};
    return std::exchange(session_->response, std::nullopt).value();
}

BuiltinSshBackend::BuiltinSshBackend(QObject *parent)
    : QObject(parent)
{
    qRegisterMetaType<SshPromptRequest>("zerminal::SshPromptRequest");
    qRegisterMetaType<SshPromptResponse>("zerminal::SshPromptResponse");
    qRegisterMetaType<SftpEntryList>("SftpEntryList");
    qRegisterMetaType<SftpEntryList>("zerminal::SftpEntryList");
    qRegisterMetaType<SshConnectionDiagnostic>("zerminal::SshConnectionDiagnostic");
    ensureLibssh2();
}

BuiltinSshBackend::~BuiltinSshBackend()
{
    stop();
}

qint64 BuiltinSshBackend::pendingWriteBytes() const
{
    return session_ ? session_->queuedInputBytes.load() : 0;
}

qint64 BuiltinSshBackend::maxInputBufferBytes()
{
    return kMaxInputBufferBytes;
}

bool BuiltinSshBackend::start(const BuiltinSshPlan &plan, int cols, int rows, QString *error)
{
    return startWorker(plan, cols, rows, WorkerMode::Terminal, SshTunnel(), error);
}

bool BuiltinSshBackend::startSftp(const BuiltinSshPlan &plan, QString *error)
{
    return startWorker(plan, 0, 0, WorkerMode::Sftp, SshTunnel(), error);
}

bool BuiltinSshBackend::startTunnel(const BuiltinSshPlan &plan, const SshTunnel &tunnel,
                                    QString *error)
{
    return startWorker(plan, 0, 0, WorkerMode::Tunnel, tunnel, error);
}

bool BuiltinSshBackend::startWorker(const BuiltinSshPlan &plan, int cols, int rows,
                                    WorkerMode mode, const SshTunnel &tunnel, QString *error)
{
    if (error)
        error->clear();
    if (isRunning()) {
        if (error)
            *error = QStringLiteral("内置 SSH 连接仍在进行中");
        return false;
    }

    installQuitThreadDrain();
    const auto session = std::make_shared<BuiltinSshSession>();
    auto *thread = new QThread;
    auto *worker = new BuiltinSshWorker(session);
    session_ = session;
    registerActiveSshThread(thread, session);
    connect(thread, &QThread::finished, thread,
            [thread]() { unregisterActiveSshThread(thread); }, Qt::DirectConnection);
    worker->moveToThread(thread);
    const char *threadName = mode == WorkerMode::Sftp ? "zerminal-sftp"
        : mode == WorkerMode::Tunnel ? "zerminal-tunnel" : "zerminal-ssh";
    thread->setObjectName(QString::fromLatin1(threadName));
    // These lifetimes are independent of the window/panel. The worker always
    // cleans up libssh2 and its relays in its own thread before quitting.
    connect(thread, &QThread::finished, worker, &QObject::deleteLater);
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    connect(thread, &QThread::started, worker,
            [worker, plan, cols, rows, mode, tunnel]() {
                switch (mode) {
                case WorkerMode::Sftp:
                    worker->startSftp(plan);
                    break;
                case WorkerMode::Tunnel:
                    worker->startTunnel(plan, tunnel);
                    break;
                case WorkerMode::Terminal:
                    worker->startConnection(plan, cols, rows);
                    break;
                }
            });
    connect(this, &BuiltinSshBackend::stopRequested, worker, &BuiltinSshWorker::requestStop,
            Qt::QueuedConnection);
    connect(this, &BuiltinSshBackend::writeRequested, worker, &BuiltinSshWorker::writeData,
            Qt::QueuedConnection);
    connect(this, &BuiltinSshBackend::resizeRequested, worker, &BuiltinSshWorker::resizePty,
            Qt::QueuedConnection);
    connect(this, &BuiltinSshBackend::listRequested, worker, &BuiltinSshWorker::listSftpDirectory,
            Qt::QueuedConnection);
    connect(this, &BuiltinSshBackend::resolveRequested, worker,
            &BuiltinSshWorker::resolveSftpPath, Qt::QueuedConnection);
    connect(this, &BuiltinSshBackend::uploadRequested, worker, &BuiltinSshWorker::uploadSftpFile,
            Qt::QueuedConnection);
    connect(this, &BuiltinSshBackend::downloadRequested, worker, &BuiltinSshWorker::downloadSftpFile,
            Qt::QueuedConnection);
    connect(this, &BuiltinSshBackend::mkdirRequested, worker, &BuiltinSshWorker::createSftpDirectory,
            Qt::QueuedConnection);
    connect(this, &BuiltinSshBackend::unlinkRequested, worker, &BuiltinSshWorker::removeSftpFile,
            Qt::QueuedConnection);
    connect(this, &BuiltinSshBackend::rmdirRequested, worker, &BuiltinSshWorker::removeSftpDirectory,
            Qt::QueuedConnection);
    connect(this, &BuiltinSshBackend::renameRequested, worker,
            &BuiltinSshWorker::renameSftpPath, Qt::QueuedConnection);
    connect(this, &BuiltinSshBackend::chmodRequested, worker,
            &BuiltinSshWorker::chmodSftpPath, Qt::QueuedConnection);
    connect(worker, &BuiltinSshWorker::promptRequested, this,
            [this, session](const SshPromptRequest &request) {
                if (session->cancelled.load())
                    return;
                auto answered = std::make_shared<std::atomic<bool>>(false);
                auto answer = [session, answered](SshPromptResponse response) {
                    if (answered->exchange(true)) {
                        cleanseString(&response.secret);
                        return;
                    }
                    if (session->cancelled.load()) {
                        cleanseString(&response.secret);
                        return;
                    }
                    session->answerPrompt(std::move(response));
                };
                const PromptHandler handler = promptHandler_;
                if (handler) {
                    handler(request, std::move(answer),
                            [session]() { return session->cancelled.load(); });
                } else {
                    answer(SshPromptResponse());
                }
            }, Qt::QueuedConnection);
    connect(worker, &BuiltinSshWorker::dataReceived, this,
            [this, session](const QByteArray &data) {
                if (!session->cancelled.load())
                    emit dataReceived(data);
                session->queuedOutputBytes.fetch_sub(static_cast<int>(data.size()));
            }, Qt::QueuedConnection);
    connect(worker, &BuiltinSshWorker::connected, this, &BuiltinSshBackend::connected);
    connect(worker, &BuiltinSshWorker::writeRejected, this,
            &BuiltinSshBackend::writeRejected);
    connect(worker, &BuiltinSshWorker::inputBufferChanged, this,
            &BuiltinSshBackend::inputBufferChanged);
    connect(worker, &BuiltinSshWorker::connectionProgress, this,
            &BuiltinSshBackend::connectionProgress);
    connect(worker, &BuiltinSshWorker::sftpReady, this, &BuiltinSshBackend::sftpReady);
    connect(worker, &BuiltinSshWorker::sftpDirectoryListed, this,
            &BuiltinSshBackend::sftpDirectoryListed);
    connect(worker, &BuiltinSshWorker::sftpPathResolved, this,
            &BuiltinSshBackend::sftpPathResolved);
    connect(worker, &BuiltinSshWorker::sftpTransferProgress, this,
            &BuiltinSshBackend::sftpTransferProgress);
    connect(worker, &BuiltinSshWorker::sftpTransferFinished, this,
            &BuiltinSshBackend::sftpTransferFinished);
    connect(worker, &BuiltinSshWorker::sftpTransferRetrying, this,
            &BuiltinSshBackend::sftpTransferRetrying);
    connect(worker, &BuiltinSshWorker::sftpOperationFinished, this,
            &BuiltinSshBackend::sftpOperationFinished);
    connect(worker, &BuiltinSshWorker::finished, this,
            [this, session](int exitCode, bool normalExit, const QString &message) {
                if (session_ != session)
                    return;
                session_.reset();
                if (!session->cancelled.load())
                    emit finished(exitCode, normalExit, message);
                emit stopped();
            });
    thread->start();
    return true;
}

bool BuiltinSshBackend::acceptsRequests() const
{
    return session_ && !session_->cancelled.load();
}

void BuiltinSshBackend::listSftpDirectory(const QString &path, bool resolveSymlinks)
{
    if (acceptsRequests())
        emit listRequested(path, resolveSymlinks);
}

void BuiltinSshBackend::resolveSftpPath(const QString &path)
{
    if (acceptsRequests())
        emit resolveRequested(path);
}

void BuiltinSshBackend::uploadSftpFile(const QString &localPath, const QString &remotePath,
                                       bool allowOverwrite,
                                       const QString &tempRemotePath, bool resume,
                                       bool keepTempOnFailure)
{
    if (acceptsRequests()) {
        emit uploadRequested(localPath, remotePath, allowOverwrite,
                             ++nextSftpTransferId_, tempRemotePath, resume,
                             keepTempOnFailure);
    }
}

void BuiltinSshBackend::downloadSftpFile(const QString &remotePath, const QString &localPath,
                                         bool allowOverwrite,
                                         const QString &tempLocalPath, bool resume,
                                         bool keepTempOnFailure)
{
    if (acceptsRequests()) {
        emit downloadRequested(remotePath, localPath, allowOverwrite,
                               ++nextSftpTransferId_, tempLocalPath, resume,
                               keepTempOnFailure);
    }
}

void BuiltinSshBackend::cancelSftpTransfers()
{
    if (session_)
        session_->sftpTransferCancelUpTo.store(nextSftpTransferId_);
}

void BuiltinSshBackend::createSftpDirectory(const QString &path)
{
    if (acceptsRequests())
        emit mkdirRequested(path);
}

void BuiltinSshBackend::removeSftpFile(const QString &path)
{
    if (acceptsRequests())
        emit unlinkRequested(path);
}

void BuiltinSshBackend::removeSftpDirectory(const QString &path)
{
    if (acceptsRequests())
        emit rmdirRequested(path);
}

void BuiltinSshBackend::renameSftpPath(const QString &sourcePath,
                                       const QString &destinationPath)
{
    if (acceptsRequests())
        emit renameRequested(sourcePath, destinationPath);
}

void BuiltinSshBackend::chmodSftpPath(const QString &path, quint32 mode)
{
    if (acceptsRequests())
        emit chmodRequested(path, mode);
}

void BuiltinSshBackend::write(const QByteArray &data)
{
    if (acceptsRequests() && !data.isEmpty())
        emit writeRequested(data);
}

void BuiltinSshBackend::resize(int cols, int rows)
{
    if (acceptsRequests())
        emit resizeRequested(cols, rows);
}

void BuiltinSshBackend::stop()
{
    if (session_ && session_->cancel())
        emit stopRequested();
}

bool BuiltinSshWorker::setupShell(int cols, int rows, QString *error)
{
    if (!finalSession_) {
        if (error)
            *error = QStringLiteral("内部错误：没有可用的 SSH 会话");
        return false;
    }
    cols_ = qMax(1, cols);
    rows_ = qMax(1, rows);
    channel_ = libssh2_channel_open_session(finalSession_);
    if (!channel_) {
        if (error)
            *error = sessionError(finalSession_, QStringLiteral("无法打开 SSH 会话通道"));
        return false;
    }
    if (plan_.requestPty) {
        QByteArray term = QByteArrayLiteral("xterm-256color");
        if (libssh2_channel_request_pty_ex(channel_, term.constData(),
                                           static_cast<unsigned int>(term.size()), nullptr, 0,
                                           cols_, rows_, 0, 0) != 0) {
            if (error)
                *error = sessionError(finalSession_, QStringLiteral("远程主机拒绝分配伪终端"));
            return false;
        }
    }
    // Best effort: tell remote programs that the client supports true color.
    const QByteArray colorTermKey = QByteArrayLiteral("COLORTERM");
    const QByteArray colorTermValue = QByteArrayLiteral("truecolor");
    libssh2_channel_setenv_ex(channel_, colorTermKey.constData(),
                              static_cast<unsigned int>(colorTermKey.size()),
                              colorTermValue.constData(),
                              static_cast<unsigned int>(colorTermValue.size()));
    const int rc = libssh2_channel_shell(channel_);
    if (rc != 0) {
        if (error)
            *error = sessionError(finalSession_, QStringLiteral("无法启动远程 Shell"));
        return false;
    }
    keepAlive_ = plan_.keepAlive;
    setNonBlocking(finalFd_, true);
    libssh2_session_set_blocking(finalSession_, 0);
    if (keepAlive_)
        libssh2_keepalive_config(finalSession_, 1, kKeepAliveIntervalSeconds);
    keepAliveTimer_.start();
    return true;
}

bool BuiltinSshWorker::verifyHostKey(int index, LIBSSH2_SESSION *session, QString *error)
{
    const BuiltinSshHop &hop = hopAt(index);
    size_t keyLen = 0;
    int keyType = 0;
    const char *key = libssh2_session_hostkey(session, &keyLen, &keyType);
    Q_UNUSED(keyType);
    if (!key || keyLen == 0) {
        if (error)
            *error = sessionError(session, QStringLiteral("无法获取远程主机密钥"));
        return false;
    }
    QByteArray keyBlob(key, static_cast<int>(keyLen));
    const QString keyTypeName = hostKeyTypeName(key, keyLen);
    const QString fingerprint = hostKeyFingerprint(key, keyLen);
    const QString hopLabel = hopTitle(index);
    const QString hostLine = hop.port == 22
        ? hop.host
        : QStringLiteral("[%1]:%2").arg(hop.host).arg(hop.port);

    LIBSSH2_KNOWNHOSTS *knownHosts = libssh2_knownhost_init(session);
    if (!knownHosts) {
        if (error)
            *error = QStringLiteral("无法初始化 known_hosts 校验");
        return false;
    }
    int check = LIBSSH2_KNOWNHOST_CHECK_NOTFOUND;
    const QString path = plan_.knownHostsPath;
    if (!path.isEmpty() && QFileInfo::exists(path)) {
        const QByteArray pathBytes = QFile::encodeName(path);
        if (libssh2_knownhost_readfile(knownHosts, pathBytes.constData(),
                                       LIBSSH2_KNOWNHOST_FILE_OPENSSH) < 0) {
            libssh2_knownhost_free(knownHosts);
            if (error) {
                *error = QStringLiteral(
                    "无法读取 known_hosts 文件 %1，已拒绝在未校验主机密钥的情况下连接")
                             .arg(path);
            }
            return false;
        }
    }
    const QByteArray hostBytes = hop.host.toUtf8();
    check = libssh2_knownhost_checkp(
        knownHosts, hostBytes.constData(), hop.port, key, keyLen,
        LIBSSH2_KNOWNHOST_TYPE_PLAIN | LIBSSH2_KNOWNHOST_KEYENC_RAW, nullptr);
    libssh2_knownhost_free(knownHosts);

    if (check == LIBSSH2_KNOWNHOST_CHECK_MATCH)
        return true;
    if (check == LIBSSH2_KNOWNHOST_CHECK_MISMATCH) {
        if (error) {
            *error = QStringLiteral(
                "主机 %1 的密钥与 known_hosts 中的记录不匹配，可能存在中间人攻击。"
                "已拒绝连接；如确认主机密钥确实变更，请手动更新 %2")
                .arg(hostLine, plan_.knownHostsPath);
        }
        return false;
    }
    if (check != LIBSSH2_KNOWNHOST_CHECK_NOTFOUND) {
        if (error)
            *error = QStringLiteral("无法校验 %1 的主机密钥（known_hosts 检查失败）").arg(hostLine);
        return false;
    }

    SshPromptRequest request;
    request.type = SshPromptRequest::HostKeyUnknown;
    request.hopTitle = hopLabel;
    request.host = hop.host;
    request.port = hop.port;
    request.user = hop.user;
    request.keyTypeName = keyTypeName;
    request.fingerprint = fingerprint;
    request.knownHostsPath = plan_.knownHostsPath;
    const SshPromptResponse response = ask(request);
    if (!response.accepted) {
        if (error)
            *error = QStringLiteral("已拒绝 %1 的未知主机密钥，连接已取消").arg(hostLine);
        return false;
    }
    if (response.remember) {
        if (!appendKnownHost(hop, keyTypeName, keyBlob, error))
            return false;
    }
    return true;
}

bool BuiltinSshWorker::appendKnownHost(const BuiltinSshHop &hop, const QString &keyType,
                                       const QByteArray &keyBlob, QString *error)
{
    const QString path = plan_.knownHostsPath;
    if (path.isEmpty()) {
        if (error)
            *error = QStringLiteral("没有配置 known_hosts 路径，无法保存主机密钥");
        return false;
    }
    const QString dir = QFileInfo(path).absolutePath();
    if (!QDir().mkpath(dir)) {
        if (error)
            *error = QStringLiteral("无法创建 known_hosts 目录 %1").arg(dir);
        return false;
    }
    const QString hostField = hop.port == 22
        ? hop.host
        : QStringLiteral("[%1]:%2").arg(hop.host).arg(hop.port);
    QByteArray line;
    line.append(hostField.toUtf8());
    line.append(' ');
    line.append(keyType.toUtf8());
    line.append(' ');
    line.append(keyBlob.toBase64());
    line.append('\n');

    const QByteArray nativePath = QFile::encodeName(path);
    int fd = -1;
    bool created = false;
    for (int attempt = 0; attempt < 2; ++attempt) {
        fd = ::open(nativePath.constData(),
                    O_RDWR | O_CREAT | O_EXCL | O_APPEND | O_CLOEXEC, 0600);
        if (fd >= 0) {
            created = true;
            break;
        }
        if (errno != EEXIST) {
            if (error)
                *error = QStringLiteral("无法写入 known_hosts：%1")
                             .arg(posixErrorString(errno));
            return false;
        }
        fd = ::open(nativePath.constData(),
                    O_RDWR | O_APPEND | O_CLOEXEC | O_NOFOLLOW);
        if (fd >= 0) {
            created = false;
            break;
        }
        if (errno == ENOENT && attempt == 0)
            continue;
        if (error)
            *error = QStringLiteral("无法写入 known_hosts：%1")
                         .arg(posixErrorString(errno));
        return false;
    }
    if (fd < 0) {
        if (error)
            *error = QStringLiteral("无法写入 known_hosts");
        return false;
    }
    int lockResult = 0;
    do {
        lockResult = ::flock(fd, LOCK_EX);
    } while (lockResult != 0 && errno == EINTR);
    if (lockResult != 0) {
        const int saved = errno;
        ::close(fd);
        if (error)
            *error = QStringLiteral("无法锁定 known_hosts：%1").arg(posixErrorString(saved));
        return false;
    }
    struct stat st {};
    if (::fstat(fd, &st) != 0) {
        const int saved = errno;
        ::close(fd);
        if (error)
            *error = QStringLiteral("无法检查 known_hosts：%1").arg(posixErrorString(saved));
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        ::close(fd);
        if (error)
            *error = QStringLiteral("known_hosts 不是普通文件：%1").arg(path);
        return false;
    }
    const off_t originalSize = st.st_size;
    if (created && ::fchmod(fd, S_IRUSR | S_IWUSR) != 0) {
        const int saved = errno;
        ::close(fd);
        if (error)
            *error = QStringLiteral("设置 known_hosts 权限失败：%1")
                         .arg(posixErrorString(saved));
        return false;
    }
    bool needsNewline = false;
    if (st.st_size > 0) {
        char last = 0;
        ssize_t readBytes = 0;
        do {
            errno = 0;
            readBytes = ::pread(fd, &last, 1, st.st_size - 1);
        } while (readBytes < 0 && errno == EINTR);
        if (readBytes != 1) {
            const int saved = readBytes == 0 ? EIO : errno;
            ::close(fd);
            if (error)
                *error = QStringLiteral("读取 known_hosts 失败：%1")
                             .arg(posixErrorString(saved));
            return false;
        }
        needsNewline = last != '\n';
    }
    if (needsNewline)
        line.prepend('\n');
    const auto restoreSize = [fd, originalSize]() {
        int truncateResult = 0;
        do {
            truncateResult = ::ftruncate(fd, originalSize);
        } while (truncateResult != 0 && errno == EINTR);
    };
    int remaining = line.size();
    const char *cursor = line.constData();
    while (remaining > 0) {
        ssize_t written = 0;
        do {
            written = ::write(fd, cursor, static_cast<size_t>(remaining));
        } while (written < 0 && errno == EINTR);
        if (written < 0) {
            const int saved = errno;
            restoreSize();
            ::close(fd);
            if (error)
                *error = QStringLiteral("写入 known_hosts 失败：%1")
                             .arg(posixErrorString(saved));
            return false;
        }
        if (written == 0) {
            restoreSize();
            ::close(fd);
            if (error)
                *error = QStringLiteral("写入 known_hosts 失败：%1")
                             .arg(posixErrorString(EIO));
            return false;
        }
        cursor += written;
        remaining -= written;
    }
    int syncResult = 0;
    do {
        syncResult = ::fsync(fd);
    } while (syncResult != 0 && errno == EINTR);
    if (syncResult != 0) {
        const int saved = errno;
        restoreSize();
        ::close(fd);
        if (error)
            *error = QStringLiteral("同步 known_hosts 失败：%1").arg(posixErrorString(saved));
        return false;
    }
    if (::close(fd) != 0) {
        if (error)
            *error = QStringLiteral("关闭 known_hosts 失败：%1").arg(posixErrorString(errno));
        return false;
    }
    return true;
}

BuiltinSshWorker::AuthResult BuiltinSshWorker::tryAgent(int index, LIBSSH2_SESSION *session)
{
    Q_UNUSED(index);
    if (qgetenv("SSH_AUTH_SOCK").isEmpty())
        return {AuthStatus::Unavailable, QStringLiteral("SSH_AUTH_SOCK 未设置")};
    LIBSSH2_AGENT *agent = libssh2_agent_init(session);
    if (!agent)
        return {AuthStatus::Failed, sessionError(session, QStringLiteral("无法初始化 ssh-agent"))};
    if (libssh2_agent_connect(agent) != 0) {
        libssh2_agent_free(agent);
        return {AuthStatus::Failed, QStringLiteral("无法连接 ssh-agent（请确认 ssh-agent 正在运行）")};
    }
    if (libssh2_agent_list_identities(agent) != 0) {
        libssh2_agent_disconnect(agent);
        libssh2_agent_free(agent);
        return {AuthStatus::Failed, QStringLiteral("无法读取 ssh-agent 中的密钥列表")};
    }
    struct libssh2_agent_publickey *identity = nullptr;
    struct libssh2_agent_publickey *previous = nullptr;
    bool anyIdentity = false;
    bool success = false;
    for (;;) {
        const int rc = libssh2_agent_get_identity(agent, &identity, previous);
        if (rc == 1)
            break;
        if (rc < 0)
            break;
        anyIdentity = true;
        if (libssh2_agent_userauth(agent, hopAt(index).user.toUtf8().constData(), identity) == 0) {
            success = true;
            break;
        }
        previous = identity;
    }
    libssh2_agent_disconnect(agent);
    libssh2_agent_free(agent);
    if (success)
        return {AuthStatus::Ok, QString()};
    if (!anyIdentity)
        return {AuthStatus::Failed, QStringLiteral("ssh-agent 中没有可用密钥")};
    return {AuthStatus::Failed, QStringLiteral("ssh-agent 中的密钥均未通过认证")};
}

BuiltinSshWorker::AuthResult BuiltinSshWorker::tryPublicKey(int index, LIBSSH2_SESSION *session)
{
    const BuiltinSshHop &hop = hopAt(index);
    if (hop.identityFile.trimmed().isEmpty())
        return {AuthStatus::Unavailable, QStringLiteral("未配置私钥文件")};
    const QString privatePath = ConfigStore::expandHome(hop.identityFile.trimmed());
    const QString publicPath = privatePath + QStringLiteral(".pub");
    if (!QFileInfo::exists(privatePath))
        return {AuthStatus::Failed, QStringLiteral("私钥文件不存在：%1").arg(privatePath)};
    if (!QFileInfo::exists(publicPath))
        return {AuthStatus::Failed, QStringLiteral("找不到公钥文件 %1（内置 SSH 需要同名的 .pub 文件）").arg(publicPath)};

    QString passphrase;
    StringCleanser passphraseCleanser(&passphrase);
    if (keyFileLooksEncrypted(privatePath)) {
        SshPromptRequest request;
        request.type = SshPromptRequest::Passphrase;
        request.vaultKey = hopVaultKey(index, QStringLiteral("passphrase"));
        request.hopTitle = hopTitle(index);
        request.host = hop.host;
        request.port = hop.port;
        request.user = hop.user;
        request.identityFile = privatePath;
        SshPromptResponse response = ask(request);
        if (!response.accepted) {
            cleanseString(&response.secret);
            return {AuthStatus::Aborted, QStringLiteral("用户取消输入密钥口令")};
        }
        passphrase = response.secret;
        cleanseString(&response.secret);
    }

    const QByteArray user = hop.user.toUtf8();
    const QByteArray pub = QFile::encodeName(publicPath);
    const QByteArray priv = QFile::encodeName(privatePath);
    QByteArray pass = passphrase.toUtf8();
    ByteArrayCleanser passCleanser(&pass);
    const int rc = libssh2_userauth_publickey_fromfile_ex(
        session, user.constData(), static_cast<unsigned int>(user.size()),
        pub.constData(), priv.constData(), pass.isEmpty() ? nullptr : pass.constData());
    if (rc == 0)
        return {AuthStatus::Ok, QString()};
    return {AuthStatus::Failed,
            sessionError(session, QStringLiteral("公钥认证失败（%1）").arg(privatePath))};
}

BuiltinSshWorker::AuthResult BuiltinSshWorker::tryPassword(int index, LIBSSH2_SESSION *session)
{
    const BuiltinSshHop &hop = hopAt(index);
    SshPromptRequest request;
    request.type = SshPromptRequest::Password;
    request.vaultKey = hopVaultKey(index, QStringLiteral("password"));
    request.hopTitle = hopTitle(index);
    request.host = hop.host;
    request.port = hop.port;
    request.user = hop.user;
    SshPromptResponse response = ask(request);
    if (!response.accepted) {
        cleanseString(&response.secret);
        return {AuthStatus::Aborted, QStringLiteral("用户取消输入密码")};
    }
    const QByteArray user = hop.user.toUtf8();
    QByteArray password = response.secret.toUtf8();
    ByteArrayCleanser passwordCleanser(&password);
    cleanseString(&response.secret);
    const int rc = libssh2_userauth_password_ex(
        session, user.constData(), static_cast<unsigned int>(user.size()),
        password.constData(), static_cast<unsigned int>(password.size()), nullptr);
    if (rc == 0)
        return {AuthStatus::Ok, QString()};
    return {AuthStatus::Failed, sessionError(session, QStringLiteral("密码认证失败"))};
}

BuiltinSshWorker::AuthResult BuiltinSshWorker::tryKeyboardInteractive(
    int index, LIBSSH2_SESSION *session)
{
    const BuiltinSshHop &hop = hopAt(index);
    if (session_->cancelled.load())
        return {AuthStatus::Aborted, QStringLiteral("连接已取消")};

    keyboardInteractiveAborted_ = false;
    keyboardInteractiveAbortReason_.clear();
    keyboardInteractiveRounds_ = 0;
    keyboardInteractiveNode_ = index;
    *libssh2_session_abstract(session) = this;

    const QByteArray user = hop.user.toUtf8();
    const int rc = libssh2_userauth_keyboard_interactive_ex(
        session, user.constData(), static_cast<unsigned int>(user.size()),
        &BuiltinSshWorker::keyboardInteractiveCallback);
    keyboardInteractiveNode_ = -1;
    if (keyboardInteractiveAborted_) {
        return {AuthStatus::Aborted,
                keyboardInteractiveAbortReason_.isEmpty()
                    ? QStringLiteral("用户取消键盘交互验证")
                    : keyboardInteractiveAbortReason_};
    }
    if (rc == 0)
        return {AuthStatus::Ok, QString()};
    return {AuthStatus::Failed,
            sessionError(session, QStringLiteral("键盘交互认证失败"))};
}

void BuiltinSshWorker::keyboardInteractiveCallback(
    const char *name, int nameLength, const char *instruction, int instructionLength,
    int numPrompts, const LIBSSH2_USERAUTH_KBDINT_PROMPT *prompts,
    LIBSSH2_USERAUTH_KBDINT_RESPONSE *responses, void **abstract)
{
    Q_UNUSED(name);
    Q_UNUSED(nameLength);
    BuiltinSshWorker *self =
        abstract ? static_cast<BuiltinSshWorker *>(*abstract) : nullptr;
    if (!self || !responses || numPrompts < 0)
        return;
    self->handleKeyboardInteractive(instruction, instructionLength, numPrompts,
                                    prompts, responses);
}

void BuiltinSshWorker::handleKeyboardInteractive(
    const char *instruction, int instructionLength, int numPrompts,
    const LIBSSH2_USERAUTH_KBDINT_PROMPT *prompts,
    LIBSSH2_USERAUTH_KBDINT_RESPONSE *responses)
{
    auto setResponse = [&](int index, const QByteArray &bytes) -> bool {
        if (index < 0 || index >= numPrompts)
            return false;
        const size_t size = static_cast<size_t>(bytes.size());
        char *text = static_cast<char *>(std::malloc(size + 1));
        if (!text)
            return false;
        if (size > 0)
            std::memcpy(text, bytes.constData(), size);
        text[size] = '\0';
        responses[index].text = text;
        responses[index].length = static_cast<unsigned int>(size);
        return true;
    };
    auto fillEmpty = [&](int from) {
        for (int i = from; i < numPrompts; ++i) {
            if (!responses[i].text)
                setResponse(i, QByteArray());
        }
    };
    for (int i = 0; i < numPrompts; ++i) {
        responses[i].text = nullptr;
        responses[i].length = 0;
    }

    if (keyboardInteractiveAborted_ || session_->cancelled.load()
        || keyboardInteractiveNode_ < 0) {
        if (!keyboardInteractiveAborted_ && session_->cancelled.load())
            keyboardInteractiveAbortReason_ = QStringLiteral("连接已取消");
        keyboardInteractiveAborted_ = true;
        fillEmpty(0);
        return;
    }
    if (numPrompts > 8) {
        keyboardInteractiveAborted_ = true;
        keyboardInteractiveAbortReason_ =
            QStringLiteral("服务器请求的键盘交互验证项目数量无效（%1 项）").arg(numPrompts);
        fillEmpty(0);
        return;
    }
    if (++keyboardInteractiveRounds_ > 16) {
        keyboardInteractiveAborted_ = true;
        keyboardInteractiveAbortReason_ =
            QStringLiteral("服务器要求过多轮键盘交互验证");
        fillEmpty(0);
        return;
    }
    if (numPrompts == 0)
        return;

    const int nodeIndex = keyboardInteractiveNode_;
    const BuiltinSshHop &hop = hopAt(nodeIndex);
    auto limitedText = [](const char *text, int length) {
        if (!text || length <= 0)
            return QString();
        return QString::fromUtf8(text, qMin(length, 4096));
    };

    SshKeyboardInteractiveRound round;
    round.instruction = limitedText(instruction, instructionLength);
    round.prompts.reserve(numPrompts);
    for (int i = 0; i < numPrompts; ++i) {
        SshKeyboardInteractivePrompt prompt;
        if (prompts) {
            if (prompts[i].text) {
                const unsigned int length = qMin<unsigned int>(prompts[i].length, 4096);
                prompt.text = QString::fromUtf8(
                    reinterpret_cast<const char *>(prompts[i].text), static_cast<int>(length));
            }
            prompt.echo = prompts[i].echo != 0;
        }
        round.prompts.append(prompt);
    }

    SshPromptRequest base;
    base.type = SshPromptRequest::KeyboardInteractive;
    base.hopTitle = hopTitle(nodeIndex);
    base.host = hop.host;
    base.port = hop.port;
    base.user = hop.user;
    SshKeyboardInteractiveResult result =
        collectKeyboardInteractiveResponses(
            round, base,
            [this](const SshPromptRequest &request) { return ask(request); });
    if (!result.accepted || result.responses.size() != numPrompts) {
        keyboardInteractiveAborted_ = true;
        keyboardInteractiveAbortReason_ = result.error.isEmpty()
            ? QStringLiteral("用户取消键盘交互验证")
            : result.error;
        for (QString &secret : result.responses)
            cleanseString(&secret);
        result.responses.clear();
        fillEmpty(0);
        return;
    }
    for (int i = 0; i < numPrompts; ++i) {
        QByteArray bytes = result.responses.at(i).toUtf8();
        ByteArrayCleanser bytesCleanser(&bytes);
        if (!setResponse(i, bytes)) {
            keyboardInteractiveAborted_ = true;
            keyboardInteractiveAbortReason_ =
                QStringLiteral("无法分配键盘交互验证响应");
            for (QString &secret : result.responses)
                cleanseString(&secret);
            result.responses.clear();
            fillEmpty(i + 1);
            return;
        }
    }
    for (QString &secret : result.responses)
        cleanseString(&secret);
    result.responses.clear();
}

bool BuiltinSshWorker::authenticateNode(int index, LIBSSH2_SESSION *session, QString *error)
{
    const BuiltinSshHop &hop = hopAt(index);
    if (hop.user.trimmed().isEmpty()) {
        if (error)
            *error = QStringLiteral("%1 未填写用户名").arg(hopTitle(index));
        return false;
    }
    const QString method = ConfigStore::normalizedAuthMethod(hop.authMethod);
    const QString title = hopTitle(index);
    QStringList attempts;

    auto abortWith = [&](const QString &message) {
        if (error)
            *error = message;
        return false;
    };

    if (method == QLatin1String("agent")) {
        const AuthResult r = tryAgent(index, session);
        if (r.status == AuthStatus::Ok)
            return true;
        return abortWith(QStringLiteral("%1 认证失败：%2").arg(title, r.message));
    }
    if (method == QLatin1String("publickey")) {
        const AuthResult r = tryPublicKey(index, session);
        if (r.status == AuthStatus::Ok)
            return true;
        return abortWith(QStringLiteral("%1 认证失败：%2").arg(title, r.message));
    }
    if (method == QLatin1String("password")) {
        const AuthResult r = tryPassword(index, session);
        if (r.status == AuthStatus::Ok)
            return true;
        return abortWith(QStringLiteral("%1 认证失败：%2").arg(title, r.message));
    }
    if (method == QLatin1String("keyboard-interactive")) {
        const AuthResult r = tryKeyboardInteractive(index, session);
        if (r.status == AuthStatus::Ok)
            return true;
        return abortWith(QStringLiteral("%1 认证失败：%2").arg(title, r.message));
    }

    // auto: agent, key file, then password and/or keyboard-interactive.
    QStringList attemptedMethods;
    if (!qgetenv("SSH_AUTH_SOCK").isEmpty()) {
        const AuthResult r = tryAgent(index, session);
        if (r.status == AuthStatus::Ok)
            return true;
        if (r.status == AuthStatus::Aborted)
            return abortWith(QStringLiteral("%1 认证已取消：%2").arg(title, r.message));
        attempts.append(r.message);
        attemptedMethods.append(QStringLiteral("ssh-agent"));
    }
    if (!hop.identityFile.trimmed().isEmpty()) {
        const AuthResult r = tryPublicKey(index, session);
        if (r.status == AuthStatus::Ok)
            return true;
        if (r.status == AuthStatus::Aborted)
            return abortWith(QStringLiteral("%1 认证已取消：%2").arg(title, r.message));
        attempts.append(r.message);
        attemptedMethods.append(QStringLiteral("公钥"));
    }

    const QByteArray user = hop.user.toUtf8();
    const char *methodList =
        libssh2_userauth_list(session, user.constData(),
                              static_cast<unsigned int>(user.size()));
    if (!methodList && libssh2_userauth_authenticated(session))
        return true;
    QStringList advertised;
    if (methodList) {
        for (const QString &raw :
             QString::fromLatin1(methodList).split(QLatin1Char(','))) {
            const QString value = raw.trimmed().toLower();
            if (!value.isEmpty())
                advertised.append(value);
        }
    }
    const bool haveMethodList = methodList != nullptr;
    const bool tryPasswordMethod =
        !haveMethodList || advertised.contains(QStringLiteral("password"));
    const bool tryKeyboardMethod =
        !haveMethodList || advertised.contains(QStringLiteral("keyboard-interactive"));

    if (tryPasswordMethod) {
        const AuthResult r = tryPassword(index, session);
        if (r.status == AuthStatus::Ok)
            return true;
        if (r.status == AuthStatus::Aborted)
            return abortWith(QStringLiteral("%1 认证已取消：%2").arg(title, r.message));
        attempts.append(r.message);
        attemptedMethods.append(QStringLiteral("密码"));
    }
    if (tryKeyboardMethod) {
        const AuthResult r = tryKeyboardInteractive(index, session);
        if (r.status == AuthStatus::Ok)
            return true;
        if (r.status == AuthStatus::Aborted)
            return abortWith(QStringLiteral("%1 认证已取消：%2").arg(title, r.message));
        attempts.append(r.message);
        attemptedMethods.append(QStringLiteral("键盘交互"));
    }
    if (error) {
        if (attemptedMethods.isEmpty()) {
            *error = QStringLiteral(
                         "%1 认证失败：服务器提供的认证方式（%2）中没有可用的自动认证选项")
                         .arg(title,
                              advertised.isEmpty() ? QStringLiteral("未知")
                                                   : advertised.join(QStringLiteral("、")));
        } else {
            *error = QStringLiteral("%1 认证失败（自动认证已尝试 %2）：%3")
                         .arg(title, attemptedMethods.join(QStringLiteral("、")),
                              attempts.isEmpty() ? QStringLiteral("无详细信息")
                                                 : attempts.join(QStringLiteral("；")));
        }
    }
    return false;
}

bool BuiltinSshWorker::connectNode(int index, int localPort, QString *error)
{
    const BuiltinSshHop &hop = hopAt(index);
    emitConnectionProgress(index, SshConnectionStage::Tcp, SshConnectionState::Running);
    QString connectError;
    const bool useRelay = index > 0;
    const QString connectHost = useRelay ? QStringLiteral("127.0.0.1") : hop.host;
    const int connectPort = useRelay ? localPort : hop.port;
    const int fd = connectTcp(connectHost, connectPort, plan_.connectTimeout * 1000,
                              session_->cancelled, &connectError);
    if (fd < 0) {
        const SshConnectionStage stage = connectError.contains(QStringLiteral("无法解析"))
            ? SshConnectionStage::Resolve : SshConnectionStage::Tcp;
        emitConnectionProgress(index, stage, SshConnectionState::Failed, connectError);
        if (error)
            *error = QStringLiteral("%1：%2").arg(hopTitle(index), connectError);
        return false;
    }
    emitConnectionProgress(index, SshConnectionStage::Tcp, SshConnectionState::Succeeded);

    if (!session_->watchSocket(fd)) {
        emitConnectionProgress(index, SshConnectionStage::Tcp, SshConnectionState::Failed,
                               QStringLiteral("连接已取消"));
        ::close(fd);
        if (error)
            *error = QStringLiteral("连接已取消");
        return false;
    }

    LIBSSH2_SESSION *session = libssh2_session_init();
    nodes_.push_back(Node{session, fd});
    if (!session) {
        emitConnectionProgress(index, SshConnectionStage::Handshake, SshConnectionState::Failed,
                               QStringLiteral("无法初始化 SSH 会话"));
        if (error)
            *error = QStringLiteral("%1：无法初始化 SSH 会话").arg(hopTitle(index));
        return false;
    }
    libssh2_session_set_blocking(session, 1);
    libssh2_session_set_timeout(session, plan_.connectTimeout * 1000);
    libssh2_session_banner_set(session, "SSH-2.0-zerminal_" ZERMINAL_VERSION_STRING);
    emitConnectionProgress(index, SshConnectionStage::Handshake, SshConnectionState::Running);
    if (libssh2_session_handshake(session, fd) != 0) {
        const QString message = sessionError(session, QStringLiteral("SSH 握手失败"));
        emitConnectionProgress(index, SshConnectionStage::Handshake,
                               SshConnectionState::Failed, message);
        if (error)
            *error = QStringLiteral("%1：%2").arg(hopTitle(index), message);
        return false;
    }
    emitConnectionProgress(index, SshConnectionStage::Handshake, SshConnectionState::Succeeded);
    emitConnectionProgress(index, SshConnectionStage::HostKey, SshConnectionState::Running);
    if (!verifyHostKey(index, session, error)) {
        emitConnectionProgress(index, SshConnectionStage::HostKey, SshConnectionState::Failed,
                               error ? *error : QString());
        return false;
    }
    emitConnectionProgress(index, SshConnectionStage::HostKey, SshConnectionState::Succeeded);
    emitConnectionProgress(index, SshConnectionStage::Authentication, SshConnectionState::Running);
    if (!authenticateNode(index, session, error)) {
        const QString authError = error ? *error : QString();
        const SshConnectionStage stage =
            (authError.contains(QStringLiteral("私钥文件"))
             || authError.contains(QStringLiteral("公钥文件"))
             || authError.contains(QStringLiteral("未配置私钥")))
            ? SshConnectionStage::LocalConfig : SshConnectionStage::Authentication;
        emitConnectionProgress(index, stage, SshConnectionState::Failed, authError);
        return false;
    }
    emitConnectionProgress(index, SshConnectionStage::Authentication,
                           SshConnectionState::Succeeded);
    if (session_->cancelled.load()) {
        emitConnectionProgress(index, SshConnectionStage::Authentication,
                               SshConnectionState::Failed, QStringLiteral("连接已取消"));
        if (error)
            *error = QStringLiteral("连接已取消");
        return false;
    }
    nodes_.back().authenticated = true;
    return true;
}

bool BuiltinSshWorker::connectAll(QString *error)
{
    int localPort = 0;
    for (int index = 0; index < nodeCount(); ++index) {
        if (session_->cancelled.load()) {
            if (error)
                *error = QStringLiteral("连接已取消");
            return false;
        }
        if (!connectNode(index, localPort, error))
            return false;

        if (index < nodeCount() - 1) {
            const BuiltinSshHop &nextHop = hopAt(index + 1);
            LIBSSH2_SESSION *session = nodes_.back().session;
            const QByteArray nextHost = nextHop.host.toUtf8();
            emitConnectionProgress(index, SshConnectionStage::Tunnel,
                                   SshConnectionState::Running);
            LIBSSH2_CHANNEL *channel = libssh2_channel_direct_tcpip_ex(
                session, nextHost.constData(), nextHop.port, "127.0.0.1", 0);
            if (!channel) {
                const QString message = sessionError(
                    session, QStringLiteral("%1：无法为 %2 建立跳板转发通道")
                                 .arg(hopTitle(index), hopTitle(index + 1)));
                emitConnectionProgress(index, SshConnectionStage::Tunnel,
                                       SshConnectionState::Failed, message);
                if (error) {
                    *error = message;
                }
                return false;
            }
            auto relay = std::make_unique<Relay>(session, channel, nodes_.back().fd);
            if (!relay->start(error)) {
                const QString message = error ? *error : QStringLiteral("无法启动跳板转发");
                emitConnectionProgress(index, SshConnectionStage::Tunnel,
                                       SshConnectionState::Failed, message);
                libssh2_channel_free(channel);
                return false;
            }
            emitConnectionProgress(index, SshConnectionStage::Tunnel,
                                   SshConnectionState::Succeeded);
            localPort = relay->port();
            relays_.push_back(std::move(relay));
        } else {
            finalSession_ = nodes_.back().session;
            finalFd_ = nodes_.back().fd;
        }
    }
    return true;
}

void BuiltinSshWorker::startConnection(BuiltinSshPlan plan, int cols, int rows)
{
    plan_ = plan;
    cols_ = qMax(1, cols);
    rows_ = qMax(1, rows);
    pendingCols_ = cols_;
    pendingRows_ = rows_;
    keepAlive_ = plan.keepAlive;

    if (session_->cancelled.load()) {
        finish(255, false, QStringLiteral("连接已取消"));
        return;
    }
    QString error;
    if (!connectAll(&error)) {
        finish(255, false, error);
        return;
    }
    if (session_->cancelled.load()) {
        finish(255, false, QStringLiteral("连接已取消"));
        return;
    }
    emitConnectionProgress(nodeCount() - 1, SshConnectionStage::Shell,
                           SshConnectionState::Running);
    if (!setupShell(cols_, rows_, &error)) {
        emitConnectionProgress(nodeCount() - 1, SshConnectionStage::Shell,
                               SshConnectionState::Failed, error);
        finish(255, false, error);
        return;
    }
    emitConnectionProgress(nodeCount() - 1, SshConnectionStage::Shell,
                           SshConnectionState::Succeeded);
    emitConnectionProgress(nodeCount() - 1, SshConnectionStage::Ready,
                           SshConnectionState::Succeeded);
    ioTimer_ = new QTimer(this);
    ioTimer_->setInterval(kIoIntervalMs);
    connect(ioTimer_, &QTimer::timeout, this, &BuiltinSshWorker::pump);
    ioTimer_->start();
    keepAliveTimer_.start();
    emit connected();
}

void BuiltinSshWorker::startSftp(BuiltinSshPlan plan)
{
    plan_ = plan;
    if (session_->cancelled.load()) {
        finish(255, false, QStringLiteral("连接已取消"));
        return;
    }
    QString error;
    if (!connectAll(&error)) {
        finish(255, false, error);
        return;
    }
    if (session_->cancelled.load()) {
        finish(255, false, QStringLiteral("连接已取消"));
        return;
    }
    emitConnectionProgress(nodeCount() - 1, SshConnectionStage::Shell,
                           SshConnectionState::Running, QStringLiteral("启动 SFTP"));
    libssh2_session_set_blocking(finalSession_, 1);
    sftp_ = libssh2_sftp_init(finalSession_);
    if (!sftp_) {
        const QString message = sftpError(finalSession_, sftp_,
                                          QStringLiteral("无法启动 SFTP 子系统"));
        emitConnectionProgress(nodeCount() - 1, SshConnectionStage::Shell,
                               SshConnectionState::Failed, message);
        finish(255, false, message);
        return;
    }
    emitConnectionProgress(nodeCount() - 1, SshConnectionStage::Shell,
                           SshConnectionState::Succeeded);
    QByteArray home;
    char buffer[4096];
    const int length = libssh2_sftp_realpath(sftp_, ".", buffer, sizeof(buffer) - 1);
    if (length > 0)
        home = QByteArray(buffer, length);
    const QString homePath = home.isEmpty() ? QStringLiteral("/") : QString::fromUtf8(home);
    emitConnectionProgress(nodeCount() - 1, SshConnectionStage::Ready,
                           SshConnectionState::Succeeded);
    emit sftpReady(homePath);
}

void BuiltinSshWorker::startTunnel(BuiltinSshPlan plan, SshTunnel tunnel)
{
    plan_ = plan;
    tunnel_ = tunnel;
    tunnel_.type = tunnel_.type.trimmed().toLower();
    socksAuthEnabled_ = tunnel_.type == QLatin1String("dynamic")
        && !tunnel_.socksUsername.trimmed().isEmpty();
    socksUsername_ = socksAuthEnabled_ ? tunnel_.socksUsername.trimmed() : QString();
    socksPassword_.clear();
    if (socksAuthEnabled_ && socksUsername_.toUtf8().size() > 255) {
        finish(255, false, QStringLiteral("SOCKS5 用户名不能超过 255 字节"));
        return;
    }
    keepAlive_ = plan.keepAlive;

    if (session_->cancelled.load()) {
        finish(255, false, QStringLiteral("连接已取消"));
        return;
    }
    QString error;
    if (!connectAll(&error)) {
        finish(255, false, error);
        return;
    }
    if (session_->cancelled.load()) {
        finish(255, false, QStringLiteral("连接已取消"));
        return;
    }
    if (socksAuthEnabled_) {
        SshPromptRequest request;
        request.type = SshPromptRequest::SocksPassword;
        request.vaultKey =
            QStringLiteral("tunnel:%1:socks-password").arg(tunnel_.id);
        request.hopTitle = tunnel_.name.trimmed().isEmpty()
            ? QStringLiteral("SOCKS5 动态隧道")
            : QStringLiteral("SOCKS5 动态隧道 · %1").arg(tunnel_.name.trimmed());
        request.host = tunnel_.listenAddress.trimmed().isEmpty()
            ? QStringLiteral("127.0.0.1") : tunnel_.listenAddress.trimmed();
        request.port = tunnel_.listenPort;
        request.user = socksUsername_;
        SshPromptResponse response = ask(request);
        StringCleanser responseCleanser(&response.secret);
        if (!response.accepted) {
            finish(255, false, QStringLiteral("用户取消输入 SOCKS5 密码"));
            return;
        }
        if (response.secret.isEmpty()) {
            finish(255, false, QStringLiteral("SOCKS5 密码不能为空"));
            return;
        }
        if (response.secret.toUtf8().size() > 255) {
            finish(255, false, QStringLiteral("SOCKS5 密码不能超过 255 字节"));
            return;
        }
        socksPassword_ = response.secret;
    }
    emitConnectionProgress(nodeCount() - 1, SshConnectionStage::Tunnel,
                           SshConnectionState::Running, QStringLiteral("启动隧道"));
    if (!setupTunnelForwarding(&error)) {
        emitConnectionProgress(nodeCount() - 1, SshConnectionStage::Tunnel,
                               SshConnectionState::Failed, error);
        finish(255, false, error);
        return;
    }
    emitConnectionProgress(nodeCount() - 1, SshConnectionStage::Tunnel,
                           SshConnectionState::Succeeded);
    emitConnectionProgress(nodeCount() - 1, SshConnectionStage::Ready,
                           SshConnectionState::Succeeded);
    emit connected();

    QString loopError;
    if (!runTunnelLoop(&loopError)) {
        if (session_->cancelled.load())
            finish(0, false, QStringLiteral("隧道已关闭"));
        else
            finish(255, false, loopError.isEmpty() ? QStringLiteral("隧道连接已断开")
                                                   : loopError);
        return;
    }
    finish(0, false, QStringLiteral("隧道已关闭"));
}

bool BuiltinSshWorker::setupTunnelForwarding(QString *error)
{
    if (!finalSession_ || finalFd_ < 0) {
        if (error)
            *error = QStringLiteral("内部错误：没有可用的 SSH 会话");
        return false;
    }
    if (tunnel_.type == QLatin1String("remote")) {
        const QString bindAddress = tunnel_.listenAddress.trimmed();
        const QByteArray bindHost = bindAddress.isEmpty()
            ? QByteArrayLiteral("localhost")
            : bindAddress.toUtf8();
        libssh2_session_set_blocking(finalSession_, 1);
        tunnelForwardListener_ = libssh2_channel_forward_listen_ex(
            finalSession_, bindHost.constData(), tunnel_.listenPort, nullptr, 16);
        const int lastError =
            tunnelForwardListener_ ? 0 : libssh2_session_last_errno(finalSession_);
        libssh2_session_set_blocking(finalSession_, 0);
        if (!tunnelForwardListener_) {
            if (error) {
                if (lastError == LIBSSH2_ERROR_REQUEST_DENIED) {
                    *error = QStringLiteral("远端端口 %1 可能已被占用或不被允许转发")
                                 .arg(tunnel_.listenPort);
                } else {
                    *error = sessionError(
                        finalSession_,
                        QStringLiteral("无法在远端监听端口 %1").arg(tunnel_.listenPort));
                }
            }
            return false;
        }
        return true;
    }
    if (tunnel_.type != QLatin1String("local") && tunnel_.type != QLatin1String("dynamic")) {
        if (error)
            *error = QStringLiteral("未知的隧道类型：%1").arg(tunnel_.type);
        return false;
    }

    int errorCode = 0;
    const int fd = createTunnelListener(tunnel_.listenAddress, tunnel_.listenPort,
                                        &errorCode, error);
    if (fd < 0)
        return false;
    if (!session_->watchSocket(fd)) {
        ::close(fd);
        if (error)
            *error = QStringLiteral("连接已取消");
        return false;
    }
    tunnelListenFd_ = fd;
    return true;
}

bool BuiltinSshWorker::runTunnelLoop(QString *error)
{
    if (!finalSession_ || finalFd_ < 0) {
        if (error)
            *error = QStringLiteral("内部错误：没有可用的 SSH 会话");
        return false;
    }
    setNonBlocking(finalFd_, true);
    libssh2_session_set_blocking(finalSession_, 0);
    if (keepAlive_) {
        libssh2_keepalive_config(finalSession_, 1, kKeepAliveIntervalSeconds);
        keepAliveTimer_.start();
    }

    while (!session_->cancelled.load()) {
        pumpTunnel();
        if (session_->cancelled.load())
            break;

        if (keepAlive_ && keepAliveTimer_.elapsed() >= 15000) {
            int secondsToNext = kKeepAliveIntervalSeconds;
            libssh2_keepalive_send(finalSession_, &secondsToNext);
            keepAliveTimer_.restart();
        }

        std::vector<struct pollfd> fds;
        int finalIndex = -1;
        int listenIndex = -1;
        short finalEvents = POLLIN;
        const int directions = libssh2_session_block_directions(finalSession_);
        if (directions & LIBSSH2_SESSION_BLOCK_INBOUND)
            finalEvents |= POLLIN;
        if (directions & LIBSSH2_SESSION_BLOCK_OUTBOUND)
            finalEvents |= POLLOUT;
        if (finalFd_ >= 0) {
            struct pollfd pfd;
            pfd.fd = finalFd_;
            pfd.events = finalEvents;
            pfd.revents = 0;
            finalIndex = static_cast<int>(fds.size());
            fds.push_back(pfd);
        }
        if (tunnelListenFd_ >= 0) {
            struct pollfd pfd;
            pfd.fd = tunnelListenFd_;
            pfd.events = POLLIN;
            pfd.revents = 0;
            listenIndex = static_cast<int>(fds.size());
            fds.push_back(pfd);
        }
        for (const TunnelClient &client : tunnelClients_) {
            short events = 0;
            const bool handshake = client.socksStage == TunnelClient::SocksStage::Greeting
                || client.socksStage == TunnelClient::SocksStage::Auth
                || client.socksStage == TunnelClient::SocksStage::Request;
            if (!client.localReadClosed) {
                if (handshake && client.handshake.size() < kMaxSocksHandshake) {
                    events |= POLLIN;
                } else if (client.channel
                           && client.toRemote.size() < static_cast<int>(kMaxTunnelBuffer)) {
                    events |= POLLIN;
                }
            }
            if (!client.toClient.isEmpty())
                events |= POLLOUT;
            if (events == 0 || client.fd < 0)
                continue;
            struct pollfd pfd;
            pfd.fd = client.fd;
            pfd.events = events;
            pfd.revents = 0;
            fds.push_back(pfd);
        }
        if (finalIndex < 0) {
            if (error)
                *error = QStringLiteral("内部错误：SSH 会话套接字已关闭");
            return false;
        }

        const int rc = ::poll(fds.data(), static_cast<nfds_t>(fds.size()),
                              kTunnelPollIntervalMs);
        if (rc < 0) {
            if (errno == EINTR)
                continue;
            if (session_->cancelled.load())
                break;
            if (error) {
                *error = QStringLiteral("隧道网络轮询失败：%1")
                             .arg(posixErrorString(errno));
            }
            return false;
        }
        if (session_->cancelled.load())
            break;
        if (fds[static_cast<size_t>(finalIndex)].revents
            & (POLLERR | POLLHUP | POLLNVAL)) {
            if (error)
                *error = QStringLiteral("SSH 隧道连接已断开");
            return false;
        }
        if (listenIndex >= 0
            && (fds[static_cast<size_t>(listenIndex)].revents
                & (POLLERR | POLLHUP | POLLNVAL))) {
            if (error)
                *error = QStringLiteral("本地隧道监听已失效");
            return false;
        }
    }
    return true;
}

bool BuiltinSshWorker::openTunnelChannel(TunnelClient &client, const QString &host, int port,
                                         QString *error)
{
    if (!finalSession_ || session_->cancelled.load()) {
        if (error)
            *error = QStringLiteral("连接已取消");
        return false;
    }
    const QByteArray targetHost = host.toUtf8();
    libssh2_session_set_blocking(finalSession_, 1);
    LIBSSH2_CHANNEL *channel = libssh2_channel_direct_tcpip_ex(
        finalSession_, targetHost.constData(), port, "127.0.0.1", 0);
    libssh2_session_set_blocking(finalSession_, 0);
    if (!channel) {
        if (error) {
            *error = sessionError(
                finalSession_, QStringLiteral("无法转发到 %1:%2").arg(host).arg(port));
        }
        return false;
    }
    client.channel = channel;
    return true;
}

void BuiltinSshWorker::processTunnelSocks(TunnelClient &client)
{
    for (;;) {
        if (client.socksFailed)
            return;
        if (client.socksStage == TunnelClient::SocksStage::Greeting) {
            if (client.handshake.size() < 2)
                return;
            const auto *data = reinterpret_cast<const unsigned char *>(
                client.handshake.constData());
            if (data[0] != 5 || client.handshake.size() < 2 + data[1]) {
                if (data[0] != 5) {
                    client.socksFailed = true;
                    client.socksStage = TunnelClient::SocksStage::Failed;
                    client.localReadClosed = true;
                }
                return;
            }
            const int methods = data[1];
            bool supportsNoAuth = false;
            bool supportsUserPass = false;
            for (int i = 0; i < methods; ++i) {
                if (data[2 + i] == 0) {
                    supportsNoAuth = true;
                } else if (data[2 + i] == 2) {
                    supportsUserPass = true;
                }
            }
            client.handshake.remove(0, 2 + methods);
            if (socksAuthEnabled_) {
                if (!supportsUserPass) {
                    client.toClient.append(QByteArray("\x05\xff", 2));
                    client.socksFailed = true;
                    client.socksStage = TunnelClient::SocksStage::Failed;
                    client.localReadClosed = true;
                    return;
                }
                client.toClient.append(QByteArray("\x05\x02", 2));
                client.socksStage = TunnelClient::SocksStage::Auth;
                continue;
            }
            if (!supportsNoAuth) {
                client.toClient.append(QByteArray("\x05\xff", 2));
                client.socksFailed = true;
                client.socksStage = TunnelClient::SocksStage::Failed;
                client.localReadClosed = true;
                return;
            }
            client.toClient.append(QByteArray("\x05\x00", 2));
            client.socksStage = TunnelClient::SocksStage::Request;
            continue;
        }
        if (client.socksStage == TunnelClient::SocksStage::Auth) {
            if (client.handshake.size() < 2)
                return;
            const auto *data = reinterpret_cast<const unsigned char *>(
                client.handshake.constData());
            if (data[0] != 1) {
                client.toClient.append(QByteArray("\x01\x01", 2));
                client.socksFailed = true;
                client.socksStage = TunnelClient::SocksStage::Failed;
                client.localReadClosed = true;
                return;
            }
            const int usernameLength = data[1];
            if (client.handshake.size() < 2 + usernameLength + 1)
                return;
            const int passwordLength = data[2 + usernameLength];
            if (client.handshake.size() < 2 + usernameLength + 1 + passwordLength)
                return;
            const QByteArray username(
                reinterpret_cast<const char *>(data + 2), usernameLength);
            const QByteArray password(
                reinterpret_cast<const char *>(data + 2 + usernameLength + 1),
                passwordLength);
            client.handshake.remove(0, 2 + usernameLength + 1 + passwordLength);
            if (usernameLength == 0 || passwordLength == 0
                || !constantTimeEquals(username, socksUsername_.toUtf8())
                || !constantTimeEquals(password, socksPassword_.toUtf8())) {
                client.toClient.append(QByteArray("\x01\x01", 2));
                client.socksFailed = true;
                client.socksStage = TunnelClient::SocksStage::Failed;
                client.localReadClosed = true;
                return;
            }
            client.toClient.append(QByteArray("\x01\x00", 2));
            client.socksStage = TunnelClient::SocksStage::Request;
            continue;
        }
        if (client.socksStage != TunnelClient::SocksStage::Request)
            return;
        if (client.handshake.size() < 4)
            return;
        const auto *data = reinterpret_cast<const unsigned char *>(
            client.handshake.constData());
        if (data[0] != 5 || data[2] != 0) {
            client.toClient.append(socks5Reply(0x01));
            client.socksFailed = true;
            client.socksStage = TunnelClient::SocksStage::Failed;
            client.localReadClosed = true;
            return;
        }
        const unsigned char command = data[1];
        if (command != 1) {
            client.toClient.append(socks5Reply(0x07));
            client.socksFailed = true;
            client.socksStage = TunnelClient::SocksStage::Failed;
            client.localReadClosed = true;
            return;
        }
        const unsigned char addressType = data[3];
        int offset = 4;
        QString target;
        if (addressType == 1) {
            if (client.handshake.size() < offset + 4 + 2)
                return;
            char text[INET_ADDRSTRLEN] = {};
            if (!::inet_ntop(AF_INET, data + offset, text, sizeof(text))) {
                client.toClient.append(socks5Reply(0x01));
                client.socksFailed = true;
                client.socksStage = TunnelClient::SocksStage::Failed;
                client.localReadClosed = true;
                return;
            }
            target = QString::fromLatin1(text);
            offset += 4;
        } else if (addressType == 3) {
            if (client.handshake.size() < offset + 1)
                return;
            const int length = data[offset];
            if (client.handshake.size() < offset + 1 + length + 2)
                return;
            target = QString::fromUtf8(
                reinterpret_cast<const char *>(data + offset + 1), length);
            offset += 1 + length;
        } else if (addressType == 4) {
            if (client.handshake.size() < offset + 16 + 2)
                return;
            char text[INET6_ADDRSTRLEN] = {};
            if (!::inet_ntop(AF_INET6, data + offset, text, sizeof(text))) {
                client.toClient.append(socks5Reply(0x01));
                client.socksFailed = true;
                client.socksStage = TunnelClient::SocksStage::Failed;
                client.localReadClosed = true;
                return;
            }
            target = QString::fromLatin1(text);
            offset += 16;
        } else {
            client.toClient.append(socks5Reply(0x08));
            client.socksFailed = true;
            client.socksStage = TunnelClient::SocksStage::Failed;
            client.localReadClosed = true;
            return;
        }
        const int port = (static_cast<int>(data[offset]) << 8)
            | static_cast<int>(data[offset + 1]);
        offset += 2;
        if (target.isEmpty() || port < 1 || port > 65535) {
            client.toClient.append(socks5Reply(0x01));
            client.socksFailed = true;
            client.socksStage = TunnelClient::SocksStage::Failed;
            client.localReadClosed = true;
            return;
        }
        client.handshake.remove(0, offset);
        if (!openTunnelChannel(client, target, port, nullptr)) {
            client.toClient.append(socks5Reply(0x01));
            client.socksFailed = true;
            client.socksStage = TunnelClient::SocksStage::Failed;
            client.localReadClosed = true;
            return;
        }
        client.toClient.append(socks5Reply(0x00));
        client.socksStage = TunnelClient::SocksStage::Connected;
        client.toRemote.append(client.handshake);
        client.handshake.clear();
        return;
    }
}

void BuiltinSshWorker::releaseTunnelClient(TunnelClient &client)
{
    if (client.channel) {
        if (finalSession_) {
            libssh2_session_set_blocking(finalSession_, 1);
            libssh2_channel_free(client.channel);
            libssh2_session_set_blocking(finalSession_, 0);
        }
        client.channel = nullptr;
    }
    if (client.fd >= 0) {
        session_->closeSocket(client.fd);
        client.fd = -1;
    }
}

void BuiltinSshWorker::dropFinishedTunnelClients()
{
    for (auto it = tunnelClients_.begin(); it != tunnelClients_.end();) {
        bool done = it->fatal;
        if (it->channel && it->remoteReadClosed && it->toClient.isEmpty())
            done = true;
        if (!it->channel && it->socksFailed && it->toClient.isEmpty())
            done = true;
        if (done) {
            releaseTunnelClient(*it);
            it = tunnelClients_.erase(it);
        } else {
            ++it;
        }
    }
}

void BuiltinSshWorker::pumpTunnel()
{
    if (!finalSession_)
        return;
    const bool dynamic = tunnel_.type == QLatin1String("dynamic");

    if (tunnelListenFd_ >= 0) {
        for (;;) {
            const int fd = acceptSocket(tunnelListenFd_);
            if (fd < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            if (tunnelClients_.size() >= static_cast<size_t>(kMaxTunnelClients)
                || session_->cancelled.load()) {
                ::close(fd);
                continue;
            }
            if (!setNonBlocking(fd, true) || !session_->watchSocket(fd)) {
                ::close(fd);
                continue;
            }
            TunnelClient client;
            client.fd = fd;
            if (dynamic) {
                client.socksStage = TunnelClient::SocksStage::Greeting;
            } else {
                QString openError;
                if (!openTunnelChannel(client, tunnel_.targetHost, tunnel_.targetPort,
                                       &openError)) {
                    releaseTunnelClient(client);
                    continue;
                }
            }
            tunnelClients_.push_back(std::move(client));
        }
    }

    if (tunnelForwardListener_) {
        for (;;) {
            LIBSSH2_CHANNEL *channel =
                libssh2_channel_forward_accept(tunnelForwardListener_);
            if (!channel)
                break;
            if (tunnelClients_.size() >= static_cast<size_t>(kMaxTunnelClients)
                || session_->cancelled.load()) {
                TunnelClient temp;
                temp.channel = channel;
                releaseTunnelClient(temp);
                continue;
            }
            QString connectError;
            const int fd = connectTcp(tunnel_.targetHost, tunnel_.targetPort,
                                      plan_.connectTimeout * 1000, session_->cancelled,
                                      &connectError);
            if (fd < 0) {
                TunnelClient temp;
                temp.channel = channel;
                releaseTunnelClient(temp);
                continue;
            }
            setNonBlocking(fd, true);
            if (!session_->watchSocket(fd)) {
                ::close(fd);
                TunnelClient temp;
                temp.channel = channel;
                releaseTunnelClient(temp);
                continue;
            }
            TunnelClient client;
            client.fd = fd;
            client.channel = channel;
            client.socksStage = TunnelClient::SocksStage::None;
            tunnelClients_.push_back(std::move(client));
        }
    }

    for (TunnelClient &client : tunnelClients_) {
        if (client.fatal || client.fd < 0)
            continue;

        if (client.socksStage == TunnelClient::SocksStage::Greeting
            || client.socksStage == TunnelClient::SocksStage::Auth
            || client.socksStage == TunnelClient::SocksStage::Request) {
            if (!client.localReadClosed) {
                char buffer[4096];
                while (client.handshake.size() < kMaxSocksHandshake) {
                    const ssize_t received = ::recv(client.fd, buffer, sizeof(buffer), 0);
                    if (received > 0) {
                        client.handshake.append(buffer, static_cast<int>(received));
                        if (client.handshake.size() >= kMaxSocksHandshake)
                            break;
                        continue;
                    }
                    if (received == 0) {
                        client.localReadClosed = true;
                        break;
                    }
                    if (errno == EINTR)
                        continue;
                    if (errno == EAGAIN || errno == EWOULDBLOCK)
                        break;
                    client.localReadClosed = true;
                    break;
                }
            }
            processTunnelSocks(client);
            if (client.channel == nullptr && !client.socksFailed
                && (client.localReadClosed
                    || client.handshake.size() >= kMaxSocksHandshake)) {
                client.socksFailed = true;
                client.socksStage = TunnelClient::SocksStage::Failed;
                client.localReadClosed = true;
            }
        }

        if (client.channel) {
            if (!client.remoteReadClosed
                && client.toClient.size() < static_cast<int>(kMaxTunnelBuffer)) {
                char buffer[32768];
                while (client.toClient.size() < static_cast<int>(kMaxTunnelBuffer)) {
                    const ssize_t received = libssh2_channel_read(
                        client.channel, buffer, sizeof(buffer));
                    if (received > 0) {
                        client.toClient.append(buffer, static_cast<int>(received));
                        if (client.toClient.size() >= static_cast<int>(kMaxTunnelBuffer))
                            break;
                        continue;
                    }
                    if (received == 0) {
                        if (libssh2_channel_eof(client.channel))
                            client.remoteReadClosed = true;
                        break;
                    }
                    if (received == LIBSSH2_ERROR_EAGAIN)
                        break;
                    if (libssh2_channel_eof(client.channel))
                        client.remoteReadClosed = true;
                    else
                        client.fatal = true;
                    break;
                }
            }

            while (!client.toClient.isEmpty()) {
                const ssize_t sent = ::send(client.fd, client.toClient.constData(),
                                            static_cast<size_t>(client.toClient.size()),
                                            kSendFlags);
                if (sent > 0) {
                    client.toClient.remove(0, static_cast<int>(sent));
                    continue;
                }
                if (sent < 0 && errno == EINTR)
                    continue;
                if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                    break;
                client.fatal = true;
                break;
            }

            if (!client.localReadClosed
                && client.toRemote.size() < static_cast<int>(kMaxTunnelBuffer)) {
                char buffer[32768];
                while (client.toRemote.size() < static_cast<int>(kMaxTunnelBuffer)) {
                    const ssize_t received = ::recv(client.fd, buffer, sizeof(buffer), 0);
                    if (received > 0) {
                        client.toRemote.append(buffer, static_cast<int>(received));
                        if (client.toRemote.size() >= static_cast<int>(kMaxTunnelBuffer))
                            break;
                        continue;
                    }
                    if (received == 0) {
                        client.localReadClosed = true;
                        break;
                    }
                    if (errno == EINTR)
                        continue;
                    if (errno == EAGAIN || errno == EWOULDBLOCK)
                        break;
                    client.localReadClosed = true;
                    break;
                }
            }

            if (client.fatal)
                continue;

            while (!client.toRemote.isEmpty()) {
                const ssize_t sent = libssh2_channel_write(
                    client.channel, client.toRemote.constData(),
                    static_cast<size_t>(client.toRemote.size()));
                if (sent > 0) {
                    client.toRemote.remove(0, static_cast<int>(sent));
                    continue;
                }
                if (sent == LIBSSH2_ERROR_EAGAIN)
                    break;
                client.fatal = true;
                break;
            }

            if (client.localReadClosed && client.toRemote.isEmpty()
                && !client.remoteWriteClosed) {
                const int rc = libssh2_channel_send_eof(client.channel);
                if (rc == 0 || rc != LIBSSH2_ERROR_EAGAIN)
                    client.remoteWriteClosed = true;
            }
        } else {
            while (!client.toClient.isEmpty()) {
                const ssize_t sent = ::send(client.fd, client.toClient.constData(),
                                            static_cast<size_t>(client.toClient.size()),
                                            kSendFlags);
                if (sent > 0) {
                    client.toClient.remove(0, static_cast<int>(sent));
                    continue;
                }
                if (sent < 0 && errno == EINTR)
                    continue;
                if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                    break;
                client.fatal = true;
                break;
            }
        }
    }
    dropFinishedTunnelClients();
}

void BuiltinSshWorker::cleanupTunnel()
{
    if (finalSession_)
        libssh2_session_set_blocking(finalSession_, 1);
    for (TunnelClient &client : tunnelClients_) {
        if (client.channel) {
            if (finalSession_)
                libssh2_channel_free(client.channel);
            client.channel = nullptr;
        }
        if (client.fd >= 0) {
            session_->closeSocket(client.fd);
            client.fd = -1;
        }
    }
    tunnelClients_.clear();
    if (tunnelForwardListener_) {
        if (finalSession_)
            libssh2_channel_forward_cancel(tunnelForwardListener_);
        tunnelForwardListener_ = nullptr;
    }
    if (tunnelListenFd_ >= 0) {
        session_->closeSocket(tunnelListenFd_);
        tunnelListenFd_ = -1;
    }
    cleanseString(&socksPassword_);
    cleanseString(&socksUsername_);
    socksAuthEnabled_ = false;
}

void BuiltinSshWorker::listSftpDirectory(const QString &path, bool resolveSymlinks)
{
    if (finished_ || session_->cancelled.load())
        return;
    if (!sftp_) {
        emit sftpDirectoryListed(path, SftpEntryList(),
                                 QStringLiteral("SFTP 会话尚未连接"));
        return;
    }
    const QByteArray encodedPath = path.toUtf8();
    LIBSSH2_SFTP_HANDLE *handle = libssh2_sftp_open_ex(
        sftp_, encodedPath.constData(), static_cast<unsigned int>(encodedPath.size()),
        0, 0, LIBSSH2_SFTP_OPENDIR);
    if (!handle) {
        emit sftpDirectoryListed(path, SftpEntryList(),
                                 sftpError(finalSession_, sftp_,
                                           QStringLiteral("无法读取目录 %1").arg(path)));
        return;
    }

    SftpEntryList entries;
    QString error;
    while (!session_->cancelled.load()) {
        char nameBuffer[4096];
        LIBSSH2_SFTP_ATTRIBUTES attrs;
        std::memset(&attrs, 0, sizeof(attrs));
        const int count = libssh2_sftp_readdir_ex(handle, nameBuffer, sizeof(nameBuffer),
                                                  nullptr, 0, &attrs);
        if (count > 0) {
            const QString name = QString::fromUtf8(nameBuffer, count);
            if (name == QLatin1String(".") || name == QLatin1String(".."))
                continue;
            if (entries.size() >= 200000) {
                error = QStringLiteral("目录条目数量超过上限（200000）：%1").arg(path);
                break;
            }
            SftpEntry entry;
            entry.name = name;
            if (attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) {
                entry.permissions = attrs.permissions;
                entry.isDirectory = S_ISDIR(attrs.permissions);
                entry.isSymlink = S_ISLNK(attrs.permissions);
                entry.isRegularFile = S_ISREG(attrs.permissions);
            }
            if (attrs.flags & LIBSSH2_SFTP_ATTR_SIZE)
                entry.size = attrs.filesize;
            if (attrs.flags & LIBSSH2_SFTP_ATTR_ACMODTIME)
                entry.mtime = static_cast<quint32>(attrs.mtime);
            entries.append(entry);
            continue;
        }
        if (count == 0)
            break;
        error = sftpError(finalSession_, sftp_,
                          QStringLiteral("读取目录 %1 失败").arg(path));
        break;
    }
    libssh2_sftp_close(handle);
    if (error.isEmpty() && resolveSymlinks && !session_->cancelled.load()) {
        for (SftpEntry &entry : entries) {
            if (!entry.isSymlink)
                continue;
            const QByteArray encodedChild = joinRemoteChild(path, entry.name).toUtf8();
            LIBSSH2_SFTP_ATTRIBUTES targetAttrs;
            std::memset(&targetAttrs, 0, sizeof(targetAttrs));
            if (libssh2_sftp_stat_ex(
                    sftp_, encodedChild.constData(),
                    static_cast<unsigned int>(encodedChild.size()),
                    LIBSSH2_SFTP_STAT, &targetAttrs) == 0
                && (targetAttrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS)
                && S_ISDIR(targetAttrs.permissions)) {
                entry.isDirectory = true;
                entry.isRegularFile = false;
            }
            if (session_->cancelled.load())
                break;
        }
    }
    if (!session_->cancelled.load())
        emit sftpDirectoryListed(path, entries, error);
}

void BuiltinSshWorker::resolveSftpPath(const QString &path)
{
    if (finished_ || session_->cancelled.load())
        return;
    if (!sftp_) {
        emit sftpPathResolved(path, false, QStringLiteral("SFTP 会话尚未连接"));
        return;
    }
    const QByteArray encoded = path.toUtf8();
    LIBSSH2_SFTP_ATTRIBUTES attrs;
    std::memset(&attrs, 0, sizeof(attrs));
    if (libssh2_sftp_stat_ex(sftp_, encoded.constData(),
                             static_cast<unsigned int>(encoded.size()),
                             LIBSSH2_SFTP_STAT, &attrs) != 0) {
        emit sftpPathResolved(
            path, false,
            sftpError(finalSession_, sftp_,
                      QStringLiteral("无法解析符号链接 %1").arg(path)));
        return;
    }
    if (!(attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS)) {
        emit sftpPathResolved(path, false,
                              QStringLiteral("无法确认符号链接目标类型：%1").arg(path));
        return;
    }
    emit sftpPathResolved(path, S_ISDIR(attrs.permissions), QString());
}

void BuiltinSshWorker::uploadSftpFile(const QString &localPath, const QString &remotePath,
                                      bool allowOverwrite, quint64 transferId,
                                      const QString &tempRemotePath, bool resume,
                                      bool keepTempOnFailure)
{
    if (finished_ || session_->cancelled.load())
        return;
    auto fail = [this, &localPath, &remotePath](const QString &message) {
        emit sftpTransferFinished(false, localPath, remotePath, message);
    };
    if (sftpTransferCanceled(transferId)) {
        fail(QStringLiteral("传输已取消"));
        return;
    }
    if (!sftp_) {
        fail(QStringLiteral("SFTP 会话尚未连接"));
        return;
    }
    const QByteArray encodedTarget = remotePath.toUtf8();
    auto statTarget = [this, &remotePath](const QByteArray &encoded,
                                         LIBSSH2_SFTP_ATTRIBUTES *attrs,
                                         bool *exists, QString *statError) {
        std::memset(attrs, 0, sizeof(*attrs));
        const int rc = libssh2_sftp_stat_ex(
            sftp_, encoded.constData(), static_cast<unsigned int>(encoded.size()),
            LIBSSH2_SFTP_LSTAT, attrs);
        if (rc == 0) {
            *exists = true;
            return true;
        }
        if (libssh2_sftp_last_error(sftp_) == LIBSSH2_FX_NO_SUCH_FILE) {
            *exists = false;
            return true;
        }
        *statError = sftpError(finalSession_, sftp_,
                               QStringLiteral("无法检查远端目标 %1").arg(remotePath));
        return false;
    };

    LIBSSH2_SFTP_ATTRIBUTES targetAttrs;
    bool targetExists = false;
    QString targetError;
    if (!statTarget(encodedTarget, &targetAttrs, &targetExists, &targetError)) {
        fail(targetError);
        return;
    }
    if (targetExists) {
        if (!(targetAttrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS)) {
            fail(QStringLiteral("无法确认远端目标类型：%1").arg(remotePath));
            return;
        }
        if (S_ISDIR(targetAttrs.permissions)) {
            fail(QStringLiteral("远端目标是目录，无法用文件覆盖：%1").arg(remotePath));
            return;
        }
        if (!S_ISREG(targetAttrs.permissions)) {
            fail(QStringLiteral("远端目标不是普通文件，拒绝覆盖：%1").arg(remotePath));
            return;
        }
        if (!allowOverwrite) {
            fail(QStringLiteral("远端文件已存在，未确认覆盖：%1").arg(remotePath));
            return;
        }
    }

    const QByteArray encodedLocal = QFile::encodeName(localPath);
    const int sourceFd = ::open(encodedLocal.constData(),
                                O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (sourceFd < 0) {
        fail(QStringLiteral("无法打开本地文件：%1")
                 .arg(posixErrorString(errno)));
        return;
    }
    struct stat sourceStat;
    if (::fstat(sourceFd, &sourceStat) != 0) {
        const QString message = QStringLiteral("无法检查本地文件：%1")
                                    .arg(posixErrorString(errno));
        ::close(sourceFd);
        fail(message);
        return;
    }
    if (!S_ISREG(sourceStat.st_mode)) {
        ::close(sourceFd);
        fail(QStringLiteral("只能上传普通文件：%1").arg(localPath));
        return;
    }
    const qint64 total = qMax<qint64>(0, static_cast<qint64>(sourceStat.st_size));
    const long tempMode = targetExists
        ? static_cast<long>(targetAttrs.permissions & 07777) : 0644L;
    const QString tempRemote =
        tempRemotePath.isEmpty() ? transferTempPath(remotePath) : tempRemotePath;
    const QByteArray encodedTempRemote = tempRemote.toUtf8();
    auto cleanupTemp = [this, &encodedTempRemote]() {
        libssh2_sftp_unlink_ex(sftp_, encodedTempRemote.constData(),
                               static_cast<unsigned int>(encodedTempRemote.size()));
    };
    auto transferCanceled = [this, transferId]() {
        return finished_ || session_->cancelled.load()
            || sftpTransferCanceled(transferId);
    };

    QString error;
    bool success = false;
    for (int attempt = 0; attempt <= kSftpTransferMaxRetries; ++attempt) {
        if (transferCanceled()) {
            error = QStringLiteral("传输已取消");
            break;
        }
        bool attemptSuccess = true;
        bool retryable = false;
        qint64 offset = 0;
        if (resume || attempt > 0) {
            LIBSSH2_SFTP_ATTRIBUTES tempAttrs;
            std::memset(&tempAttrs, 0, sizeof(tempAttrs));
            const int rc = libssh2_sftp_stat_ex(
                sftp_, encodedTempRemote.constData(),
                static_cast<unsigned int>(encodedTempRemote.size()),
                LIBSSH2_SFTP_LSTAT, &tempAttrs);
            if (rc != 0) {
                if (libssh2_sftp_last_error(sftp_) != LIBSSH2_FX_NO_SUCH_FILE) {
                    error = sftpError(finalSession_, sftp_,
                                      QStringLiteral("无法检查上传临时文件 %1").arg(remotePath));
                    attemptSuccess = false;
                    retryable = true;
                }
            } else if (!(tempAttrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS)
                       || !(tempAttrs.flags & LIBSSH2_SFTP_ATTR_SIZE)
                       || !S_ISREG(tempAttrs.permissions)
                       || static_cast<quint64>(tempAttrs.filesize)
                              > static_cast<quint64>(total)) {
                error = QStringLiteral("上传临时文件状态异常：%1").arg(remotePath);
                attemptSuccess = false;
                retryable = false;
            } else {
                offset = static_cast<qint64>(tempAttrs.filesize);
            }
        }

        LIBSSH2_SFTP_HANDLE *handle = nullptr;
        if (attemptSuccess) {
            unsigned long flags = LIBSSH2_FXF_WRITE | LIBSSH2_FXF_CREAT;
            if (offset == 0)
                flags |= LIBSSH2_FXF_TRUNC;
            handle = libssh2_sftp_open_ex(
                sftp_, encodedTempRemote.constData(),
                static_cast<unsigned int>(encodedTempRemote.size()), flags, tempMode,
                LIBSSH2_SFTP_OPENFILE);
            if (!handle) {
                error = sftpError(finalSession_, sftp_,
                                  QStringLiteral("无法创建远程文件 %1").arg(remotePath));
                attemptSuccess = false;
                retryable = true;
            } else if (offset > 0) {
                if (::lseek(sourceFd, offset, SEEK_SET) < 0) {
                    error = QStringLiteral("定位本地文件失败：%1")
                                .arg(posixErrorString(errno));
                    attemptSuccess = false;
                    retryable = false;
                } else {
                    libssh2_sftp_seek64(handle, offset);
                }
            }
        }

        qint64 done = offset;
        emit sftpTransferProgress(localPath, remotePath, done, total);
        if (attemptSuccess) {
            QElapsedTimer throttle;
            throttle.start();
            char buffer[64 * 1024];
            while (!transferCanceled()) {
                const ssize_t readCount = ::read(sourceFd, buffer, sizeof(buffer));
                if (readCount < 0) {
                    if (errno == EINTR)
                        continue;
                    if (errno == EAGAIN) {
                        QThread::msleep(5);
                        continue;
                    }
                    error = QStringLiteral("读取本地文件失败：%1")
                                .arg(posixErrorString(errno));
                    attemptSuccess = false;
                    break;
                }
                if (readCount == 0)
                    break;
                const char *data = buffer;
                qint64 remaining = readCount;
                while (remaining > 0) {
                    if (transferCanceled()) {
                        attemptSuccess = false;
                        error = QStringLiteral("传输已取消");
                        break;
                    }
                    const ssize_t written = libssh2_sftp_write(
                        handle, data, static_cast<size_t>(remaining));
                    if (written > 0) {
                        data += written;
                        remaining -= written;
                        done += written;
                        continue;
                    }
                    if (written == LIBSSH2_ERROR_EAGAIN) {
                        QThread::msleep(5);
                        continue;
                    }
                    error = sftpError(finalSession_, sftp_,
                                      QStringLiteral("上传 %1 失败").arg(remotePath));
                    attemptSuccess = false;
                    retryable = true;
                    break;
                }
                if (!attemptSuccess)
                    break;
                if (throttle.elapsed() >= 100) {
                    emit sftpTransferProgress(localPath, remotePath, done, total);
                    throttle.restart();
                }
            }
            if (attemptSuccess && transferCanceled()) {
                attemptSuccess = false;
                error = QStringLiteral("传输已取消");
            }
            if (attemptSuccess && done != total) {
                attemptSuccess = false;
                retryable = false;
                error = QStringLiteral("本地文件在传输期间发生变化：%1").arg(localPath);
            }
        }

        const int closeResult = handle ? libssh2_sftp_close(handle) : 0;
        if (attemptSuccess && closeResult != 0) {
            attemptSuccess = false;
            retryable = true;
            error = sftpError(finalSession_, sftp_,
                              QStringLiteral("关闭上传临时文件失败：%1").arg(remotePath));
        }
        if (attemptSuccess) {
            success = true;
            break;
        }
        if (retryable && attempt < kSftpTransferMaxRetries && !transferCanceled()) {
            emit sftpTransferRetrying(localPath, remotePath, attempt + 1,
                                      kSftpTransferMaxRetries, error);
            continue;
        }
        break;
    }
    ::close(sourceFd);
    if (success && transferCanceled()) {
        success = false;
        error = QStringLiteral("传输已取消");
    }
    if (!success) {
        if (!keepTempOnFailure || !isTransientSftpConnectionError(error))
            cleanupTemp();
        emit sftpTransferFinished(false, localPath, remotePath, error);
        return;
    }
    if (success) {
        LIBSSH2_SFTP_ATTRIBUTES currentAttrs;
        bool currentExists = false;
        QString statError;
        if (!statTarget(encodedTarget, &currentAttrs, &currentExists, &statError)) {
            success = false;
            error = statError;
        } else if (currentExists) {
            if (!(currentAttrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS)) {
                success = false;
                error = QStringLiteral("无法确认远端目标类型：%1").arg(remotePath);
            } else if (S_ISDIR(currentAttrs.permissions)) {
                success = false;
                error = QStringLiteral("远端目标是目录，无法用文件覆盖：%1").arg(remotePath);
            } else if (!S_ISREG(currentAttrs.permissions)) {
                success = false;
                error = QStringLiteral("远端目标不是普通文件，拒绝覆盖：%1").arg(remotePath);
            } else if (!allowOverwrite) {
                success = false;
                error = QStringLiteral("远端文件已存在，未确认覆盖：%1").arg(remotePath);
            } else {
                LIBSSH2_SFTP_ATTRIBUTES perms;
                std::memset(&perms, 0, sizeof(perms));
                perms.flags = LIBSSH2_SFTP_ATTR_PERMISSIONS;
                perms.permissions = currentAttrs.permissions & 07777;
                if (libssh2_sftp_stat_ex(
                        sftp_, encodedTempRemote.constData(),
                        static_cast<unsigned int>(encodedTempRemote.size()),
                        LIBSSH2_SFTP_SETSTAT, &perms) != 0) {
                    success = false;
                    error = sftpError(finalSession_, sftp_,
                                      QStringLiteral("无法保留远端文件权限 %1").arg(remotePath));
                } else if (libssh2_sftp_rename_ex(
                               sftp_, encodedTempRemote.constData(),
                               static_cast<unsigned int>(encodedTempRemote.size()),
                               encodedTarget.constData(),
                               static_cast<unsigned int>(encodedTarget.size()),
                               LIBSSH2_SFTP_RENAME_OVERWRITE | LIBSSH2_SFTP_RENAME_ATOMIC
                                   | LIBSSH2_SFTP_RENAME_NATIVE) != 0) {
                    success = false;
                    error = sftpError(finalSession_, sftp_,
                                      QStringLiteral("无法原子替换远端文件 %1").arg(remotePath));
                }
            }
        } else if (libssh2_sftp_rename_ex(
                       sftp_, encodedTempRemote.constData(),
                       static_cast<unsigned int>(encodedTempRemote.size()),
                       encodedTarget.constData(),
                       static_cast<unsigned int>(encodedTarget.size()), 0) != 0) {
            success = false;
            error = sftpError(finalSession_, sftp_,
                              QStringLiteral("无法提交上传文件 %1").arg(remotePath));
        }
    }
    if (!success) {
        if (!keepTempOnFailure || !isTransientSftpConnectionError(error))
            cleanupTemp();
        emit sftpTransferFinished(false, localPath, remotePath, error);
        return;
    }
    emit sftpTransferProgress(localPath, remotePath, total, total);
    emit sftpTransferFinished(true, localPath, remotePath, QString());
}

void BuiltinSshWorker::downloadSftpFile(const QString &remotePath, const QString &localPath,
                                        bool allowOverwrite, quint64 transferId,
                                        const QString &tempLocalPath, bool resume,
                                        bool keepTempOnFailure)
{
    if (finished_ || session_->cancelled.load())
        return;
    auto fail = [this, &remotePath, &localPath](const QString &message) {
        emit sftpTransferFinished(false, localPath, remotePath, message);
    };
    if (sftpTransferCanceled(transferId)) {
        fail(QStringLiteral("传输已取消"));
        return;
    }
    if (!sftp_) {
        fail(QStringLiteral("SFTP 会话尚未连接"));
        return;
    }
    if (!allowOverwrite && QFileInfo::exists(localPath)) {
        fail(QStringLiteral("本地文件已存在，未确认覆盖：%1").arg(localPath));
        return;
    }
    const QByteArray encodedRemote = remotePath.toUtf8();
    const QString tempLocal =
        tempLocalPath.isEmpty() ? transferTempPath(localPath) : tempLocalPath;
    auto transferCanceled = [this, transferId]() {
        return finished_ || session_->cancelled.load()
            || sftpTransferCanceled(transferId);
    };
    QString error;
    for (int attempt = 0; attempt <= kSftpTransferMaxRetries; ++attempt) {
        if (transferCanceled()) {
            error = QStringLiteral("传输已取消");
            break;
        }
        bool attemptSuccess = true;
        bool retryable = false;
        qint64 offset = 0;
        qint64 total = 0;
        bool totalKnown = false;

        LIBSSH2_SFTP_HANDLE *handle = libssh2_sftp_open_ex(
            sftp_, encodedRemote.constData(),
            static_cast<unsigned int>(encodedRemote.size()),
            LIBSSH2_FXF_READ, 0, LIBSSH2_SFTP_OPENFILE);
        if (!handle) {
            error = sftpError(finalSession_, sftp_,
                              QStringLiteral("无法打开远程文件 %1").arg(remotePath));
            attemptSuccess = false;
            retryable = true;
        }
        if (attemptSuccess) {
            LIBSSH2_SFTP_ATTRIBUTES attrs;
            std::memset(&attrs, 0, sizeof(attrs));
            if (libssh2_sftp_fstat_ex(handle, &attrs, 0) == 0
                && (attrs.flags & LIBSSH2_SFTP_ATTR_SIZE)) {
                const quint64 remoteSize = static_cast<quint64>(attrs.filesize);
                total = remoteSize
                        > static_cast<quint64>(std::numeric_limits<qint64>::max())
                    ? std::numeric_limits<qint64>::max()
                    : static_cast<qint64>(remoteSize);
                totalKnown = true;
            }
        }

        QFile local(tempLocal);
        if (attemptSuccess && (resume || attempt > 0)) {
            const QFileInfo tempInfo(tempLocal);
            if (tempInfo.exists()) {
                if (tempInfo.isSymLink() || !tempInfo.isFile()) {
                    error = QStringLiteral("下载临时文件不是普通文件：%1").arg(tempLocal);
                    attemptSuccess = false;
                    retryable = false;
                } else {
                    offset = tempInfo.size();
                    if (totalKnown && offset > total) {
                        error = QStringLiteral("下载临时文件大于远端文件：%1").arg(localPath);
                        attemptSuccess = false;
                        retryable = false;
                    }
                }
            }
        }
        if (attemptSuccess) {
            const bool resumeFile = (resume || attempt > 0) && offset > 0;
            const QIODevice::OpenMode mode = resumeFile
                ? QIODevice::ReadWrite : (QIODevice::WriteOnly | QIODevice::Truncate);
            if (!local.open(mode)) {
                error = QStringLiteral("无法写入本地文件：%1").arg(local.errorString());
                attemptSuccess = false;
                retryable = false;
            } else if (resumeFile) {
                if (!local.seek(offset)) {
                    error = QStringLiteral("无法定位本地临时文件：%1").arg(local.errorString());
                    attemptSuccess = false;
                    retryable = false;
                } else {
                    libssh2_sftp_seek64(handle, offset);
                }
            }
        }

        qint64 done = offset;
        emit sftpTransferProgress(localPath, remotePath, done, total);
        if (attemptSuccess) {
            QElapsedTimer throttle;
            throttle.start();
            char buffer[64 * 1024];
            while (!transferCanceled()) {
                const ssize_t read = libssh2_sftp_read(handle, buffer, sizeof(buffer));
                if (read > 0) {
                    const qint64 written = local.write(buffer, read);
                    if (written != read) {
                        error = QStringLiteral("写入本地文件失败：%1")
                                    .arg(local.errorString());
                        attemptSuccess = false;
                        retryable = false;
                        break;
                    }
                    done += read;
                    if (throttle.elapsed() >= 100) {
                        emit sftpTransferProgress(localPath, remotePath, done, total);
                        throttle.restart();
                    }
                    continue;
                }
                if (read == 0)
                    break;
                if (read == LIBSSH2_ERROR_EAGAIN) {
                    QThread::msleep(5);
                    continue;
                }
                error = sftpError(finalSession_, sftp_,
                                  QStringLiteral("下载 %1 失败").arg(remotePath));
                attemptSuccess = false;
                retryable = true;
                break;
            }
            if (attemptSuccess && transferCanceled()) {
                attemptSuccess = false;
                error = QStringLiteral("传输已取消");
            }
            if (attemptSuccess && !local.flush()) {
                error = QStringLiteral("写入本地文件失败：%1").arg(local.errorString());
                attemptSuccess = false;
                retryable = false;
            }
        }

        if (local.isOpen())
            local.close();
        const int closeResult = handle ? libssh2_sftp_close(handle) : 0;
        if (attemptSuccess && closeResult != 0) {
            error = sftpError(finalSession_, sftp_,
                              QStringLiteral("关闭下载临时文件失败：%1").arg(remotePath));
            attemptSuccess = false;
            retryable = true;
        }
        if (attemptSuccess) {
            QString replaceError;
            if (!commitLocalTransferFile(tempLocal, localPath, allowOverwrite,
                                         &replaceError)) {
                error = QStringLiteral("无法保存下载文件 %1：%2")
                            .arg(localPath, replaceError);
            } else {
                emit sftpTransferProgress(localPath, remotePath, total, total);
                emit sftpTransferFinished(true, localPath, remotePath, QString());
                return;
            }
        }
        if (retryable && attempt < kSftpTransferMaxRetries && !transferCanceled()) {
            emit sftpTransferRetrying(localPath, remotePath, attempt + 1,
                                      kSftpTransferMaxRetries, error);
            continue;
        }
        break;
    }
    if (!keepTempOnFailure || !isTransientSftpConnectionError(error))
        QFile::remove(tempLocal);
    emit sftpTransferFinished(false, localPath, remotePath, error);
}

void BuiltinSshWorker::createSftpDirectory(const QString &path)
{
    if (finished_ || session_->cancelled.load())
        return;
    if (!sftp_) {
        emit sftpOperationFinished(QStringLiteral("mkdir"), false, path,
                                   QStringLiteral("SFTP 会话尚未连接"));
        return;
    }
    const QByteArray encodedPath = path.toUtf8();
    const int rc = libssh2_sftp_mkdir_ex(
        sftp_, encodedPath.constData(), static_cast<unsigned int>(encodedPath.size()), 0755);
    if (rc == 0) {
        emit sftpOperationFinished(QStringLiteral("mkdir"), true, path, QString());
        return;
    }
    const QString message = sftpError(
        finalSession_, sftp_, QStringLiteral("无法创建目录 %1").arg(path));
    LIBSSH2_SFTP_ATTRIBUTES attrs;
    std::memset(&attrs, 0, sizeof(attrs));
    if (libssh2_sftp_stat_ex(sftp_, encodedPath.constData(),
                             static_cast<unsigned int>(encodedPath.size()),
                             LIBSSH2_SFTP_STAT, &attrs) == 0
        && (attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS)
        && S_ISDIR(attrs.permissions)) {
        emit sftpOperationFinished(QStringLiteral("mkdir"), true, path, QString());
        return;
    }
    emit sftpOperationFinished(QStringLiteral("mkdir"), false, path, message);
}

void BuiltinSshWorker::removeSftpFile(const QString &path)
{
    if (finished_ || session_->cancelled.load())
        return;
    if (!sftp_) {
        emit sftpOperationFinished(QStringLiteral("unlink"), false, path,
                                   QStringLiteral("SFTP 会话尚未连接"));
        return;
    }
    const QByteArray encodedPath = path.toUtf8();
    const int rc = libssh2_sftp_unlink_ex(
        sftp_, encodedPath.constData(), static_cast<unsigned int>(encodedPath.size()));
    if (rc == 0)
        emit sftpOperationFinished(QStringLiteral("unlink"), true, path, QString());
    else
        emit sftpOperationFinished(QStringLiteral("unlink"), false, path,
                                   sftpError(finalSession_, sftp_,
                                             QStringLiteral("无法删除文件 %1").arg(path)));
}

void BuiltinSshWorker::removeSftpDirectory(const QString &path)
{
    if (finished_ || session_->cancelled.load())
        return;
    if (!sftp_) {
        emit sftpOperationFinished(QStringLiteral("rmdir"), false, path,
                                   QStringLiteral("SFTP 会话尚未连接"));
        return;
    }
    const QByteArray encodedPath = path.toUtf8();
    const int rc = libssh2_sftp_rmdir_ex(
        sftp_, encodedPath.constData(), static_cast<unsigned int>(encodedPath.size()));
    if (rc == 0)
        emit sftpOperationFinished(QStringLiteral("rmdir"), true, path, QString());
    else
        emit sftpOperationFinished(QStringLiteral("rmdir"), false, path,
                                   sftpError(finalSession_, sftp_,
                                             QStringLiteral("无法删除目录 %1").arg(path)));
}

void BuiltinSshWorker::renameSftpPath(const QString &sourcePath,
                                      const QString &destinationPath)
{
    if (finished_ || session_->cancelled.load())
        return;
    if (!sftp_) {
        emit sftpOperationFinished(QStringLiteral("rename"), false, sourcePath,
                                   QStringLiteral("SFTP 会话尚未连接"));
        return;
    }
    const QByteArray encodedDestination = destinationPath.toUtf8();
    LIBSSH2_SFTP_ATTRIBUTES attributes;
    const int statResult = libssh2_sftp_stat_ex(
        sftp_, encodedDestination.constData(),
        static_cast<unsigned int>(encodedDestination.size()), LIBSSH2_SFTP_LSTAT,
        &attributes);
    if (statResult == 0) {
        emit sftpOperationFinished(
            QStringLiteral("rename"), false, sourcePath,
            QStringLiteral("目标名称已存在，未覆盖：%1").arg(destinationPath));
        return;
    }
    if (libssh2_sftp_last_error(sftp_) != LIBSSH2_FX_NO_SUCH_FILE) {
        emit sftpOperationFinished(
            QStringLiteral("rename"), false, sourcePath,
            sftpError(finalSession_, sftp_,
                      QStringLiteral("无法检查目标路径 %1").arg(destinationPath)));
        return;
    }
    const QByteArray encodedSource = sourcePath.toUtf8();
    const int renameResult = libssh2_sftp_rename_ex(
        sftp_, encodedSource.constData(),
        static_cast<unsigned int>(encodedSource.size()), encodedDestination.constData(),
        static_cast<unsigned int>(encodedDestination.size()), 0);
    if (renameResult == 0)
        emit sftpOperationFinished(QStringLiteral("rename"), true, sourcePath, QString());
    else
        emit sftpOperationFinished(
            QStringLiteral("rename"), false, sourcePath,
            sftpError(finalSession_, sftp_,
                      QStringLiteral("无法重命名 %1").arg(sourcePath)));
}

void BuiltinSshWorker::chmodSftpPath(const QString &path, quint32 mode)
{
    if (finished_ || session_->cancelled.load())
        return;
    if (!sftp_) {
        emit sftpOperationFinished(QStringLiteral("chmod"), false, path,
                                   QStringLiteral("SFTP 会话尚未连接"));
        return;
    }
    const QByteArray encodedPath = path.toUtf8();
    LIBSSH2_SFTP_ATTRIBUTES attributes;
    std::memset(&attributes, 0, sizeof(attributes));
    attributes.flags = LIBSSH2_SFTP_ATTR_PERMISSIONS;
    attributes.permissions = mode & 07777;
    const int rc = libssh2_sftp_stat_ex(
        sftp_, encodedPath.constData(), static_cast<unsigned int>(encodedPath.size()),
        LIBSSH2_SFTP_SETSTAT, &attributes);
    if (rc == 0)
        emit sftpOperationFinished(QStringLiteral("chmod"), true, path, QString());
    else
        emit sftpOperationFinished(
            QStringLiteral("chmod"), false, path,
            sftpError(finalSession_, sftp_,
                      QStringLiteral("无法修改权限 %1").arg(path)));
}

void BuiltinSshWorker::writeData(const QByteArray &data)
{
    if (finished_ || data.isEmpty())
        return;
    if (static_cast<qint64>(writeBuffer_.size()) + data.size() > kMaxInputBufferBytes) {
        emit inputBufferChanged(writeBuffer_.size(), 0);
        emit writeRejected();
        return;
    }
    writeBuffer_.append(data);
    session_->queuedInputBytes.store(writeBuffer_.size());
    emit inputBufferChanged(writeBuffer_.size(), data.size());
}

void BuiltinSshWorker::resizePty(int cols, int rows)
{
    if (finished_)
        return;
    pendingCols_ = qMax(1, cols);
    pendingRows_ = qMax(1, rows);
    resizePending_ = true;
}

void BuiltinSshWorker::requestStop()
{
    if (finished_)
        return;
    finish(0, false, QStringLiteral("会话已关闭"));
}

void BuiltinSshWorker::pump()
{
    if (finished_ || !finalSession_ || !channel_)
        return;

    if (resizePending_ && plan_.requestPty) {
        const int rc = libssh2_channel_request_pty_size_ex(channel_, pendingCols_,
                                                           pendingRows_, 0, 0);
        if (rc == 0) {
            resizePending_ = false;
        } else if (rc != LIBSSH2_ERROR_EAGAIN) {
            resizePending_ = false;
        }
    } else if (resizePending_) {
        resizePending_ = false;
    }

    // Both the work in this timer tick and the data waiting in the GUI queue
    // are bounded. Resume reading as the GUI consumes queued data.
    const int budget = qMin(kMaxOutputPerPump,
                           kMaxQueuedOutput - session_->queuedOutputBytes.load());
    QByteArray incoming;
    char buffer[kMaxOutputPerPump];
    ssize_t readResult = LIBSSH2_ERROR_EAGAIN;
    while (incoming.size() < budget) {
        const auto remaining = static_cast<size_t>(budget - incoming.size());
        readResult = libssh2_channel_read(channel_, buffer, remaining);
        if (readResult <= 0)
            break;
        incoming.append(buffer, static_cast<int>(readResult));
    }
    if (!incoming.isEmpty()) {
        session_->queuedOutputBytes.fetch_add(static_cast<int>(incoming.size()));
        emit dataReceived(incoming);
    }
    if (readResult <= 0 && readResult != LIBSSH2_ERROR_EAGAIN) {
        if (libssh2_channel_eof(channel_)) {
            const int status = libssh2_channel_get_exit_status(channel_);
            if (status < 0)
                finish(255, false, QStringLiteral("SSH 会话已断开"));
            else
                finish(status, true, QStringLiteral("SSH 会话已结束（退出码 %1）").arg(status));
            return;
        }
        if (readResult < 0) {
            finish(255, false, sessionError(finalSession_, QStringLiteral("读取 SSH 会话失败")));
            return;
        }
    }

    qint64 wroteBytes = 0;
    while (!writeBuffer_.isEmpty()) {
        const ssize_t n = libssh2_channel_write(channel_, writeBuffer_.constData(),
                                                static_cast<size_t>(writeBuffer_.size()));
        if (n > 0) {
            writeBuffer_.remove(0, static_cast<int>(n));
            wroteBytes += n;
            session_->queuedInputBytes.store(writeBuffer_.size());
            continue;
        }
        if (n == LIBSSH2_ERROR_EAGAIN)
            break;
        finish(255, false, sessionError(finalSession_, QStringLiteral("向 SSH 会话写入数据失败")));
        return;
    }
    if (wroteBytes > 0)
        emit inputBufferChanged(writeBuffer_.size(), 0);

    if (keepAlive_ && keepAliveTimer_.elapsed() >= 15000) {
        int secondsToNext = kKeepAliveIntervalSeconds;
        const int rc = libssh2_keepalive_send(finalSession_, &secondsToNext);
        keepAliveTimer_.restart();
        if (rc < 0 && rc != LIBSSH2_ERROR_EAGAIN) {
            // A later socket error will surface through channel_read; avoid
            // tearing down on a transient keepalive EAGAIN.
        }
    }
}

void BuiltinSshWorker::finish(int exitCode, bool normalExit, const QString &message)
{
    if (finished_)
        return;
    finished_ = true;
    if (ioTimer_) {
        ioTimer_->stop();
        ioTimer_ = nullptr;
    }
    cleanupChain();
    emit finished(exitCode, normalExit, message);
    // Queue the quit: finish() may run from the thread's startup handler
    // before its event loop exists, where a direct quit() would be lost.
    QTimer::singleShot(0, this, []() { QThread::currentThread()->quit(); });
}

void BuiltinSshWorker::cleanupChain()
{
    if (ioTimer_) {
        ioTimer_->stop();
        ioTimer_ = nullptr;
    }
    cleanupTunnel();
    if (channel_) {
        if (finalSession_)
            libssh2_session_set_blocking(finalSession_, 1);
        libssh2_channel_free(channel_);
        channel_ = nullptr;
    }
    if (sftp_) {
        libssh2_session_set_blocking(finalSession_, 1);
        libssh2_sftp_shutdown(sftp_);
        sftp_ = nullptr;
    }
    if (finalSession_) {
        LIBSSH2_SESSION *session = finalSession_;
        finalSession_ = nullptr;
        for (Node &node : nodes_) {
            if (node.session == session)
                node.session = nullptr;
        }
        libssh2_session_set_blocking(session, 1);
        libssh2_session_disconnect_ex(session, SSH_DISCONNECT_BY_APPLICATION, "zerminal closing", "");
        libssh2_session_free(session);
    }
    for (auto it = relays_.rbegin(); it != relays_.rend(); ++it) {
        Relay *relay = it->get();
        relay->stop();
        if (relay->channel()) {
            libssh2_session_set_blocking(relay->session(), 1);
            libssh2_channel_free(relay->channel());
        }
    }
    relays_.clear();
    for (auto it = nodes_.rbegin(); it != nodes_.rend(); ++it) {
        if (it->session) {
            libssh2_session_set_blocking(it->session, 1);
            if (it->authenticated) {
                libssh2_session_disconnect_ex(it->session, SSH_DISCONNECT_BY_APPLICATION,
                                              "zerminal closing", "");
            }
            libssh2_session_free(it->session);
            it->session = nullptr;
        }
        if (it->fd >= 0) {
            session_->closeSocket(it->fd);
            it->fd = -1;
        }
    }
    nodes_.clear();
    finalFd_ = -1;
    cleanseByteArray(&writeBuffer_);
    if (session_)
        session_->queuedInputBytes.store(0);
}

} // namespace zerminal

#include "BuiltinSshBackend.moc"
