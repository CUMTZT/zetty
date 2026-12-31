#pragma once

#include "core/UnixFd.h"
#include <QString>
#include <system_error>

#ifdef Q_OS_WIN
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace zetty {

#ifdef Q_OS_WIN
// SOCKET is pointer-sized, even though the Win32 API uses int for byte counts.
using SocketHandle = SOCKET;
using SocketLength = int;
constexpr SocketHandle invalidSocket = INVALID_SOCKET;
constexpr int shutdownBoth = SD_BOTH;
constexpr int shutdownWrite = SD_SEND;
constexpr int socketAddressInUse = WSAEADDRINUSE;
constexpr int socketAccessDenied = WSAEACCES;
// SO_REUSEADDR on Windows would allow another process to take over the port.
constexpr int listenerOption = SO_EXCLUSIVEADDRUSE;

inline int socketError() { return WSAGetLastError(); }
inline bool socketInterrupted() { return socketError() == WSAEINTR; }
inline bool socketWouldBlock() { return socketError() == WSAEWOULDBLOCK; }
inline bool socketConnecting() { return socketWouldBlock() || socketError() == WSAEINPROGRESS; }
inline void closeNativeSocket(SocketHandle fd) { ::closesocket(fd); }
inline int pollSockets(pollfd *fds, size_t count, int timeout)
{
    return ::WSAPoll(fds, static_cast<ULONG>(count), timeout);
}
inline bool setNonBlocking(SocketHandle fd, bool enabled)
{
    u_long mode = enabled ? 1 : 0;
    return ::ioctlsocket(fd, FIONBIO, &mode) == 0;
}
inline SocketHandle createSocket(int family, int type, int protocol)
{
    return ::WSASocketW(family, type, protocol, nullptr, 0,
                        WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
}
inline SocketHandle acceptSocket(SocketHandle listener)
{
    return ::accept(listener, nullptr, nullptr);
}
#else
using SocketHandle = int;
using SocketLength = socklen_t;
constexpr SocketHandle invalidSocket = -1;
constexpr int shutdownBoth = SHUT_RDWR;
constexpr int shutdownWrite = SHUT_WR;
constexpr int socketAddressInUse = EADDRINUSE;
constexpr int socketAccessDenied = EACCES;
constexpr int listenerOption = SO_REUSEADDR;

inline int socketError() { return errno; }
inline bool socketInterrupted() { return errno == EINTR; }
inline bool socketWouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK; }
inline bool socketConnecting() { return errno == EINPROGRESS; }
inline void closeNativeSocket(SocketHandle fd) { ::close(fd); }
inline int pollSockets(pollfd *fds, size_t count, int timeout)
{
    return ::poll(fds, static_cast<nfds_t>(count), timeout);
}

inline bool setNonBlocking(SocketHandle fd, bool enabled)
{
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0)
        return false;
    const int wanted = enabled ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
    return ::fcntl(fd, F_SETFL, wanted) == 0;
}

#ifdef Q_OS_MACOS
inline int configureSocket(int fd)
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

inline SocketHandle createSocket(int family, int type, int protocol)
{
#ifdef Q_OS_MACOS
    std::lock_guard<std::mutex> guard(socketForkMutex);
    return configureSocket(::socket(family, type, protocol));
#else
    return ::socket(family, type | SOCK_CLOEXEC, protocol);
#endif
}

inline SocketHandle acceptSocket(SocketHandle listener)
{
#ifdef Q_OS_MACOS
    // Never hold socketForkMutex across a blocking accept(); another thread
    // calling createSocket() or spawning a PTY would deadlock.
    const int fd = ::accept(listener, nullptr, nullptr);
    if (fd < 0)
        return -1;
    std::lock_guard<std::mutex> guard(socketForkMutex);
    return configureSocket(fd);
#else
    return ::accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
#endif
}
#endif

class UniqueSocket {
public:
    explicit UniqueSocket(SocketHandle fd = invalidSocket) noexcept : fd_(fd) {}
    ~UniqueSocket() { reset(); }
    UniqueSocket(const UniqueSocket &) = delete;
    UniqueSocket &operator=(const UniqueSocket &) = delete;
    SocketHandle get() const noexcept { return fd_; }
    bool isValid() const noexcept { return fd_ != invalidSocket; }
    SocketHandle release() noexcept { return std::exchange(fd_, invalidSocket); }
    void reset(SocketHandle fd = invalidSocket) noexcept
    {
        if (isValid())
            closeNativeSocket(fd_);
        fd_ = fd;
    }

private:
    SocketHandle fd_;
};

inline bool ensureSocketRuntime()
{
#ifdef Q_OS_WIN
    // The command-line proxy bridge can run without a Qt network application.
    struct Runtime {
        WSADATA data{};
        bool ready = WSAStartup(MAKEWORD(2, 2), &data) == 0;
        ~Runtime() { if (ready) WSACleanup(); }
    };
    static Runtime runtime;
    return runtime.ready;
#else
    return true;
#endif
}

inline QString socketErrorText(int code = socketError())
{
    return QString::fromLocal8Bit(std::system_category().message(code).c_str());
}

inline QString addressErrorText(int code)
{
#ifdef Q_OS_WIN
    return socketErrorText(code);
#else
    return QString::fromLocal8Bit(gai_strerror(code));
#endif
}

} // namespace zetty
