#include "core/ProxyBridge.h"

#include "core/ByteQueue.h"
#include "core/Models.h"
#include "core/PosixError.h"
#include "core/ProxyClient.h"
#include "core/SecureMemory.h"
#include "core/SshValidation.h"
#include "core/TcpConnector.h"
#include "core/TempConfigFile.h"
#include "core/UnixFd.h"

#include <QByteArray>
#include <QDir>
#include <QString>
#include <QTemporaryFile>

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace zerminal {

namespace {

constexpr size_t kBridgeQueueLimit = 64 * 1024;
constexpr size_t kBridgeChunkBytes = 16 * 1024;
constexpr qint64 kMaxAuthFileBytes = 4096;

volatile sig_atomic_t gBridgeStop = 0;

void handleBridgeSignal(int)
{
    gBridgeStop = 1;
}

void writeStderr(const QString &message)
{
    const QByteArray bytes = QByteArray("zerminal --proxy-bridge: ")
        + message.toUtf8() + '\n';
    const char *p = bytes.constData();
    size_t remaining = static_cast<size_t>(bytes.size());
    while (remaining > 0) {
        const ssize_t rc = ::write(STDERR_FILENO, p, remaining);
        if (rc > 0) {
            p += rc;
            remaining -= static_cast<size_t>(rc);
            continue;
        }
        if (rc < 0 && errno == EINTR)
            continue;
        break;
    }
}

bool readAndUnlinkAuthFile(const QByteArray &pathBytes, SecretBuffer *password,
                           QString *error)
{
    if (!password)
        return false;
    password->clear();
    if (pathBytes.isEmpty())
        return true;

    const auto cleanup = [&pathBytes]() { ::unlink(pathBytes.constData()); };
    int openFlags = O_RDONLY;
#ifdef O_NOFOLLOW
    openFlags |= O_NOFOLLOW;
#endif
#ifdef O_CLOEXEC
    openFlags |= O_CLOEXEC;
#endif
    UniqueFd fd(::open(pathBytes.constData(), openFlags));
    if (!fd.isValid()) {
        if (error) {
            *error = QStringLiteral("无法打开代理凭据文件：%1")
                         .arg(posixErrorString(errno));
        }
        cleanup();
        return false;
    }

    struct stat info;
    if (::fstat(fd.get(), &info) != 0) {
        if (error)
            *error = QStringLiteral("无法检查代理凭据文件状态");
        cleanup();
        return false;
    }
    if (!S_ISREG(info.st_mode) || info.st_uid != ::geteuid()
        || (info.st_mode & 0077) != 0) {
        if (error) {
            *error = QStringLiteral("代理凭据文件权限或属主不安全");
        }
        cleanup();
        return false;
    }
    if (info.st_size < 0 || info.st_size > kMaxAuthFileBytes) {
        if (error)
            *error = QStringLiteral("代理凭据文件大小超出限制");
        cleanup();
        return false;
    }

    QByteArray raw;
    ByteArrayCleanser cleanser(&raw);
    raw.reserve(static_cast<int>(info.st_size));
    char buf[512];
    while (true) {
        const ssize_t rc = ::read(fd.get(), buf, sizeof(buf));
        if (rc > 0) {
            if (raw.size() + rc > kMaxAuthFileBytes) {
                if (error)
                    *error = QStringLiteral("代理凭据文件大小超出限制");
                cleanup();
                return false;
            }
            raw.append(buf, static_cast<int>(rc));
            continue;
        }
        if (rc == 0)
            break;
        if (errno == EINTR)
            continue;
        if (error) {
            *error = QStringLiteral("读取代理凭据文件失败：%1")
                         .arg(posixErrorString(errno));
        }
        cleanup();
        return false;
    }
    OPENSSL_cleanse(buf, sizeof(buf));
    cleanup();
    password->assign(raw.constData(), raw.size());
    return true;
}

} // namespace

bool isProxyBridgeInvocation(int argc, char **argv)
{
    for (int i = 1; i < argc; ++i) {
        if (argv[i] && std::strcmp(argv[i], "--proxy-bridge") == 0)
            return true;
    }
    return false;
}

std::shared_ptr<QFile> materializeProxyAuthFile(const SecretBuffer &password,
                                                QString *pathOut,
                                                QString *error)
{
    if (pathOut)
        pathOut->clear();
    if (error)
        error->clear();

    const QString tmpl = QDir::temp().filePath(QStringLiteral("zerminal-proxy-auth-XXXXXX"));
    auto file = std::make_shared<QTemporaryFile>(tmpl);
    file->setAutoRemove(true);
    if (!file->open()) {
        if (error) {
            *error = QStringLiteral("无法创建代理凭据临时文件：%1")
                         .arg(file->errorString());
        }
        return {};
    }
    if (!file->setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
        if (error) {
            *error = QStringLiteral("无法设置代理凭据临时文件权限：%1")
                         .arg(file->errorString());
        }
        return {};
    }
    if (password.size() > 0) {
        const qint64 written = file->write(password.constData(), password.size());
        if (written != password.size()) {
            if (error) {
                *error = QStringLiteral("无法写入代理凭据临时文件：%1")
                             .arg(file->errorString());
            }
            return {};
        }
    }
    if (!file->flush()) {
        if (error) {
            *error = QStringLiteral("无法刷新代理凭据临时文件：%1")
                         .arg(file->errorString());
        }
        return {};
    }
    const QString path = file->fileName();
    file->close();
    if (pathOut)
        *pathOut = path;
    return file;
}

int runProxyBridge(int argc, char **argv)
{
    gBridgeStop = 0;
    std::signal(SIGPIPE, SIG_IGN);
    std::signal(SIGTERM, handleBridgeSignal);
    std::signal(SIGINT, handleBridgeSignal);

    ProxyConnectRequest req;
    QByteArray authFileBytes;
    req.timeoutMs = 15000;

    auto requireValue = [&](int *index, const char *flag, QByteArray *out) -> bool {
        if (*index + 1 >= argc || !argv[*index + 1]) {
            writeStderr(QStringLiteral("参数 %1 缺少值").arg(QString::fromUtf8(flag)));
            return false;
        }
        *out = QByteArray(argv[++(*index)]);
        return true;
    };

    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (!arg || std::strcmp(arg, "--proxy-bridge") == 0)
            continue;
        QByteArray val;
        if (std::strcmp(arg, "--type") == 0) {
            if (!requireValue(&i, arg, &val))
                return 2;
            req.config.type = proxyTypeFromString(QString::fromUtf8(val));
        } else if (std::strcmp(arg, "--proxy-host") == 0) {
            if (!requireValue(&i, arg, &val))
                return 2;
            req.config.host = QString::fromUtf8(val);
        } else if (std::strcmp(arg, "--proxy-port") == 0) {
            if (!requireValue(&i, arg, &val))
                return 2;
            bool ok = false;
            req.config.port = val.toInt(&ok);
            if (!ok || !isValidSshPort(req.config.port)) {
                writeStderr(QStringLiteral("代理端口无效"));
                return 2;
            }
        } else if (std::strcmp(arg, "--target-host") == 0) {
            if (!requireValue(&i, arg, &val))
                return 2;
            req.targetHost = QString::fromUtf8(val);
        } else if (std::strcmp(arg, "--target-port") == 0) {
            if (!requireValue(&i, arg, &val))
                return 2;
            bool ok = false;
            req.targetPort = val.toInt(&ok);
            if (!ok || !isValidSshPort(req.targetPort)) {
                writeStderr(QStringLiteral("目标端口无效"));
                return 2;
            }
        } else if (std::strcmp(arg, "--proxy-user") == 0) {
            if (!requireValue(&i, arg, &val))
                return 2;
            req.config.authEnabled = true;
            req.config.username = QString::fromUtf8(val);
        } else if (std::strcmp(arg, "--auth-file") == 0) {
            if (!requireValue(&i, arg, &val))
                return 2;
            authFileBytes = val;
        } else if (std::strcmp(arg, "--timeout") == 0) {
            if (!requireValue(&i, arg, &val))
                return 2;
            bool ok = false;
            const int seconds = val.toInt(&ok);
            if (!ok || seconds < 1 || seconds > 120) {
                writeStderr(QStringLiteral("超时时间无效"));
                return 2;
            }
            req.timeoutMs = seconds * 1000;
        } else {
            writeStderr(QStringLiteral("未知参数：%1").arg(QString::fromUtf8(arg)));
            return 2;
        }
    }

    if (!authFileBytes.isEmpty()) {
        req.config.authEnabled = true;
        QString authError;
        if (!readAndUnlinkAuthFile(authFileBytes, &req.password, &authError)) {
            writeStderr(authError);
            return 1;
        }
    }

    std::atomic<bool> cancel{false};
    ProxyConnectResult connected = connectViaProxy(req, cancel);
    req.password.clear();
    if (connected.fd < 0) {
        writeStderr(connected.error);
        return 1;
    }

    UniqueFd proxyFd(connected.fd);
    if (!setSocketNonBlocking(proxyFd.get(), true)
        || !setSocketNonBlocking(STDIN_FILENO, true)
        || !setSocketNonBlocking(STDOUT_FILENO, true)) {
        writeStderr(QStringLiteral("无法设置非阻塞 I/O：%1").arg(posixErrorString(errno)));
        return 1;
    }

    ByteQueue toProxy;
    ByteQueue toStdout;
    bool stdinEof = false;
    bool proxyWriteShutdown = false;
    bool proxyEof = false;
    char buf[kBridgeChunkBytes];

    while (!gBridgeStop) {
        if (stdinEof && toProxy.isEmpty() && !proxyWriteShutdown) {
            ::shutdown(proxyFd.get(), SHUT_WR);
            proxyWriteShutdown = true;
        }
        if (proxyEof && toStdout.isEmpty())
            return 0;

        struct pollfd fds[3];
        fds[0].fd = STDIN_FILENO;
        fds[0].events = (!stdinEof && static_cast<size_t>(toProxy.size()) < kBridgeQueueLimit)
            ? POLLIN : 0;
        fds[0].revents = 0;

        fds[1].fd = STDOUT_FILENO;
        fds[1].events = !toStdout.isEmpty() ? POLLOUT : 0;
        fds[1].revents = 0;

        short proxyEvents = 0;
        if (!proxyEof && static_cast<size_t>(toStdout.size()) < kBridgeQueueLimit)
            proxyEvents |= POLLIN;
        if (!toProxy.isEmpty())
            proxyEvents |= POLLOUT;
        fds[2].fd = proxyFd.get();
        fds[2].events = proxyEvents;
        fds[2].revents = 0;

        const int pr = ::poll(fds, 3, 250);
        if (pr < 0) {
            if (errno == EINTR)
                continue;
            writeStderr(posixErrorString(errno));
            return 1;
        }

        if (!stdinEof && static_cast<size_t>(toProxy.size()) < kBridgeQueueLimit
            && (fds[0].revents & (POLLIN | POLLHUP | POLLERR))) {
            const ssize_t rc = ::read(STDIN_FILENO, buf, sizeof(buf));
            if (rc > 0) {
                toProxy.append(buf, static_cast<int>(rc));
            } else if (rc == 0) {
                stdinEof = true;
            } else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
                stdinEof = true;
            }
        }

        if (!toProxy.isEmpty() && (fds[2].revents & (POLLOUT | POLLERR | POLLHUP))) {
            const ssize_t rc = ::send(proxyFd.get(), toProxy.contiguousData(),
                                      static_cast<size_t>(toProxy.contiguousSize()),
                                      kSocketSendFlags);
            if (rc > 0) {
                toProxy.consume(static_cast<int>(rc));
            } else if (rc < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
                return 1;
            }
        }

        if (!proxyEof && static_cast<size_t>(toStdout.size()) < kBridgeQueueLimit
            && (fds[2].revents & (POLLIN | POLLHUP | POLLERR))) {
            const ssize_t rc = ::recv(proxyFd.get(), buf, sizeof(buf), 0);
            if (rc > 0) {
                toStdout.append(buf, static_cast<int>(rc));
            } else if (rc == 0) {
                proxyEof = true;
            } else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
                proxyEof = true;
            }
        }

        if (!toStdout.isEmpty() && (fds[1].revents & (POLLOUT | POLLERR | POLLHUP))) {
            const ssize_t rc = ::write(STDOUT_FILENO, toStdout.contiguousData(),
                                       static_cast<size_t>(toStdout.contiguousSize()));
            if (rc > 0) {
                toStdout.consume(static_cast<int>(rc));
            } else if (rc < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
                return 1;
            }
        }
    }
    return 0;
}

} // namespace zerminal
