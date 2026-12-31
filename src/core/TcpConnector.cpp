#include "core/TcpConnector.h"

#include "core/DnsResolver.h"

#include <QElapsedTimer>

#include <cerrno>

#include <vector>
#include <QCoreApplication>

namespace zetty {

SocketHandle connectTcpSocket(const QString &host, int port, int timeoutMs,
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
        return invalidSocket;
    }

    QString lastError;
    for (const ResolvedAddress &address : addresses) {
        if (cancel.load())
            break;
        const int remaining = qMax(200, static_cast<int>(budgetMs - elapsed.elapsed()));
        UniqueSocket fd(createSocket(address.family, address.socktype, address.protocol));
        if (!fd.isValid()) {
            lastError = socketErrorText();
            continue;
        }
        if (!setNonBlocking(fd.get(), true)) {
            lastError = socketErrorText();
            continue;
        }
        const int rc = ::connect(
            fd.get(),
            reinterpret_cast<const struct sockaddr *>(&address.address),
            address.length);
        if (rc != 0 && !socketConnecting()) {
            lastError = socketErrorText();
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
                const int pr = pollSockets(&pfd, 1, qMin(left, 100));
                if (pr > 0) {
                    ready = true;
                    break;
                }
                if (pr < 0 && !socketInterrupted()) {
                    lastError = socketErrorText();
                    break;
                }
            }
            if (!ready) {
                if (lastError.isEmpty()) {
                    lastError = cancel.load()
                        ? QCoreApplication::translate("zetty", "连接已取消")
                        : QCoreApplication::translate("zetty", "连接超时（%1 秒）")
                              .arg(qMax(1, (budgetMs + 999) / 1000));
                }
                continue;
            }
            int soError = 0;
            SocketLength soLen = sizeof(soError);
            if (::getsockopt(fd.get(), SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&soError), &soLen) != 0
                || soError != 0) {
                lastError = socketErrorText(soError != 0 ? soError : socketError());
                continue;
            }
        }
        if (!setNonBlocking(fd.get(), false)) {
            lastError = socketErrorText();
            continue;
        }
        int one = 1;
        ::setsockopt(fd.get(), IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&one), sizeof(one));
        ::setsockopt(fd.get(), SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<const char *>(&one), sizeof(one));
        return fd.release();
    }

    if (error) {
        if (cancel.load())
            *error = QCoreApplication::translate("zetty", "连接已取消");
        else if (!lastError.isEmpty())
            *error = lastError;
        else
            *error = QCoreApplication::translate("zetty", "无法建立 TCP 连接");
    }
    return invalidSocket;
}

} // namespace zetty
