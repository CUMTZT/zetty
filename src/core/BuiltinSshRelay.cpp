#include "core/BuiltinSshInternal.h"

#include "core/ByteQueue.h"

#include <cerrno>
#include <QCoreApplication>

namespace zetty {
namespace builtin_ssh {

Relay::Relay(LIBSSH2_SESSION *session, LIBSSH2_CHANNEL *channel, SocketHandle sessionFd)
    : session_(session)
    , channel_(channel)
    , sessionFd_(sessionFd)
{
}

Relay::~Relay()
{
    stop();
    if (peerFd_ != invalidSocket) {
        closeNativeSocket(peerFd_);
        peerFd_ = invalidSocket;
    }
}

bool Relay::start(QString *error)
{
    SocketHandle fds[2] = {invalidSocket, invalidSocket};
    if (!createSocketPair(fds)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法创建跳板转发套接字：%1")
                         .arg(socketErrorText());
        return false;
    }
    for (const SocketHandle fd : fds) {
        if (!setNonBlocking(fd, true)) {
            if (error)
                *error = QCoreApplication::translate("zetty", "无法配置跳板转发套接字：%1")
                             .arg(socketErrorText());
            closeNativeSocket(fds[0]);
            closeNativeSocket(fds[1]);
            return false;
        }
    }
    clientFd_ = fds[0];
    peerFd_ = fds[1];
    try {
        thread_ = std::thread([this]() { run(); });
    } catch (const std::exception &) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法启动跳板转发线程");
        closeNativeSocket(clientFd_);
        closeNativeSocket(peerFd_);
        clientFd_ = invalidSocket;
        peerFd_ = invalidSocket;
        return false;
    }
    return true;
}

SocketHandle Relay::takePeerFd()
{
    const SocketHandle fd = peerFd_;
    peerFd_ = invalidSocket;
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
    if (clientFd_ == invalidSocket)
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
                const auto n = libssh2_channel_read(channel_, buffer, sizeof(buffer));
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
            const auto n = ::send(clientFd_, toClient.contiguousData(),
                                     static_cast<size_t>(toClient.contiguousSize()),
                                     kSendFlags);
            if (n > 0) {
                toClient.consume(static_cast<int>(n));
                continue;
            }
            if (n < 0 && socketInterrupted())
                continue;
            if (n < 0 && (socketWouldBlock()))
                break;
            fatal = true;
            break;
        }
        if (remoteReadClosed && toClient.isEmpty() && !clientWriteClosed) {
            ::shutdown(clientFd_, shutdownWrite);
            clientWriteClosed = true;
        }

        // Local client -> buffer.
        if (!clientReadClosed && toChannel.size() < static_cast<int>(kMaxRelayBuffer)) {
            char buffer[32768];
            for (;;) {
                const auto n = ::recv(clientFd_, buffer, sizeof(buffer), 0);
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
                if (socketInterrupted())
                    continue;
                if (socketWouldBlock())
                    break;
                clientReadClosed = true;
                break;
            }
        }

        // Write buffered bytes into the remote channel.
        while (!toChannel.isEmpty()) {
            const auto n = libssh2_channel_write(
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
        const int pr = pollSockets(fds, 2, 60);
        if (pr < 0 && !socketInterrupted())
            break;
    }

    closeNativeSocket(clientFd_);
    clientFd_ = invalidSocket;
}

} // namespace builtin_ssh
} // namespace zetty
