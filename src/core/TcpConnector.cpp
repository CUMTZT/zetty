#include "core/TcpConnector.h"

#include "core/DnsResolver.h"
#include "core/PosixError.h"
#include "core/UnixFd.h"

#include <QElapsedTimer>

#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <vector>

namespace zerminal {

namespace {

#ifdef Q_OS_MACOS
int configureMacSocket(int fd)
{
    if (fd < 0)
        return -1;
    const int flags = ::fcntl(fd, F_GETFD);
    const int one = 1;
    if (flags >= 0 && ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == 0
        && ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)) == 0) {
        return fd;
    }
    const int saved = errno;
    ::close(fd);
    errno = saved;
    return -1;
}
#endif

} // namespace

bool setSocketNonBlocking(int fd, bool enabled)
{
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0)
        return false;
    const int wanted = enabled ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
    return ::fcntl(fd, F_SETFL, wanted) == 0;
}

int createCloexecSocket(int family, int type, int protocol)
{
#ifdef Q_OS_MACOS
    return configureMacSocket(::socket(family, type, protocol));
#else
#ifdef SOCK_CLOEXEC
    return ::socket(family, type | SOCK_CLOEXEC, protocol);
#else
    const int fd = ::socket(family, type, protocol);
    if (fd < 0)
        return -1;
    const int flags = ::fcntl(fd, F_GETFD);
    if (flags < 0 || ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC) != 0) {
        const int saved = errno;
        ::close(fd);
        errno = saved;
        return -1;
    }
    return fd;
#endif
#endif
}

int connectTcpSocket(const QString &host, int port, int timeoutMs,
                     const std::atomic<bool> &cancel, QString *error,
                     bool *resolveFailed)
{
    if (error)
        error->clear();
    if (resolveFailed)
        *resolveFailed = false;

    const int budgetMs = timeoutMs > 0 ? timeoutMs : 15000;
    QElapsedTimer elapsed;
    elapsed.start();
    std::vector<ResolvedAddress> addresses;
    QString resolveError;
    if (!resolveHostAddresses(host, port, budgetMs, cancel,
                              &addresses, &resolveError)) {
        if (error)
            *error = resolveError;
        if (resolveFailed)
            *resolveFailed = !cancel.load();
        return -1;
    }

    QString lastError;
    for (const ResolvedAddress &address : addresses) {
        if (cancel.load())
            break;
        const int remaining = qMax(200, static_cast<int>(budgetMs - elapsed.elapsed()));
        UniqueFd fd(createCloexecSocket(address.family, address.socktype, address.protocol));
        if (!fd.isValid()) {
            lastError = posixErrorString(errno);
            continue;
        }
        if (!setSocketNonBlocking(fd.get(), true)) {
            lastError = posixErrorString(errno);
            continue;
        }
        const int rc = ::connect(
            fd.get(),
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
                if (pr < 0 && errno != EINTR) {
                    lastError = posixErrorString(errno);
                    break;
                }
            }
            if (!ready) {
                if (lastError.isEmpty()) {
                    lastError = cancel.load()
                        ? QStringLiteral("连接已取消")
                        : QStringLiteral("连接超时（%1 秒）")
                              .arg(qMax(1, (budgetMs + 999) / 1000));
                }
                continue;
            }
            int soError = 0;
            socklen_t soLen = sizeof(soError);
            if (::getsockopt(fd.get(), SOL_SOCKET, SO_ERROR, &soError, &soLen) != 0
                || soError != 0) {
                lastError = posixErrorString(soError != 0 ? soError : errno);
                continue;
            }
        }
        if (!setSocketNonBlocking(fd.get(), false)) {
            lastError = posixErrorString(errno);
            continue;
        }
        int one = 1;
        ::setsockopt(fd.get(), IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        ::setsockopt(fd.get(), SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
        return fd.release();
    }

    if (error) {
        if (cancel.load())
            *error = QStringLiteral("连接已取消");
        else if (!lastError.isEmpty())
            *error = lastError;
        else
            *error = QStringLiteral("无法建立 TCP 连接");
    }
    return -1;
}

} // namespace zerminal
