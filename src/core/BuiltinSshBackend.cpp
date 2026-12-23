#include "core/BuiltinSshBackend.h"
#include "core/BuiltinSshInternal.h"

#include "Version.h"
#include "core/ConfigStore.h"
#include "core/Libssh2RaII.h"
#include "core/Logging.h"
#include "core/PosixError.h"
#include "core/SecureMemory.h"
#include "core/UnixFd.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QPointer>
#include <QSocketNotifier>
#include <QThread>
#include <QTimer>

#include <openssl/evp.h>

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace zerminal {

bool BuiltinSshSession::cancel()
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

bool BuiltinSshSession::watchSocket(int fd)
{
    std::lock_guard<std::mutex> lock(mutex);
    if (cancelled.load())
        return false;
    sockets.insert(fd);
    return true;
}

void BuiltinSshSession::closeSocket(int fd)
{
    std::lock_guard<std::mutex> lock(mutex);
    sockets.erase(fd);
    ::close(fd);
}

void BuiltinSshSession::answerPrompt(SshPromptResponse answer)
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

namespace {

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

} // namespace

namespace builtin_ssh {

void ensureLibssh2()
{
    static std::once_flag once;
    std::call_once(once, []() { libssh2_init(0); });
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

bool createSocketPair(int fds[2])
{
    if (!fds)
        return false;
    fds[0] = -1;
    fds[1] = -1;
#ifdef Q_OS_MACOS
    std::lock_guard<std::mutex> guard(socketForkMutex);
    int pair[2] = {-1, -1};
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0)
        return false;
    const int first = configureSocket(pair[0]);
    if (first < 0) {
        const int saved = errno;
        if (pair[1] >= 0)
            ::close(pair[1]);
        errno = saved;
        return false;
    }
    const int second = configureSocket(pair[1]);
    if (second < 0) {
        const int saved = errno;
        ::close(first);
        errno = saved;
        return false;
    }
    fds[0] = first;
    fds[1] = second;
    return true;
#else
#ifdef SOCK_CLOEXEC
    return ::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0;
#else
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0)
        return false;
    for (int i = 0; i < 2; ++i) {
        if (::fcntl(fds[i], F_SETFD, FD_CLOEXEC) != 0) {
            const int saved = errno;
            ::close(fds[0]);
            ::close(fds[1]);
            fds[0] = -1;
            fds[1] = -1;
            errno = saved;
            return false;
        }
    }
    return true;
#endif
#endif
}

int connectTcp(const QString &host, int port, int timeoutMs,
               const std::atomic<bool> &cancel, QString *error)
{
    if (error)
        error->clear();

    const qint64 deadline = timeoutMs > 0 ? timeoutMs : 15000;
    QElapsedTimer elapsed;
    elapsed.start();
    std::vector<ResolvedAddress> addresses;
    QString resolveError;
    if (!resolveHostAddresses(host, port, static_cast<int>(deadline), cancel,
                              &addresses, &resolveError)) {
        if (error)
            *error = resolveError;
        return -1;
    }

    QString lastError;
    int connectedFd = -1;
    for (const ResolvedAddress &address : addresses) {
        if (cancel.load())
            break;
        const int remaining = qMax(200, static_cast<int>(deadline - elapsed.elapsed()));
        UniqueFd fd(createSocket(address.family, address.socktype, address.protocol));
        if (!fd.isValid()) {
            lastError = posixErrorString(errno);
            continue;
        }
        setNonBlocking(fd.get(), true);
        int rc = ::connect(fd.get(),
                           reinterpret_cast<const struct sockaddr *>(&address.address),
                           address.length);
        if (rc != 0 && errno != EINPROGRESS) {
            lastError = posixErrorString(errno);
            continue;
        }
        if (rc != 0) {
            struct pollfd pfd;
            pfd.fd = fd.get();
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
                continue;
            }
            int soError = 0;
            socklen_t soLen = sizeof(soError);
            if (::getsockopt(fd.get(), SOL_SOCKET, SO_ERROR, &soError, &soLen) != 0 || soError != 0) {
                lastError = posixErrorString(soError != 0 ? soError : errno);
                continue;
            }
        }
        // Back to blocking mode for the libssh2 handshake.
        setNonBlocking(fd.get(), false);
        int one = 1;
        ::setsockopt(fd.get(), IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        ::setsockopt(fd.get(), SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
        connectedFd = fd.release();
        break;
    }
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

    struct addrinfo *rawResults = nullptr;
    const int gai =
        ::getaddrinfo(hostBytes.constData(), portBytes.constData(), &hints, &rawResults);
    if (gai != 0) {
        if (error) {
            *error = QStringLiteral("无法解析监听地址 %1：%2")
                         .arg(bindHost, QString::fromLocal8Bit(gai_strerror(gai)));
        }
        return -1;
    }
    AddrInfoPtr results(rawResults);

    int lastError = 0;
    QString lastMessage;
    for (struct addrinfo *ai = results.get(); ai; ai = ai->ai_next) {
        UniqueFd fd(createSocket(ai->ai_family, ai->ai_socktype, ai->ai_protocol));
        if (!fd.isValid()) {
            lastError = errno;
            lastMessage = posixErrorString(errno);
            continue;
        }
        int one = 1;
        ::setsockopt(fd.get(), SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        if (::bind(fd.get(), ai->ai_addr, ai->ai_addrlen) != 0 || ::listen(fd.get(), 16) != 0) {
            lastError = errno;
            lastMessage = posixErrorString(errno);
            continue;
        }
        if (!setNonBlocking(fd.get(), true)) {
            lastError = errno;
            lastMessage = posixErrorString(errno);
            continue;
        }
        return fd.release();
    }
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

Relay::Relay(LIBSSH2_SESSION *session, LIBSSH2_CHANNEL *channel, int sessionFd)
    : session_(session)
    , channel_(channel)
    , sessionFd_(sessionFd)
{
}

Relay::~Relay()
{
    stop();
    if (peerFd_ >= 0) {
        ::close(peerFd_);
        peerFd_ = -1;
    }
}

bool Relay::start(QString *error)
{
    int fds[2] = {-1, -1};
    if (!createSocketPair(fds)) {
        if (error)
            *error = QStringLiteral("无法创建跳板转发套接字：%1")
                         .arg(posixErrorString(errno));
        return false;
    }
    for (const int fd : fds) {
        if (!setNonBlocking(fd, true)) {
            if (error)
                *error = QStringLiteral("无法配置跳板转发套接字：%1")
                             .arg(posixErrorString(errno));
            ::close(fds[0]);
            ::close(fds[1]);
            return false;
        }
    }
    clientFd_ = fds[0];
    peerFd_ = fds[1];
    try {
        thread_ = std::thread([this]() { run(); });
    } catch (const std::exception &) {
        if (error)
            *error = QStringLiteral("无法启动跳板转发线程");
        ::close(clientFd_);
        ::close(peerFd_);
        clientFd_ = -1;
        peerFd_ = -1;
        return false;
    }
    return true;
}

int Relay::takePeerFd()
{
    const int fd = peerFd_;
    peerFd_ = -1;
    return fd;
}

void Relay::stop()
{
    stop_.store(true);
    if (thread_.joinable())
        thread_.join();
}

void Relay::run()
{
    setNonBlocking(sessionFd_, true);
    libssh2_session_set_blocking(session_, 0);
    if (clientFd_ < 0)
        return;

    IoBuffer toClient;
    IoBuffer toChannel;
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
                toClient.consume(static_cast<int>(n));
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
                toChannel.consume(static_cast<int>(n));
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

} // namespace builtin_ssh

using namespace builtin_ssh;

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

QString BuiltinSshWorker::hopVaultKey(int index, CredentialVaultKey::Kind kind) const
{
    const BuiltinSshHop &hop = hopAt(index);
    if (index < plan_.jumps.size())
        return CredentialVaultKey::jump(hop.id, kind);
    return CredentialVaultKey::profile(hop.id, kind);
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
    qRegisterMetaType<SftpRequestId>("SftpRequestId");
    qRegisterMetaType<SftpRequestId>("zerminal::SftpRequestId");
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
    connect(this, &BuiltinSshBackend::outputDrained, worker,
            &BuiltinSshWorker::onOutputDrained, Qt::QueuedConnection);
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
                QPointer<BuiltinSshBackend> self(this);
                if (self && !session->cancelled.load())
                    emit self->dataReceived(data);
                session->queuedOutputBytes.fetch_sub(static_cast<int>(data.size()));
                if (self)
                    emit self->outputDrained();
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

void BuiltinSshBackend::listSftpDirectory(const QString &path, bool resolveSymlinks,
                                          SftpRequestId requestId)
{
    if (acceptsRequests())
        emit listRequested(path, resolveSymlinks, requestId);
}

void BuiltinSshBackend::resolveSftpPath(const QString &path, SftpRequestId requestId)
{
    if (acceptsRequests())
        emit resolveRequested(path, requestId);
}

void BuiltinSshBackend::uploadSftpFile(const QString &localPath, const QString &remotePath,
                                       bool allowOverwrite,
                                       const QString &tempRemotePath, bool resume,
                                       bool keepTempOnFailure, SftpRequestId requestId)
{
    if (acceptsRequests()) {
        emit uploadRequested(localPath, remotePath, allowOverwrite,
                             ++nextSftpTransferId_, tempRemotePath, resume,
                             keepTempOnFailure, requestId);
    }
}

void BuiltinSshBackend::downloadSftpFile(const QString &remotePath, const QString &localPath,
                                         bool allowOverwrite,
                                         const QString &tempLocalPath, bool resume,
                                         bool keepTempOnFailure,
                                         SftpRequestId requestId)
{
    if (acceptsRequests()) {
        emit downloadRequested(remotePath, localPath, allowOverwrite,
                               ++nextSftpTransferId_, tempLocalPath, resume,
                               keepTempOnFailure, requestId);
    }
}

void BuiltinSshBackend::cancelSftpTransfers()
{
    if (session_)
        session_->sftpTransferCancelUpTo.store(nextSftpTransferId_);
}

void BuiltinSshBackend::createSftpDirectory(const QString &path,
                                            SftpRequestId requestId)
{
    if (acceptsRequests())
        emit mkdirRequested(path, requestId);
}

void BuiltinSshBackend::removeSftpFile(const QString &path, SftpRequestId requestId)
{
    if (acceptsRequests())
        emit unlinkRequested(path, requestId);
}

void BuiltinSshBackend::removeSftpDirectory(const QString &path,
                                            SftpRequestId requestId)
{
    if (acceptsRequests())
        emit rmdirRequested(path, requestId);
}

void BuiltinSshBackend::renameSftpPath(const QString &sourcePath,
                                       const QString &destinationPath,
                                       SftpRequestId requestId)
{
    if (acceptsRequests())
        emit renameRequested(sourcePath, destinationPath, requestId);
}

void BuiltinSshBackend::chmodSftpPath(const QString &path, quint32 mode,
                                      SftpRequestId requestId)
{
    if (acceptsRequests())
        emit chmodRequested(path, mode, requestId);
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


bool BuiltinSshWorker::connectNode(int index, int relayFd, QString *error)
{
    const BuiltinSshHop &hop = hopAt(index);
    emitConnectionProgress(index, SshConnectionStage::Tcp, SshConnectionState::Running);
    int fd = -1;
    if (index > 0) {
        fd = relayFd;
        if (fd < 0) {
            const QString message = QStringLiteral("内部错误：缺少跳板转发套接字");
            emitConnectionProgress(index, SshConnectionStage::Tcp,
                                   SshConnectionState::Failed, message);
            if (error)
                *error = QStringLiteral("%1：%2").arg(hopTitle(index), message);
            return false;
        }
        if (!setNonBlocking(fd, false)) {
            const QString message = posixErrorString(errno);
            ::close(fd);
            emitConnectionProgress(index, SshConnectionStage::Tcp,
                                   SshConnectionState::Failed, message);
            if (error)
                *error = QStringLiteral("%1：%2").arg(hopTitle(index), message);
            return false;
        }
    } else {
        QString connectError;
        fd = connectTcp(hop.host, hop.port, plan_.connectTimeout * 1000,
                        session_->cancelled, &connectError);
        if (fd < 0) {
            const SshConnectionStage stage = connectError.contains(QStringLiteral("无法解析"))
                ? SshConnectionStage::Resolve : SshConnectionStage::Tcp;
            emitConnectionProgress(index, stage, SshConnectionState::Failed, connectError);
            if (error)
                *error = QStringLiteral("%1：%2").arg(hopTitle(index), connectError);
            return false;
        }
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
    UniqueFd relayFd;
    for (int index = 0; index < nodeCount(); ++index) {
        if (session_->cancelled.load()) {
            if (error)
                *error = QStringLiteral("连接已取消");
            return false;
        }
        if (!connectNode(index, relayFd.release(), error))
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
            relayFd.reset(relay->takePeerFd());
            if (!relayFd.isValid()) {
                const QString message = QStringLiteral("内部错误：无法创建跳板转发通道");
                emitConnectionProgress(index, SshConnectionStage::Tunnel,
                                       SshConnectionState::Failed, message);
                if (error)
                    *error = message;
                relay.reset();
                libssh2_channel_free(channel);
                return false;
            }
            emitConnectionProgress(index, SshConnectionStage::Tunnel,
                                   SshConnectionState::Succeeded);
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
    if (finalFd_ >= 0) {
        readNotifier_ = new QSocketNotifier(finalFd_, QSocketNotifier::Read, this);
        connect(readNotifier_, &QSocketNotifier::activated, this,
                &BuiltinSshWorker::pump);
        writeNotifier_ = new QSocketNotifier(finalFd_, QSocketNotifier::Write, this);
        writeNotifier_->setEnabled(false);
        connect(writeNotifier_, &QSocketNotifier::activated, this,
                &BuiltinSshWorker::pump);
    }
    ioTimer_ = new QTimer(this);
    ioTimer_->setInterval(kKeepAliveDispatchMs);
    connect(ioTimer_, &QTimer::timeout, this, &BuiltinSshWorker::pump);
    if (keepAlive_)
        ioTimer_->start();
    keepAliveTimer_.start();
    emit connected();
    QTimer::singleShot(0, this, &BuiltinSshWorker::pump);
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


void BuiltinSshWorker::writeData(const QByteArray &data)
{
    if (finished_ || data.isEmpty())
        return;
    const qint64 pending = writeBuffer_.size() - writeBufferOffset_;
    if (pending + data.size() > kMaxInputBufferBytes) {
        emit inputBufferChanged(pending, 0);
        emit writeRejected();
        return;
    }
    writeBuffer_.append(data);
    const qint64 total = pending + data.size();
    session_->queuedInputBytes.store(static_cast<int>(total));
    emit inputBufferChanged(total, data.size());
    pump();
}

void BuiltinSshWorker::resizePty(int cols, int rows)
{
    if (finished_)
        return;
    pendingCols_ = qMax(1, cols);
    pendingRows_ = qMax(1, rows);
    resizePending_ = true;
    pump();
}

void BuiltinSshWorker::onOutputDrained()
{
    if (finished_)
        return;
    pump();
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

    int blockDirections = 0;
    auto noteBlockDirection = [&]() {
        const int directions = libssh2_session_block_directions(finalSession_);
        blockDirections |= directions
            & (LIBSSH2_SESSION_BLOCK_INBOUND | LIBSSH2_SESSION_BLOCK_OUTBOUND);
    };

    if (resizePending_ && plan_.requestPty) {
        const int rc = libssh2_channel_request_pty_size_ex(channel_, pendingCols_,
                                                           pendingRows_, 0, 0);
        if (rc == 0) {
            resizePending_ = false;
        } else if (rc != LIBSSH2_ERROR_EAGAIN) {
            resizePending_ = false;
        } else {
            noteBlockDirection();
        }
    } else if (resizePending_) {
        resizePending_ = false;
    }

    // Both the work in this tick and the data waiting in the GUI queue are
    // bounded. Resume reading as the GUI consumes queued data.
    const int queuedOutput = session_->queuedOutputBytes.load();
    const int budget = qMin(kMaxOutputPerPump, kMaxQueuedOutput - queuedOutput);
    QByteArray incoming;
    char buffer[kMaxOutputPerPump];
    ssize_t readResult = LIBSSH2_ERROR_EAGAIN;
    bool readEagain = false;
    if (budget > 0) {
        while (incoming.size() < budget) {
            const auto remaining = static_cast<size_t>(budget - incoming.size());
            readResult = libssh2_channel_read(channel_, buffer, remaining);
            if (readResult > 0) {
                incoming.append(buffer, static_cast<int>(readResult));
                if (incoming.size() >= budget)
                    break;
                continue;
            }
            if (readResult == LIBSSH2_ERROR_EAGAIN) {
                readEagain = true;
                noteBlockDirection();
            }
            break;
        }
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
    int pendingInput = writeBuffer_.size() - writeBufferOffset_;
    while (pendingInput > 0) {
        const ssize_t n = libssh2_channel_write(
            channel_, writeBuffer_.constData() + writeBufferOffset_,
            static_cast<size_t>(pendingInput));
        if (n > 0) {
            writeBufferOffset_ += static_cast<int>(n);
            pendingInput -= static_cast<int>(n);
            wroteBytes += n;
            session_->queuedInputBytes.store(pendingInput);
            if (pendingInput == 0) {
                writeBuffer_.clear();
                writeBufferOffset_ = 0;
            } else if (writeBufferOffset_ >= 64 * 1024
                       && writeBufferOffset_ * 2 >= writeBuffer_.size()) {
                writeBuffer_.remove(0, writeBufferOffset_);
                writeBufferOffset_ = 0;
            }
            continue;
        }
        if (n == LIBSSH2_ERROR_EAGAIN) {
            noteBlockDirection();
            break;
        }
        finish(255, false, sessionError(finalSession_, QStringLiteral("向 SSH 会话写入数据失败")));
        return;
    }
    if (wroteBytes > 0)
        emit inputBufferChanged(writeBuffer_.size() - writeBufferOffset_, 0);

    if (keepAlive_ && keepAliveTimer_.elapsed() >= 15000) {
        int secondsToNext = kKeepAliveIntervalSeconds;
        const int rc = libssh2_keepalive_send(finalSession_, &secondsToNext);
        keepAliveTimer_.restart();
        if (rc == LIBSSH2_ERROR_EAGAIN)
            noteBlockDirection();
        else if (rc < 0) {
            // A later socket error will surface through channel_read; avoid
            // tearing down on a transient keepalive EAGAIN.
        }
    }

    const bool hasOutputRoom =
        session_->queuedOutputBytes.load() < kMaxQueuedOutput;
    const bool outboundOnly =
        (blockDirections & LIBSSH2_SESSION_BLOCK_OUTBOUND) != 0
        && (blockDirections & LIBSSH2_SESSION_BLOCK_INBOUND) == 0;
    if (readNotifier_)
        readNotifier_->setEnabled(hasOutputRoom && !outboundOnly);
    if (writeNotifier_)
        writeNotifier_->setEnabled((blockDirections & LIBSSH2_SESSION_BLOCK_OUTBOUND) != 0);

    const bool moreBuffered = budget > 0 && incoming.size() >= budget
        && readResult > 0 && readEagain == false;
    if (moreBuffered && hasOutputRoom)
        QTimer::singleShot(0, this, &BuiltinSshWorker::pump);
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
    qCDebug(lcSsh) << "Builtin SSH worker finished: exitCode=" << exitCode
                   << "normalExit=" << normalExit << "message=" << message;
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
    if (readNotifier_) {
        readNotifier_->setEnabled(false);
        readNotifier_->deleteLater();
        readNotifier_ = nullptr;
    }
    if (writeNotifier_) {
        writeNotifier_->setEnabled(false);
        writeNotifier_->deleteLater();
        writeNotifier_ = nullptr;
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
    writeBufferOffset_ = 0;
    if (session_)
        session_->queuedInputBytes.store(0);
}

} // namespace zerminal
