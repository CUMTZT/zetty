#include "core/ProxyBridge.h"
#include <QCoreApplication>
#include "core/PrivateFile.h"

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
#ifdef Q_OS_WIN
#include <windows.h>
#include <aclapi.h>
#include <QFileInfo>
#include <QScopeGuard>
#include <thread>
#else
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace zetty {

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
    const QByteArray bytes = QByteArray("zetty --proxy-bridge: ")
        + message.toUtf8() + '\n';
#ifdef Q_OS_WIN
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_ERROR_HANDLE), bytes.constData(),
              static_cast<DWORD>(bytes.size()), &written, nullptr);
#else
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
#endif
}

bool readAndUnlinkAuthFile(const QByteArray &pathBytes, SecretBuffer *password,
                           QString *error)
{
    if (!password)
        return false;
    password->clear();
    if (pathBytes.isEmpty())
        return true;

#ifdef Q_OS_WIN
    const QString path = QString::fromUtf8(pathBytes);
    const auto fail = [error] {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法安全读取代理凭据文件");
        return false;
    };
    if (!QFileInfo(path).fileName().startsWith(QStringLiteral("zetty-proxy-auth-")))
        return fail();
    HANDLE file = CreateFileW(QDir::toNativeSeparators(path).toStdWString().c_str(),
                              GENERIC_READ | DELETE, 0, nullptr, OPEN_EXISTING,
                              FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return fail();
    const auto close = qScopeGuard([file] { CloseHandle(file); });
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file, &info) || GetFileType(file) != FILE_TYPE_DISK
        || (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
        || info.nNumberOfLinks != 1 || info.nFileSizeHigh || info.nFileSizeLow > kMaxAuthFileBytes)
        return fail();

    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return fail();
    const auto closeToken = qScopeGuard([token] { CloseHandle(token); });
    alignas(TOKEN_USER) BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD size = 0;
    if (!GetTokenInformation(token, TokenUser, user, sizeof(user), &size))
        return fail();
    PSID owner = nullptr;
    PACL acl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (GetSecurityInfo(file, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                        &owner, nullptr, &acl, nullptr, &descriptor) != ERROR_SUCCESS)
        return fail();
    const auto freeDescriptor = qScopeGuard([descriptor] { LocalFree(descriptor); });
    void *entry = nullptr;
    if (!owner || !EqualSid(owner, reinterpret_cast<TOKEN_USER *>(user)->User.Sid)
        || !acl || acl->AceCount != 1 || !GetAce(acl, 0, &entry))
        return fail();
    auto *ace = static_cast<ACCESS_ALLOWED_ACE *>(entry);
    if (ace->Header.AceType != ACCESS_ALLOWED_ACE_TYPE || !EqualSid(owner, &ace->SidStart))
        return fail();

    FILE_DISPOSITION_INFO disposition{TRUE};
    if (!SetFileInformationByHandle(file, FileDispositionInfo, &disposition, sizeof(disposition)))
        return fail();
    QByteArray raw(static_cast<int>(info.nFileSizeLow), Qt::Uninitialized);
    ByteArrayCleanser cleanser(&raw);
    DWORD count = 0;
    if (!ReadFile(file, raw.data(), info.nFileSizeLow, &count, nullptr) || count != info.nFileSizeLow)
        return fail();
#else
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
            *error = QCoreApplication::translate("zetty", "无法打开代理凭据文件：%1")
                         .arg(posixErrorString(errno));
        }
        cleanup();
        return false;
    }

    struct stat info;
    if (::fstat(fd.get(), &info) != 0) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法检查代理凭据文件状态");
        cleanup();
        return false;
    }
    if (!S_ISREG(info.st_mode) || info.st_uid != ::geteuid()
        || (info.st_mode & 0077) != 0) {
        if (error) {
            *error = QCoreApplication::translate("zetty", "代理凭据文件权限或属主不安全");
        }
        cleanup();
        return false;
    }
    if (info.st_size < 0 || info.st_size > kMaxAuthFileBytes) {
        if (error)
            *error = QCoreApplication::translate("zetty", "代理凭据文件大小超出限制");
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
                    *error = QCoreApplication::translate("zetty", "代理凭据文件大小超出限制");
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
            *error = QCoreApplication::translate("zetty", "读取代理凭据文件失败：%1")
                         .arg(posixErrorString(errno));
        }
        cleanup();
        return false;
    }
    OPENSSL_cleanse(buf, sizeof(buf));
    cleanup();
#endif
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

    const QString tmpl = QDir::temp().filePath(QStringLiteral("zetty-proxy-auth-XXXXXX"));
    auto file = std::make_shared<QTemporaryFile>(tmpl);
    file->setAutoRemove(true);
    if (!file->open()) {
        if (error) {
            *error = QCoreApplication::translate("zetty", "无法创建代理凭据临时文件：%1")
                         .arg(file->errorString());
        }
        return {};
    }
    if (!makePrivate(*file)) {
        if (error) {
            *error = QCoreApplication::translate("zetty", "无法设置代理凭据临时文件权限：%1")
                         .arg(file->errorString());
        }
        return {};
    }
    if (password.size() > 0) {
        const qint64 written = file->write(password.constData(), password.size());
        if (written != password.size()) {
            if (error) {
                *error = QCoreApplication::translate("zetty", "无法写入代理凭据临时文件：%1")
                             .arg(file->errorString());
            }
            return {};
        }
    }
    if (!file->flush()) {
        if (error) {
            *error = QCoreApplication::translate("zetty", "无法刷新代理凭据临时文件：%1")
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
#ifndef Q_OS_WIN
    std::signal(SIGPIPE, SIG_IGN);
#endif
    std::signal(SIGTERM, handleBridgeSignal);
    std::signal(SIGINT, handleBridgeSignal);

    ProxyConnectRequest req;
    QByteArray authFileBytes;
    req.timeoutMs = 15000;

    auto requireValue = [&](int *index, const char *flag, QByteArray *out) -> bool {
        if (*index + 1 >= argc || !argv[*index + 1]) {
            writeStderr(QCoreApplication::translate("zetty", "参数 %1 缺少值").arg(QString::fromUtf8(flag)));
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
                writeStderr(QCoreApplication::translate("zetty", "代理端口无效"));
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
                writeStderr(QCoreApplication::translate("zetty", "目标端口无效"));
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
                writeStderr(QCoreApplication::translate("zetty", "超时时间无效"));
                return 2;
            }
            req.timeoutMs = seconds * 1000;
        } else {
            writeStderr(QCoreApplication::translate("zetty", "未知参数：%1").arg(QString::fromUtf8(arg)));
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
    if (connected.fd == invalidSocket) {
        writeStderr(connected.error);
        return 1;
    }

    UniqueSocket proxyFd(connected.fd);
#ifdef Q_OS_WIN
    // WSAPoll cannot watch OpenSSH's anonymous pipes. Keep the two directions
    // independent so a full stdout pipe never blocks an upload.
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    std::atomic<bool> done{false};
    std::atomic<bool> failed{false};
    std::thread writer([&] {
        char buf[kBridgeChunkBytes];
        while (!done.load() && !gBridgeStop) {
            DWORD available = 0;
            if (!PeekNamedPipe(input, nullptr, 0, nullptr, &available, nullptr)) {
                if (GetLastError() != ERROR_BROKEN_PIPE)
                    failed = true;
                break;
            }
            if (!available) {
                Sleep(5);
                continue;
            }
            DWORD count = 0;
            if (!ReadFile(input, buf, qMin<DWORD>(available, sizeof(buf)), &count, nullptr)
                || !count)
                break;
            int offset = 0;
            while (offset < static_cast<int>(count)) {
                const int n = ::send(proxyFd.get(), buf + offset, int(count) - offset, 0);
                if (n <= 0) {
                    if (!done.load())
                        failed = true;
                    ::shutdown(proxyFd.get(), shutdownBoth);
                    return;
                }
                offset += n;
            }
        }
        ::shutdown(proxyFd.get(), failed.load() ? shutdownBoth : shutdownWrite);
    });
    const auto join = qScopeGuard([&] {
        done = true;
        ::shutdown(proxyFd.get(), shutdownBoth);
        writer.join();
    });
    char buf[kBridgeChunkBytes];
    while (!gBridgeStop) {
        const int n = ::recv(proxyFd.get(), buf, sizeof(buf), 0);
        if (n <= 0)
            return n < 0 || failed.load() ? 1 : 0;
        DWORD offset = 0;
        while (offset < static_cast<DWORD>(n)) {
            DWORD written = 0;
            if (!WriteFile(output, buf + offset, n - offset, &written, nullptr) || !written)
                return 1;
            offset += written;
        }
    }
#else
    if (!setNonBlocking(proxyFd.get(), true)
        || !setNonBlocking(STDIN_FILENO, true)
        || !setNonBlocking(STDOUT_FILENO, true)) {
        writeStderr(QCoreApplication::translate("zetty", "无法设置非阻塞 I/O：%1").arg(posixErrorString(errno)));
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
#endif
    return 0;
}

} // namespace zetty
