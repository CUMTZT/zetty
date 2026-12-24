#include "core/BuiltinSshInternal.h"

#include "core/ByteQueue.h"
#include "core/PosixError.h"

#include <cerrno>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace zerminal {
namespace builtin_ssh {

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

    ByteQueue toClient;
    ByteQueue toChannel;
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
            const ssize_t n = ::send(clientFd_, toClient.contiguousData(),
                                     static_cast<size_t>(toClient.contiguousSize()),
                                     kSendFlags);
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
            const ssize_t n = libssh2_channel_write(
                channel_, toChannel.contiguousData(),
                static_cast<size_t>(toChannel.contiguousSize()));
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
} // namespace zerminal
