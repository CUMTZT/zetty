#include "core/QtCompat.h"
#include "core/BuiltinSshBackend.h"
#include "core/CredentialVaultKey.h"
#include "core/SftpClient.h"
#include "core/SshCommandBuilder.h"
#include "core/SshConnectionTester.h"
#include "core/SshTunnelManager.h"

#include <QDir>
#include <QElapsedTimer>
#include <QRegularExpression>
#include <QFile>
#include <QProcess>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

using namespace zetty;

namespace {

int reservePort()
{
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return 0;
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    int port = 0;
    if (::bind(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) == 0) {
        socklen_t len = sizeof(addr);
        if (::getsockname(fd, reinterpret_cast<struct sockaddr *>(&addr), &len) == 0)
            port = ntohs(addr.sin_port);
    }
    ::close(fd);
    return port;
}

bool portAcceptsConnections(int port)
{
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return false;
    struct sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(static_cast<quint16>(port));
    const bool ok = ::connect(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) == 0;
    ::close(fd);
    return ok;
}

bool hasTransferTempFiles(const QString &path)
{
    const QStringList entries = QDir(path).entryList(
        QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot);
    for (const QString &entry : entries) {
        if (entry.startsWith(QStringLiteral(".zetty-part-")))
            return true;
    }
    return false;
}

QByteArray fileContents(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QByteArray();
    return file.readAll();
}

bool filesEqual(const QString &firstPath, const QString &secondPath)
{
    QFile first(firstPath);
    QFile second(secondPath);
    if (!first.open(QIODevice::ReadOnly) || !second.open(QIODevice::ReadOnly))
        return false;
    if (first.size() != second.size())
        return false;
    while (!first.atEnd()) {
        const QByteArray left = first.read(64 * 1024);
        const QByteArray right = second.read(64 * 1024);
        if (left != right)
            return false;
    }
    return true;
}

unsigned fileMode(const QString &path)
{
    struct stat st;
    if (::stat(QFile::encodeName(path).constData(), &st) != 0)
        return 0;
    return static_cast<unsigned>(st.st_mode & 07777);
}

class ScopedEnvironmentValue {
public:
    ScopedEnvironmentValue(const QByteArray &name, const QByteArray &value)
        : name_(name)
        , hadValue_(qEnvironmentVariableIsSet(name.constData()))
        , previous_(qgetenv(name.constData()))
    {
        qputenv(name.constData(), value);
    }

    ~ScopedEnvironmentValue()
    {
        if (hadValue_)
            qputenv(name_.constData(), previous_);
        else
            qunsetenv(name_.constData());
    }

private:
    QByteArray name_;
    bool hadValue_ = false;
    QByteArray previous_;
};

bool writeKnownHostsForPorts(const QString &path, const QString &keyDirectory,
                             const QVector<int> &ports)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    for (const int port : ports) {
        for (const QString &name : {QStringLiteral("host_ed25519.pub"),
                                    QStringLiteral("host_rsa.pub")}) {
            QFile pub(QDir(keyDirectory).filePath(name));
            if (!pub.open(QIODevice::ReadOnly))
                continue;
            const QStringList raw = QString::fromLatin1(pub.readAll()).split(
                QRegularExpression(QStringLiteral("\\s+")), ZETTY_SKIP_EMPTY_PARTS);
            if (raw.size() < 2)
                continue;
            file.write(QStringLiteral("[127.0.0.1]:%1 %2 %3\n")
                           .arg(port)
                           .arg(raw.at(0), raw.at(1))
                           .toUtf8());
        }
    }
    return true;
}

int connectLoopback(int port, int timeoutMs)
{
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    struct timeval timeout;
    timeout.tv_sec = timeoutMs / 1000;
    timeout.tv_usec = (timeoutMs % 1000) * 1000;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    struct sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(static_cast<quint16>(port));
    if (::connect(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

bool readSshBanner(int port, QByteArray *banner)
{
    const int fd = connectLoopback(port, 500);
    if (fd < 0)
        return false;
    while (!banner->contains('\n')) {
        char buffer[512];
        const ssize_t received = ::recv(fd, buffer, sizeof(buffer), 0);
        if (received <= 0)
            break;
        banner->append(buffer, static_cast<int>(received));
    }
    ::close(fd);
    return banner->startsWith("SSH-");
}

bool readBannerFromFd(int fd)
{
    QByteArray banner;
    while (!banner.contains('\n')) {
        char buffer[512];
        const ssize_t received = ::recv(fd, buffer, sizeof(buffer), 0);
        if (received <= 0)
            break;
        banner.append(buffer, static_cast<int>(received));
    }
    return banner.startsWith("SSH-");
}

bool socksGreetingWorks(int port)
{
    const int fd = connectLoopback(port, 500);
    if (fd < 0)
        return false;
    const unsigned char request[3] = {0x05, 0x01, 0x00};
    if (::send(fd, request, sizeof(request), 0) != static_cast<ssize_t>(sizeof(request))) {
        ::close(fd);
        return false;
    }
    unsigned char response[2] = {0, 0};
    ssize_t received = 0;
    while (received < 2) {
        const ssize_t n = ::recv(fd, response + received,
                                 static_cast<size_t>(2 - received), 0);
        if (n <= 0)
            break;
        received += n;
    }
    ::close(fd);
    return received == 2 && response[0] == 0x05 && response[1] == 0x00;
}

bool readExact(int fd, unsigned char *buffer, int length)
{
    int received = 0;
    while (received < length) {
        const ssize_t n = ::recv(fd, buffer + received,
                                 static_cast<size_t>(length - received), 0);
        if (n <= 0)
            return false;
        received += static_cast<int>(n);
    }
    return true;
}

bool socksForwardingWorks(int socksPort, int targetPort)
{
    const int fd = connectLoopback(socksPort, 500);
    if (fd < 0)
        return false;
    const unsigned char greeting[3] = {0x05, 0x01, 0x00};
    if (::send(fd, greeting, sizeof(greeting), 0) != static_cast<ssize_t>(sizeof(greeting))) {
        ::close(fd);
        return false;
    }
    unsigned char greetingReply[2] = {0, 0};
    if (!readExact(fd, greetingReply, 2) || greetingReply[0] != 0x05
        || greetingReply[1] != 0x00) {
        ::close(fd);
        return false;
    }
    const unsigned char request[10] = {
        0x05, 0x01, 0x00, 0x01, 127, 0, 0, 1,
        static_cast<unsigned char>((targetPort >> 8) & 0xff),
        static_cast<unsigned char>(targetPort & 0xff),
    };
    if (::send(fd, request, sizeof(request), 0) != static_cast<ssize_t>(sizeof(request))) {
        ::close(fd);
        return false;
    }
    unsigned char reply[10] = {};
    if (!readExact(fd, reply, 10) || reply[0] != 0x05 || reply[1] != 0x00) {
        ::close(fd);
        return false;
    }
    QByteArray banner;
    while (!banner.contains('\n')) {
        char buffer[512];
        const ssize_t n = ::recv(fd, buffer, sizeof(buffer), 0);
        if (n <= 0)
            break;
        banner.append(buffer, static_cast<int>(n));
    }
    ::close(fd);
    return banner.startsWith("SSH-");
}

bool socksDomainForwardingWorks(int socksPort, int targetPort)
{
    const int fd = connectLoopback(socksPort, 500);
    if (fd < 0)
        return false;
    const unsigned char greeting[3] = {0x05, 0x01, 0x00};
    if (::send(fd, greeting, sizeof(greeting), 0) != static_cast<ssize_t>(sizeof(greeting))) {
        ::close(fd);
        return false;
    }
    unsigned char greetingReply[2] = {0, 0};
    if (!readExact(fd, greetingReply, 2) || greetingReply[0] != 0x05
        || greetingReply[1] != 0x00) {
        ::close(fd);
        return false;
    }
    const QByteArray host = QByteArrayLiteral("127.0.0.1");
    QByteArray request;
    request.append(static_cast<char>(0x05));
    request.append(static_cast<char>(0x01));
    request.append(static_cast<char>(0x00));
    request.append(static_cast<char>(0x03));
    request.append(static_cast<char>(host.size()));
    request.append(host);
    request.append(static_cast<char>((targetPort >> 8) & 0xff));
    request.append(static_cast<char>(targetPort & 0xff));
    if (::send(fd, request.constData(), static_cast<size_t>(request.size()), 0)
        != request.size()) {
        ::close(fd);
        return false;
    }
    unsigned char reply[10] = {};
    if (!readExact(fd, reply, 10) || reply[0] != 0x05 || reply[1] != 0x00) {
        ::close(fd);
        return false;
    }
    QByteArray banner;
    while (!banner.contains('\n')) {
        char buffer[512];
        const ssize_t n = ::recv(fd, buffer, sizeof(buffer), 0);
        if (n <= 0)
            break;
        banner.append(buffer, static_cast<int>(n));
    }
    ::close(fd);
    return banner.startsWith("SSH-");
}

bool socksNoAuthOnly(int socksPort)
{
    const int fd = connectLoopback(socksPort, 500);
    if (fd < 0)
        return false;
    const unsigned char greeting[3] = {0x05, 0x01, 0x02};
    if (::send(fd, greeting, sizeof(greeting), 0) != static_cast<ssize_t>(sizeof(greeting))) {
        ::close(fd);
        return false;
    }
    unsigned char response[2] = {0, 0};
    const bool rejected = readExact(fd, response, 2) && response[0] == 0x05
        && response[1] == 0xff;
    ::close(fd);
    return rejected;
}

bool sendAll(int fd, const QByteArray &data)
{
    int offset = 0;
    while (offset < data.size()) {
        const ssize_t n = ::send(fd, data.constData() + offset,
                                 static_cast<size_t>(data.size() - offset), 0);
        if (n > 0) {
            offset += static_cast<int>(n);
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        return false;
    }
    return true;
}

bool socksAuthForwardingWorks(int socksPort, int targetPort, const QByteArray &username,
                              const QByteArray &password)
{
    const int fd = connectLoopback(socksPort, 1000);
    if (fd < 0)
        return false;
    const QByteArray greeting = QByteArray("\x05\x02\x00\x02", 4);
    if (!sendAll(fd, greeting)) {
        ::close(fd);
        return false;
    }
    unsigned char selected[2] = {0, 0};
    if (!readExact(fd, selected, 2) || selected[0] != 0x05 || selected[1] != 0x02) {
        ::close(fd);
        return false;
    }
    QByteArray auth;
    auth.append(static_cast<char>(0x01));
    auth.append(static_cast<char>(username.size()));
    auth.append(username);
    auth.append(static_cast<char>(password.size()));
    auth.append(password);
    if (!sendAll(fd, auth)) {
        ::close(fd);
        return false;
    }
    unsigned char authReply[2] = {0, 0};
    if (!readExact(fd, authReply, 2) || authReply[0] != 0x01 || authReply[1] != 0x00) {
        ::close(fd);
        return false;
    }
    QByteArray request;
    request.append(static_cast<char>(0x05));
    request.append(static_cast<char>(0x01));
    request.append(static_cast<char>(0x00));
    request.append(static_cast<char>(0x01));
    request.append(static_cast<char>(127));
    request.append(static_cast<char>(0));
    request.append(static_cast<char>(0));
    request.append(static_cast<char>(1));
    request.append(static_cast<char>((targetPort >> 8) & 0xff));
    request.append(static_cast<char>(targetPort & 0xff));
    if (!sendAll(fd, request)) {
        ::close(fd);
        return false;
    }
    unsigned char reply[10] = {};
    if (!readExact(fd, reply, 10) || reply[0] != 0x05 || reply[1] != 0x00) {
        ::close(fd);
        return false;
    }
    const bool ok = readBannerFromFd(fd);
    ::close(fd);
    return ok;
}

bool socksAuthRejectsWrongPassword(int socksPort, const QByteArray &username,
                                   const QByteArray &wrongPassword)
{
    const int fd = connectLoopback(socksPort, 1000);
    if (fd < 0)
        return false;
    const QByteArray greeting = QByteArray("\x05\x02\x00\x02", 4);
    if (!sendAll(fd, greeting)) {
        ::close(fd);
        return false;
    }
    unsigned char selected[2] = {0, 0};
    if (!readExact(fd, selected, 2) || selected[0] != 0x05 || selected[1] != 0x02) {
        ::close(fd);
        return false;
    }
    QByteArray auth;
    auth.append(static_cast<char>(0x01));
    auth.append(static_cast<char>(username.size()));
    auth.append(username);
    auth.append(static_cast<char>(wrongPassword.size()));
    auth.append(wrongPassword);
    if (!sendAll(fd, auth)) {
        ::close(fd);
        return false;
    }
    unsigned char authReply[2] = {0, 0};
    const bool rejected = readExact(fd, authReply, 2) && authReply[0] == 0x01
        && authReply[1] != 0x00;
    ::close(fd);
    return rejected;
}

bool socksAuthRequiresUserPass(int socksPort)
{
    const int fd = connectLoopback(socksPort, 1000);
    if (fd < 0)
        return false;
    const QByteArray greeting = QByteArray("\x05\x01\x00", 3);
    if (!sendAll(fd, greeting)) {
        ::close(fd);
        return false;
    }
    unsigned char response[2] = {0, 0};
    const bool rejected = readExact(fd, response, 2) && response[0] == 0x05
        && response[1] == 0xff;
    ::close(fd);
    return rejected;
}


class MockAuthProxy {
public:
    enum class Mode {
        Socks5Auth,
        HttpConnectAuth,
    };

    MockAuthProxy(Mode mode, const QByteArray &username, const QByteArray &password)
        : mode_(mode)
        , username_(username)
        , password_(password)
    {
    }

    ~MockAuthProxy()
    {
        stop();
    }

    bool start()
    {
        listener_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (listener_ < 0)
            return false;
        int one = 1;
        ::setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        struct sockaddr_in addr {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (::bind(listener_, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0
            || ::listen(listener_, 16) != 0) {
            ::close(listener_);
            listener_ = -1;
            return false;
        }
        socklen_t length = sizeof(addr);
        if (::getsockname(listener_, reinterpret_cast<struct sockaddr *>(&addr), &length) != 0) {
            ::close(listener_);
            listener_ = -1;
            return false;
        }
        port_ = ntohs(addr.sin_port);
        acceptThread_ = std::thread([this]() { acceptLoop(); });
        return true;
    }

    int port() const { return port_; }
    int successfulAuths() const { return successfulAuths_.load(); }
    int forwardedConnections() const { return forwardedConnections_.load(); }

    void stop()
    {
        if (stopped_.exchange(true))
            return;
        if (acceptThread_.joinable())
            acceptThread_.join();
        if (listener_ >= 0) {
            ::close(listener_);
            listener_ = -1;
        }
        std::vector<std::thread> workers;
        {
            std::lock_guard<std::mutex> lock(workersMutex_);
            workers.swap(workers_);
        }
        for (std::thread &worker : workers) {
            if (worker.joinable())
                worker.join();
        }
    }

private:
    bool waitReadable(int fd)
    {
        while (!stopped_.load()) {
            struct pollfd pfd { fd, POLLIN, 0 };
            const int result = ::poll(&pfd, 1, 100);
            if (result > 0)
                return true;
            if (result < 0 && errno != EINTR)
                return false;
        }
        return false;
    }

    bool waitWritable(int fd)
    {
        while (!stopped_.load()) {
            struct pollfd pfd { fd, POLLOUT, 0 };
            const int result = ::poll(&pfd, 1, 100);
            if (result > 0)
                return true;
            if (result < 0 && errno != EINTR)
                return false;
        }
        return false;
    }

    bool readBytes(int fd, char *data, size_t count)
    {
        size_t read = 0;
        while (read < count) {
            if (!waitReadable(fd))
                return false;
            const ssize_t n = ::recv(fd, data + read, count - read, 0);
            if (n > 0) {
                read += static_cast<size_t>(n);
            } else if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
                continue;
            } else {
                return false;
            }
        }
        return true;
    }

    bool writeBytes(int fd, const char *data, size_t count)
    {
        size_t written = 0;
        while (written < count) {
            if (!waitWritable(fd))
                return false;
            const ssize_t n = ::send(fd, data + written, count - written,
                                     MSG_NOSIGNAL);
            if (n > 0) {
                written += static_cast<size_t>(n);
            } else if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
                continue;
            } else {
                return false;
            }
        }
        return true;
    }

    bool readHttpHeaders(int fd, QByteArray *headers)
    {
        headers->clear();
        while (!headers->contains("\r\n\r\n")) {
            if (headers->size() > 16 * 1024 || !waitReadable(fd))
                return false;
            char buffer[1024];
            const ssize_t n = ::recv(fd, buffer, sizeof(buffer), 0);
            if (n > 0) {
                headers->append(buffer, static_cast<int>(n));
            } else if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
                continue;
            } else {
                return false;
            }
        }
        return true;
    }

    int connectUpstream(const QByteArray &host, int port)
    {
        struct in_addr address {};
        if (::inet_pton(AF_INET, host.constData(), &address) != 1)
            return -1;
        const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0)
            return -1;
        struct sockaddr_in target {};
        target.sin_family = AF_INET;
        target.sin_addr = address;
        target.sin_port = htons(static_cast<quint16>(port));
        if (::connect(fd, reinterpret_cast<struct sockaddr *>(&target), sizeof(target)) != 0) {
            ::close(fd);
            return -1;
        }
        return fd;
    }

    void relay(int clientFd, int upstreamFd)
    {
        bool clientOpen = true;
        bool upstreamOpen = true;
        while (!stopped_.load() && (clientOpen || upstreamOpen)) {
            struct pollfd fds[2] = {};
            fds[0].fd = clientOpen ? clientFd : -1;
            fds[0].events = POLLIN;
            fds[1].fd = upstreamOpen ? upstreamFd : -1;
            fds[1].events = POLLIN;
            const int result = ::poll(fds, 2, 100);
            if (result < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            if (result == 0)
                continue;
            if (clientOpen && (fds[0].revents & (POLLIN | POLLHUP | POLLERR))) {
                char buffer[16384];
                const ssize_t n = ::recv(clientFd, buffer, sizeof(buffer), 0);
                if (n > 0) {
                    if (!writeBytes(upstreamFd, buffer, static_cast<size_t>(n)))
                        break;
                } else if (n == 0 || (errno != EINTR && errno != EAGAIN
                                      && errno != EWOULDBLOCK)) {
                    clientOpen = false;
                    ::shutdown(upstreamFd, SHUT_WR);
                }
            }
            if (upstreamOpen && (fds[1].revents & (POLLIN | POLLHUP | POLLERR))) {
                char buffer[16384];
                const ssize_t n = ::recv(upstreamFd, buffer, sizeof(buffer), 0);
                if (n > 0) {
                    if (!writeBytes(clientFd, buffer, static_cast<size_t>(n)))
                        break;
                } else if (n == 0 || (errno != EINTR && errno != EAGAIN
                                      && errno != EWOULDBLOCK)) {
                    upstreamOpen = false;
                    ::shutdown(clientFd, SHUT_WR);
                }
            }
        }
    }

    void handleSocks5(int fd)
    {
        char greeting[2] = {};
        if (!readBytes(fd, greeting, sizeof(greeting))
            || static_cast<unsigned char>(greeting[0]) != 0x05) {
            return;
        }
        const int methodCount = static_cast<unsigned char>(greeting[1]);
        QByteArray methods(methodCount, Qt::Uninitialized);
        if (!readBytes(fd, methods.data(), static_cast<size_t>(methodCount)))
            return;
        if (!methods.contains(static_cast<char>(0x02))) {
            const char rejected[2] = {0x05, static_cast<char>(0xff)};
            writeBytes(fd, rejected, sizeof(rejected));
            return;
        }
        const char selected[2] = {0x05, 0x02};
        if (!writeBytes(fd, selected, sizeof(selected)))
            return;

        char authHeader[2] = {};
        if (!readBytes(fd, authHeader, sizeof(authHeader))
            || static_cast<unsigned char>(authHeader[0]) != 0x01) {
            return;
        }
        const int userLength = static_cast<unsigned char>(authHeader[1]);
        QByteArray user(userLength, Qt::Uninitialized);
        if (!readBytes(fd, user.data(), static_cast<size_t>(userLength)))
            return;
        char passwordLengthByte = 0;
        if (!readBytes(fd, &passwordLengthByte, 1))
            return;
        const int passwordLength = static_cast<unsigned char>(passwordLengthByte);
        QByteArray password(passwordLength, Qt::Uninitialized);
        if (!readBytes(fd, password.data(), static_cast<size_t>(passwordLength)))
            return;
        if (user != username_ || password != password_) {
            const char denied[2] = {0x01, 0x01};
            writeBytes(fd, denied, sizeof(denied));
            return;
        }
        const char accepted[2] = {0x01, 0x00};
        if (!writeBytes(fd, accepted, sizeof(accepted)))
            return;
        successfulAuths_.fetch_add(1);

        char request[4] = {};
        if (!readBytes(fd, request, sizeof(request))
            || static_cast<unsigned char>(request[0]) != 0x05
            || static_cast<unsigned char>(request[1]) != 0x01) {
            return;
        }
        const int addressType = static_cast<unsigned char>(request[3]);
        QByteArray host;
        if (addressType == 0x01) {
            char address[4] = {};
            if (!readBytes(fd, address, sizeof(address)))
                return;
            char text[INET_ADDRSTRLEN] = {};
            if (!::inet_ntop(AF_INET, address, text, sizeof(text)))
                return;
            host = QByteArray(text);
        } else if (addressType == 0x03) {
            char lengthByte = 0;
            if (!readBytes(fd, &lengthByte, 1))
                return;
            host.resize(static_cast<int>(static_cast<unsigned char>(lengthByte)));
            if (!readBytes(fd, host.data(), static_cast<size_t>(host.size())))
                return;
        } else if (addressType == 0x04) {
            char address[16] = {};
            if (!readBytes(fd, address, sizeof(address)))
                return;
            char text[INET6_ADDRSTRLEN] = {};
            if (!::inet_ntop(AF_INET6, address, text, sizeof(text)))
                return;
            host = QByteArray(text);
        } else {
            return;
        }
        char portBytes[2] = {};
        if (!readBytes(fd, portBytes, sizeof(portBytes)))
            return;
        const int targetPort = (static_cast<unsigned char>(portBytes[0]) << 8)
            | static_cast<unsigned char>(portBytes[1]);
        const int upstream = connectUpstream(host, targetPort);
        if (upstream < 0) {
            const char failed[10] = {0x05, 0x05, 0x00, 0x01, 0, 0, 0, 0, 0, 0};
            writeBytes(fd, failed, sizeof(failed));
            return;
        }
        const char reply[10] = {0x05, 0x00, 0x00, 0x01, 127, 0, 0, 1, 0, 0};
        if (!writeBytes(fd, reply, sizeof(reply))) {
            ::close(upstream);
            return;
        }
        forwardedConnections_.fetch_add(1);
        relay(fd, upstream);
        ::close(upstream);
    }

    void handleHttpConnect(int fd)
    {
        QByteArray request;
        if (!readHttpHeaders(fd, &request))
            return;
        const int headerEnd = request.indexOf("\r\n\r\n");
        const QByteArray headers = request.left(headerEnd);
        const QByteArray extra = request.mid(headerEnd + 4);
        const QList<QByteArray> lines = headers.split('\n');
        if (lines.isEmpty()) {
            return;
        }
        QByteArray requestLine = lines.first();
        if (requestLine.endsWith('\r'))
            requestLine.chop(1);
        const QList<QByteArray> parts = requestLine.split(' ');
        if (parts.size() < 3 || parts.at(0) != "CONNECT") {
            const QByteArray reply =
                "HTTP/1.1 405 Method Not Allowed\r\nContent-Length: 0\r\n"
                "Connection: close\r\n\r\n";
            writeBytes(fd, reply.constData(), static_cast<size_t>(reply.size()));
            return;
        }
        const QByteArray authority = parts.at(1);
        QByteArray host;
        int targetPort = 0;
        if (authority.startsWith('[')) {
            const int closeBracket = authority.indexOf(']');
            if (closeBracket < 0)
                return;
            host = authority.mid(1, closeBracket - 1);
            const int colon = authority.indexOf(':', closeBracket);
            if (colon < 0)
                return;
            targetPort = authority.mid(colon + 1).toInt();
        } else {
            const int colon = authority.lastIndexOf(':');
            if (colon <= 0)
                return;
            host = authority.left(colon);
            targetPort = authority.mid(colon + 1).toInt();
        }
        const QByteArray expectedAuth =
            QByteArray("Basic ") + (username_ + ':' + password_).toBase64();
        bool authenticated = false;
        for (int i = 1; i < lines.size(); ++i) {
            QByteArray line = lines.at(i);
            if (line.endsWith('\r'))
                line.chop(1);
            const int colon = line.indexOf(':');
            if (colon <= 0)
                continue;
            if (line.left(colon).trimmed().toLower() == "proxy-authorization") {
                authenticated = line.mid(colon + 1).trimmed() == expectedAuth;
                break;
            }
        }
        if (!authenticated) {
            const QByteArray reply =
                "HTTP/1.1 407 Proxy Authentication Required\r\n"
                "Proxy-Authenticate: Basic realm=\"zetty-test\"\r\n"
                "Content-Length: 0\r\nConnection: close\r\n\r\n";
            writeBytes(fd, reply.constData(), static_cast<size_t>(reply.size()));
            return;
        }
        successfulAuths_.fetch_add(1);
        const int upstream = connectUpstream(host, targetPort);
        if (upstream < 0) {
            const QByteArray reply =
                "HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\n"
                "Connection: close\r\n\r\n";
            writeBytes(fd, reply.constData(), static_cast<size_t>(reply.size()));
            return;
        }
        const QByteArray established =
            "HTTP/1.1 200 Connection Established\r\n\r\n";
        if (!writeBytes(fd, established.constData(),
                        static_cast<size_t>(established.size()))) {
            ::close(upstream);
            return;
        }
        if (!extra.isEmpty()
            && !writeBytes(upstream, extra.constData(), static_cast<size_t>(extra.size()))) {
            ::close(upstream);
            return;
        }
        forwardedConnections_.fetch_add(1);
        relay(fd, upstream);
        ::close(upstream);
    }

    void handleClient(int fd)
    {
        if (mode_ == Mode::Socks5Auth)
            handleSocks5(fd);
        else
            handleHttpConnect(fd);
        ::close(fd);
    }

    void acceptLoop()
    {
        while (!stopped_.load()) {
            struct pollfd pfd { listener_, POLLIN, 0 };
            const int result = ::poll(&pfd, 1, 100);
            if (result <= 0)
                continue;
            const int client = ::accept(listener_, nullptr, nullptr);
            if (client < 0)
                continue;
            std::lock_guard<std::mutex> lock(workersMutex_);
            workers_.emplace_back([this, client]() { handleClient(client); });
        }
    }

    Mode mode_ = Mode::Socks5Auth;
    QByteArray username_;
    QByteArray password_;
    int listener_ = -1;
    int port_ = 0;
    std::atomic<bool> stopped_{false};
    std::atomic<int> successfulAuths_{0};
    std::atomic<int> forwardedConnections_{0};
    std::thread acceptThread_;
    std::mutex workersMutex_;
    std::vector<std::thread> workers_;
};

bool waitForSignal(QSignalSpy &spy, int expected, int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    while (spy.count() < expected && timer.elapsed() < timeoutMs)
        QTest::qWait(50);
    return spy.count() >= expected;
}

bool exerciseBuiltinProxyTerminalAndSftp(const BuiltinSshPlan &plan,
                                         const QString &proxyUser,
                                         const QString &proxyPassword,
                                         MockAuthProxy &proxy, QString *error)
{
    const auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    int proxyPrompts = 0;
    bool promptMismatch = false;
    const auto promptHandler = [&](const SshPromptRequest &request) {
        SshPromptResponse response;
        if (request.type == SshPromptRequest::Type::HostKeyUnknown) {
            response.accepted = true;
            response.remember = true;
        } else if (request.type == SshPromptRequest::Type::ProxyPassword) {
            ++proxyPrompts;
            if (request.vaultKey != CredentialVaultKey::profile(
                                        plan.target.id,
                                        CredentialVaultKey::Kind::ProxyPassword)
                || request.host != plan.proxy.host
                || request.port != plan.proxy.port
                || request.user != proxyUser) {
                promptMismatch = true;
                return response;
            }
            response.accepted = true;
            response.secret = proxyPassword;
        }
        return response;
    };

    BuiltinSshBackend terminal;
    terminal.setPromptHandler(promptHandler);
    QByteArray output;
    QObject::connect(&terminal, &BuiltinSshBackend::dataReceived, &terminal,
                     [&output](const QByteArray &data) { output.append(data); });
    QSignalSpy finishedSpy(&terminal, &BuiltinSshBackend::finished);
    QString startError;
    if (!terminal.start(plan, 100, 30, &startError))
        return fail(QStringLiteral("终端经代理启动失败：%1").arg(startError));
    terminal.write(QByteArrayLiteral("printf 'BUILTIN_PROXY_TERMINAL_OK\\n'; exit\n"));
    if (!waitForSignal(finishedSpy, 1, 30000))
        return fail(QStringLiteral("终端经代理执行超时"));
    if (!output.contains("BUILTIN_PROXY_TERMINAL_OK"))
        return fail(QStringLiteral("终端经代理未收到命令输出：%1")
                        .arg(QString::fromUtf8(output)));
    if (proxyPrompts != 1 || promptMismatch)
        return fail(QStringLiteral("终端代理密码提示次数或参数不正确"));

    BuiltinSshBackend sftp;
    sftp.setPromptHandler(promptHandler);
    QSignalSpy readySpy(&sftp, &BuiltinSshBackend::sftpReady);
    QSignalSpy transferSpy(&sftp, &BuiltinSshBackend::sftpTransferFinished);
    QString sftpError;
    if (!sftp.startSftp(plan))
        return fail(QStringLiteral("SFTP 经代理启动失败"));
    if (!waitForSignal(readySpy, 1, 30000))
        return fail(QStringLiteral("SFTP 经代理连接超时"));
    const QString home = readySpy.at(0).at(0).toString();
    if (!home.startsWith(QLatin1Char('/')))
        return fail(QStringLiteral("SFTP 经代理返回了无效主目录：%1").arg(home));

    QTemporaryDir transferDir;
    if (!transferDir.isValid())
        return fail(QStringLiteral("无法创建 SFTP 传输临时目录"));
    const QString localSource = transferDir.filePath(QStringLiteral("source.txt"));
    const QByteArray content = QByteArrayLiteral("builtin proxy sftp content\n");
    {
        QFile file(localSource);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)
            || file.write(content) != content.size()) {
            return fail(QStringLiteral("无法写入 SFTP 上传源文件"));
        }
    }
    const QString remoteFile = transferDir.filePath(
        QStringLiteral("zetty-proxy-%1.txt").arg(plan.target.id));
    sftp.uploadSftpFile(localSource, remoteFile);
    if (!waitForSignal(transferSpy, 1, 30000))
        return fail(QStringLiteral("SFTP 经代理上传超时"));
    if (!transferSpy.at(0).at(0).toBool()) {
        return fail(QStringLiteral("SFTP 经代理上传失败：%1")
                        .arg(transferSpy.at(0).at(3).toString()));
    }
    const QString localTarget = transferDir.filePath(QStringLiteral("download.txt"));
    sftp.downloadSftpFile(remoteFile, localTarget);
    if (!waitForSignal(transferSpy, 2, 30000))
        return fail(QStringLiteral("SFTP 经代理下载超时"));
    if (!transferSpy.at(1).at(0).toBool()) {
        return fail(QStringLiteral("SFTP 经代理下载失败：%1")
                        .arg(transferSpy.at(1).at(3).toString()));
    }
    if (fileContents(localTarget) != content)
        return fail(QStringLiteral("SFTP 经代理下载内容不一致"));
    sftp.stop();
    terminal.stop();
    if (proxyPrompts != 2 || promptMismatch)
        return fail(QStringLiteral("SFTP 代理密码提示次数或参数不正确"));
    if (proxy.successfulAuths() < 2 || proxy.forwardedConnections() < 2) {
        return fail(QStringLiteral("代理没有验证到终端和 SFTP 两条认证连接"));
    }
    return true;
}

} // namespace

/// Optional integration test for the built-in libssh2 backend and jump relay.
/// Enable by pointing ZETTY_TEST_SSHD at an sshd binary; otherwise skipped.
class TestBuiltinSshIntegration : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();
    void directConnection();
    void inputBufferFeedback();
    void knownHostsIsReused();
    void builtinSocks5ProxyTerminalAndSftp();
    void builtinHttpConnectProxyTerminalAndSftp();
    void twoJumpHosts();
    void forwardOnlyJumpConnectionTest();
    void tunnelManagerForwardsToTarget();
    void builtinTunnelManagerForwardsToTarget();
    void sftpOperations();
    void sftpRetriesFailedTransfers();
    void sftpReconnectsAfterDisconnect();
    void sftpMkdirRecoversAfterDisconnect();
    void sftpResumesUploadAfterDisconnect();
    void sftpResumesDownloadAfterDisconnect();
    void sftpCleansRemoteTempAfterManualReconnect();
    void systemSftpOperations();
    void systemSftpReusesOpenSshConnection();
    void systemSftpCleanupSurvivesMasterReplacement();
    void systemSftpReportsProgress();

private:
    QProcess *startSshd(const QString &configName, int port,
                        const QString &extraConfig = QString());
    QProcess *stopTargetSshd();
    QProcess *startTargetSshd(const QString &configName);
    QProcess *restartTargetSshd(const QString &configName);
    BuiltinSshPlan makePlan(const QString &knownHosts, const QVector<BuiltinSshHop> &jumps,
                            const BuiltinSshHop &target) const;

    QTemporaryDir dir_;
    QString sshdPath_;
    QString jump1Key_;
    QString jump2Key_;
    QString targetKey_;
    QString identityFile_;
    QVector<QProcess *> servers_;
    int jump1Port_ = 0;
    int jump2Port_ = 0;
    int forwardOnlyPort_ = 0;
    int targetPort_ = 0;
    QString user_;
    bool ready_ = false;
};

BuiltinSshPlan TestBuiltinSshIntegration::makePlan(const QString &knownHosts,
                                                  const QVector<BuiltinSshHop> &jumps,
                                                  const BuiltinSshHop &target) const
{
    BuiltinSshPlan plan;
    plan.jumps = jumps;
    plan.target = target;
    plan.knownHostsPath = knownHosts;
    plan.connectTimeout = 8;
    plan.keepAlive = true;
    // The test sandbox's devpts cannot be chown'ed by an unprivileged sshd;
    // the test exercises authentication/relay/channel I/O without a PTY.
    plan.requestPty = false;
    return plan;
}

QProcess *TestBuiltinSshIntegration::startSshd(const QString &configName, int port,
                                               const QString &extraConfig)
{
    const QString configPath = dir_.filePath(configName);
    QFile config(configPath);
    if (!config.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return nullptr;
    config.write(QStringLiteral(
                     "Port %1\n"
                     "ListenAddress 127.0.0.1\n"
                     "HostKey %2\n"
                     "HostKey %5\n"
                     "PidFile %3\n"
                     "AuthorizedKeysFile %4\n"
                     "StrictModes no\n"
                     "UsePAM no\n"
                     "PasswordAuthentication no\n"
                     "KbdInteractiveAuthentication no\n"
                     "PubkeyAuthentication yes\n"
                     "AllowTcpForwarding yes\n"
                     "Subsystem sftp internal-sftp\n"
                     "LogLevel ERROR\n")
                     .arg(port)
                     .arg(dir_.filePath(QStringLiteral("host_ed25519")))
                     .arg(dir_.filePath(configName + QStringLiteral(".pid")))
                     .arg(dir_.filePath(QStringLiteral("authorized_keys")))
                     .arg(dir_.filePath(QStringLiteral("host_rsa")))
                     .toUtf8());
    if (!extraConfig.isEmpty())
        config.write(extraConfig.toUtf8());
    config.close();

    auto *process = new QProcess(this);
    process->setProcessChannelMode(QProcess::MergedChannels);
    process->start(sshdPath_, QStringList{QStringLiteral("-D"), QStringLiteral("-e"),
                                          QStringLiteral("-f"), configPath});
    if (!process->waitForStarted(3000)) {
        qWarning("startSshd(%s): waitForStarted failed: %s",
                 qPrintable(configName), qPrintable(process->errorString()));
        delete process;
        return nullptr;
    }
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 5000) {
        if (process->state() == QProcess::NotRunning)
            break;
        if (portAcceptsConnections(port))
            return process;
        QTest::qWait(50);
    }
    const QByteArray output = process->readAll();
    qWarning("startSshd(%s, port %d) failed (state=%d exit=%d): %s",
             qPrintable(configName), port, static_cast<int>(process->state()),
             process->exitCode(), output.constData());
    process->kill();
    process->waitForFinished(1000);
    delete process;
    return nullptr;
}

QProcess *TestBuiltinSshIntegration::stopTargetSshd()
{
    QProcess *old = nullptr;
    if (servers_.size() > 3) {
        old = servers_.at(3);
        if (old) {
            // `sshd -D` forks one session process per connection.  Killing
            // only the listener leaves established SFTP sessions alive, so
            // terminate both its children and the master to force a drop.
            const QString masterPid = QString::number(old->processId());
            if (old->processId() > 0) {
                QProcess pkill;
                pkill.start(QStringLiteral("pkill"),
                            {QStringLiteral("-TERM"), QStringLiteral("-P"), masterPid});
                pkill.waitForFinished(1000);
                QTest::qWait(100);
            }
            old->kill();
            old->waitForFinished(1500);
            old->deleteLater();
        }
        servers_[3] = nullptr;
    }
    return old;
}

QProcess *TestBuiltinSshIntegration::startTargetSshd(const QString &configName)
{
    QProcess *fresh = startSshd(configName, targetPort_);
    if (fresh && servers_.size() > 3)
        servers_[3] = fresh;
    return fresh;
}

QProcess *TestBuiltinSshIntegration::restartTargetSshd(const QString &configName)
{
    stopTargetSshd();
    return startTargetSshd(configName);
}

void TestBuiltinSshIntegration::initTestCase()
{
    sshdPath_ = QString::fromLocal8Bit(qgetenv("ZETTY_TEST_SSHD"));
    if (sshdPath_.isEmpty())
        QSKIP("设置 ZETTY_TEST_SSHD 后运行内置 SSH 集成测试");
    if (QStandardPaths::findExecutable(QStringLiteral("ssh-keygen")).isEmpty())
        QSKIP("未找到 ssh-keygen");
    if (!dir_.isValid())
        QFAIL("无法创建临时目录");
    user_ = QString::fromLocal8Bit(qgetenv("USER"));
    if (user_.isEmpty())
        user_ = QString::fromLocal8Bit(qgetenv("LOGNAME"));

    auto runKeygen = [this](const QStringList &args) {
        QProcess p;
        p.start(QStringLiteral("ssh-keygen"), args);
        return p.waitForFinished(15000) && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
    };
    QVERIFY(runKeygen({QStringLiteral("-q"), QStringLiteral("-t"), QStringLiteral("ed25519"),
                       QStringLiteral("-N"), QString(), QStringLiteral("-f"),
                       dir_.filePath(QStringLiteral("host_ed25519"))}));
    QVERIFY(runKeygen({QStringLiteral("-q"), QStringLiteral("-t"), QStringLiteral("rsa"),
                       QStringLiteral("-b"), QStringLiteral("2048"), QStringLiteral("-m"),
                       QStringLiteral("PEM"), QStringLiteral("-N"), QString(),
                       QStringLiteral("-f"), dir_.filePath(QStringLiteral("host_rsa"))}));
    QVERIFY(runKeygen({QStringLiteral("-q"), QStringLiteral("-t"), QStringLiteral("rsa"),
                       QStringLiteral("-b"), QStringLiteral("2048"), QStringLiteral("-m"),
                       QStringLiteral("PEM"), QStringLiteral("-N"), QString(),
                       QStringLiteral("-f"), dir_.filePath(QStringLiteral("id_rsa"))}));
    identityFile_ = dir_.filePath(QStringLiteral("id_rsa"));
    QFile::copy(dir_.filePath(QStringLiteral("id_rsa.pub")),
                dir_.filePath(QStringLiteral("authorized_keys")));
    QFile::setPermissions(dir_.filePath(QStringLiteral("authorized_keys")),
                          QFileDevice::ReadOwner | QFileDevice::WriteOwner);

    jump1Port_ = reservePort();
    jump2Port_ = reservePort();
    forwardOnlyPort_ = reservePort();
    targetPort_ = reservePort();
    QVERIFY(jump1Port_ > 0 && jump2Port_ > 0 && forwardOnlyPort_ > 0 && targetPort_ > 0);
    QVERIFY(jump1Port_ != jump2Port_ && jump1Port_ != forwardOnlyPort_
            && jump1Port_ != targetPort_ && jump2Port_ != forwardOnlyPort_
            && jump2Port_ != targetPort_ && forwardOnlyPort_ != targetPort_);
    QProcess *jump1 = startSshd(QStringLiteral("jump1"), jump1Port_);
    QProcess *jump2 = startSshd(QStringLiteral("jump2"), jump2Port_);
    QProcess *forwardOnly = startSshd(
        QStringLiteral("forwardOnly"), forwardOnlyPort_, QStringLiteral("MaxSessions 0\n"));
    QProcess *target = startSshd(QStringLiteral("target"), targetPort_);
    if (!jump1 || !jump2 || !forwardOnly || !target) {
        for (QProcess *p : {jump1, jump2, forwardOnly, target}) {
            if (p) {
                p->kill();
                p->waitForFinished(1000);
                delete p;
            }
        }
        QFAIL("无法启动测试用 sshd 实例");
    }
    servers_ = {jump1, jump2, forwardOnly, target};
    ready_ = true;
}

void TestBuiltinSshIntegration::cleanupTestCase()
{
    for (QProcess *p : servers_) {
        if (p) {
            p->kill();
            p->waitForFinished(1500);
        }
    }
}

void TestBuiltinSshIntegration::directConnection()
{
    if (!ready_)
        QSKIP("sshd 未就绪");
    BuiltinSshPlan plan = makePlan(
        dir_.filePath(QStringLiteral("known_hosts_direct")), {},
        BuiltinSshHop{QStringLiteral("profile-direct"), QStringLiteral("目标"), QStringLiteral("127.0.0.1"),
                      user_, identityFile_, SshAuthMethod::PublicKey, QString(), targetPort_});

    BuiltinSshBackend backend;
    QVector<SshPromptRequest> prompts;
    backend.setPromptHandler([&prompts](const SshPromptRequest &request) {
        prompts.append(request);
        SshPromptResponse response;
        if (request.type == SshPromptRequest::Type::HostKeyUnknown) {
            response.accepted = true;
            response.remember = true;
        }
        return response;
    });
    QSignalSpy dataSpy(&backend, &BuiltinSshBackend::dataReceived);
    QSignalSpy progressSpy(&backend, &BuiltinSshBackend::connectionProgress);
    QSignalSpy finishedSpy(&backend, &BuiltinSshBackend::finished);
    QString error;
    QVERIFY2(backend.start(plan, 100, 30, &error), qPrintable(error));
    backend.write(QByteArray("dd if=/dev/zero bs=1024 count=320 2>/dev/null; echo BUILTIN_DIRECT_OK; exit\n"));
    QTRY_VERIFY_WITH_TIMEOUT(finishedSpy.count() == 1, 30000);

    QByteArray output;
    for (const QList<QVariant> &args : dataSpy)
        output.append(args.at(0).toByteArray());
    QCOMPARE(output.count('\0'), 320 * 1024);
    QVERIFY2(output.contains("BUILTIN_DIRECT_OK"), output.constData());
    QCOMPARE(finishedSpy.at(0).at(0).toInt(), 0);
    QCOMPARE(finishedSpy.at(0).at(1).toBool(), true);
    int hostKeyPrompts = 0;
    for (const SshPromptRequest &request : prompts) {
        if (request.type == SshPromptRequest::Type::HostKeyUnknown)
            ++hostKeyPrompts;
    }
    QCOMPARE(hostKeyPrompts, 1);
    QVERIFY(prompts.first().fingerprint.startsWith(QStringLiteral("SHA256:")));
    const QString knownHostsPath = plan.knownHostsPath;
    QFile knownHosts(knownHostsPath);
    QVERIFY(knownHosts.open(QIODevice::ReadOnly));
    const QByteArray knownHostsData = knownHosts.readAll();
    QVERIFY(knownHostsData.contains(
        QStringLiteral("[127.0.0.1]:%1").arg(targetPort_).toUtf8()));
    QVERIFY(knownHostsData.contains("ssh-ed25519") || knownHostsData.contains("ssh-rsa"));

    bool sawAuthentication = false;
    bool sawShell = false;
    bool sawReady = false;
    for (int i = 0; i < progressSpy.count(); ++i) {
        const auto progress = qvariant_cast<SshConnectionDiagnostic>(progressSpy.at(i).at(0));
        QVERIFY(progress.isTarget);
        if (progress.state != SshConnectionState::Succeeded)
            continue;
        if (progress.stage == SshConnectionStage::Authentication)
            sawAuthentication = true;
        if (progress.stage == SshConnectionStage::Shell)
            sawShell = true;
        if (progress.stage == SshConnectionStage::Ready)
            sawReady = true;
    }
    QVERIFY(sawAuthentication);
    QVERIFY(sawShell);
    QVERIFY(sawReady);
}

void TestBuiltinSshIntegration::inputBufferFeedback()
{
    if (!ready_)
        QSKIP("sshd 未就绪");
    BuiltinSshPlan plan = makePlan(
        dir_.filePath(QStringLiteral("known_hosts_input")), {},
        BuiltinSshHop{QStringLiteral("profile-input"), QStringLiteral("目标"),
                      QStringLiteral("127.0.0.1"), user_, identityFile_,
                      SshAuthMethod::PublicKey, QString(), targetPort_});
    BuiltinSshBackend backend;
    backend.setPromptHandler([](const SshPromptRequest &request) {
        SshPromptResponse response;
        if (request.type == SshPromptRequest::Type::HostKeyUnknown) {
            response.accepted = true;
            response.remember = true;
        }
        return response;
    });
    QSignalSpy inputSpy(&backend, &BuiltinSshBackend::inputBufferChanged);
    QByteArray output;
    QObject::connect(&backend, &BuiltinSshBackend::dataReceived, &backend,
                     [&output](const QByteArray &data) { output.append(data); });
    QVERIFY(backend.start(plan, 100, 30));

    const QString ready = dir_.filePath(QStringLiteral("input-flow-ready"));
    backend.write(QStringLiteral(
                      "stty raw -echo; printf ready > '%1'; sleep 2; "
                      "dd bs=1024 count=1024 of=/dev/null 2>/dev/null; echo INPUT_DONE\n")
                      .arg(ready).toUtf8());
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(ready), 10000);

    const QByteArray bulk(1024 * 1024, 'x');
    auto sawBulkAccepted = [&]() {
        for (int i = 0; i < inputSpy.count(); ++i) {
            if (inputSpy.at(i).at(1).toLongLong() == bulk.size())
                return true;
        }
        return false;
    };
    backend.write(bulk);
    QTRY_VERIFY_WITH_TIMEOUT(sawBulkAccepted(), 5000);
    qint64 maxPending = 0;
    for (int i = 0; i < inputSpy.count(); ++i)
        maxPending = qMax(maxPending, inputSpy.at(i).at(0).toLongLong());
    QVERIFY(maxPending > 0);
    QTRY_VERIFY_WITH_TIMEOUT(output.contains("INPUT_DONE"), 10000);
    QTRY_COMPARE_WITH_TIMEOUT(backend.pendingWriteBytes(), qint64(0), 10000);
    backend.stop();
}

void TestBuiltinSshIntegration::knownHostsIsReused()
{
    if (!ready_)
        QSKIP("sshd 未就绪");
    BuiltinSshPlan plan = makePlan(
        dir_.filePath(QStringLiteral("known_hosts_direct")), {},
        BuiltinSshHop{QStringLiteral("profile-direct"), QStringLiteral("目标"), QStringLiteral("127.0.0.1"),
                      user_, identityFile_, SshAuthMethod::PublicKey, QString(), targetPort_});
    BuiltinSshBackend backend;
    QVector<SshPromptRequest> prompts;
    backend.setPromptHandler([&prompts](const SshPromptRequest &request) {
        prompts.append(request);
        SshPromptResponse response;
        return response; // no prompt should be needed
    });
    QSignalSpy finishedSpy(&backend, &BuiltinSshBackend::finished);
    QVERIFY(backend.start(plan, 80, 24));
    backend.write(QByteArray("exit 0\n"));
    QTRY_VERIFY_WITH_TIMEOUT(finishedSpy.count() == 1, 30000);
    const int exitCode = finishedSpy.at(0).at(0).toInt();
    const bool normalExit = finishedSpy.at(0).at(1).toBool();
    const QString message = finishedSpy.at(0).at(2).toString();
    QVERIFY2(exitCode == 0 && normalExit,
             qPrintable(QStringLiteral("exit=%1 normal=%2 msg=%3 prompts=%4")
                            .arg(exitCode)
                            .arg(normalExit)
                            .arg(message)
                            .arg(prompts.size())));
    QVERIFY2(prompts.isEmpty(), "known_hosts 已包含主机密钥，不应再次询问");
}

void TestBuiltinSshIntegration::builtinSocks5ProxyTerminalAndSftp()
{
    if (!ready_)
        QSKIP("sshd 未就绪");
    MockAuthProxy proxy(MockAuthProxy::Mode::Socks5Auth,
                        QByteArrayLiteral("proxy-user"),
                        QByteArrayLiteral("proxy-pass"));
    QVERIFY(proxy.start());
    QVERIFY(proxy.port() > 0);

    BuiltinSshPlan plan = makePlan(
        dir_.filePath(QStringLiteral("known_hosts_proxy_socks5")), {},
        BuiltinSshHop{QStringLiteral("profile-proxy-socks5"),
                      QStringLiteral("代理目标"),
                      QStringLiteral("127.0.0.1"), user_, identityFile_,
                      SshAuthMethod::PublicKey, QString(), targetPort_});
    plan.proxy.type = ProxyType::Socks5;
    plan.proxy.host = QStringLiteral("127.0.0.1");
    plan.proxy.port = proxy.port();
    plan.proxy.authEnabled = true;
    plan.proxy.username = QStringLiteral("proxy-user");

    QString error;
    QVERIFY2(exerciseBuiltinProxyTerminalAndSftp(
                 plan, QStringLiteral("proxy-user"), QStringLiteral("proxy-pass"),
                 proxy, &error),
             qPrintable(error));
}

void TestBuiltinSshIntegration::builtinHttpConnectProxyTerminalAndSftp()
{
    if (!ready_)
        QSKIP("sshd 未就绪");
    MockAuthProxy proxy(MockAuthProxy::Mode::HttpConnectAuth,
                        QByteArrayLiteral("http-user"),
                        QByteArrayLiteral("http-pass"));
    QVERIFY(proxy.start());
    QVERIFY(proxy.port() > 0);

    BuiltinSshPlan plan = makePlan(
        dir_.filePath(QStringLiteral("known_hosts_proxy_http")), {},
        BuiltinSshHop{QStringLiteral("profile-proxy-http"),
                      QStringLiteral("HTTP 代理目标"),
                      QStringLiteral("127.0.0.1"), user_, identityFile_,
                      SshAuthMethod::PublicKey, QString(), targetPort_});
    plan.proxy.type = ProxyType::Http;
    plan.proxy.host = QStringLiteral("127.0.0.1");
    plan.proxy.port = proxy.port();
    plan.proxy.authEnabled = true;
    plan.proxy.username = QStringLiteral("http-user");

    QString error;
    QVERIFY2(exerciseBuiltinProxyTerminalAndSftp(
                 plan, QStringLiteral("http-user"), QStringLiteral("http-pass"),
                 proxy, &error),
             qPrintable(error));
}

void TestBuiltinSshIntegration::twoJumpHosts()
{
    if (!ready_)
        QSKIP("sshd 未就绪");
    const BuiltinSshHop jump1{QStringLiteral("jump-1"), QStringLiteral("第一跳"), QStringLiteral("127.0.0.1"),
                              user_, identityFile_, SshAuthMethod::PublicKey, QString(), jump1Port_};
    const BuiltinSshHop jump2{QStringLiteral("jump-2"), QStringLiteral("第二跳"), QStringLiteral("127.0.0.1"),
                              user_, identityFile_, SshAuthMethod::PublicKey, QString(), jump2Port_};
    const BuiltinSshHop target{QStringLiteral("profile-chain"), QStringLiteral("目标"), QStringLiteral("127.0.0.1"),
                               user_, identityFile_, SshAuthMethod::PublicKey, QString(), targetPort_};
    BuiltinSshPlan plan = makePlan(dir_.filePath(QStringLiteral("known_hosts_chain")),
                                   {jump1, jump2}, target);
    BuiltinSshBackend backend;
    QVector<SshPromptRequest> prompts;
    backend.setPromptHandler([&prompts](const SshPromptRequest &request) {
        prompts.append(request);
        SshPromptResponse response;
        if (request.type == SshPromptRequest::Type::HostKeyUnknown) {
            response.accepted = true;
            response.remember = true;
        }
        return response;
    });
    QSignalSpy dataSpy(&backend, &BuiltinSshBackend::dataReceived);
    QSignalSpy finishedSpy(&backend, &BuiltinSshBackend::finished);
    QString error;
    QVERIFY2(backend.start(plan, 100, 30, &error), qPrintable(error));
    backend.write(QByteArray("echo BUILTIN_CHAIN_OK; exit\n"));
    QTRY_VERIFY_WITH_TIMEOUT(finishedSpy.count() == 1, 40000);

    QByteArray output;
    for (const QList<QVariant> &args : dataSpy)
        output.append(args.at(0).toByteArray());
    QVERIFY2(output.contains("BUILTIN_CHAIN_OK"), output.constData());
    QCOMPARE(finishedSpy.at(0).at(0).toInt(), 0);
    int hostKeyPrompts = 0;
    for (const SshPromptRequest &request : prompts) {
        if (request.type == SshPromptRequest::Type::HostKeyUnknown)
            ++hostKeyPrompts;
    }
    QCOMPARE(hostKeyPrompts, 3);
    QFile knownHosts(plan.knownHostsPath);
    QVERIFY(knownHosts.open(QIODevice::ReadOnly));
    const QByteArray data = knownHosts.readAll();
    QVERIFY(data.contains(QStringLiteral("[127.0.0.1]:%1").arg(jump1Port_).toUtf8()));
    QVERIFY(data.contains(QStringLiteral("[127.0.0.1]:%1").arg(jump2Port_).toUtf8()));
    QVERIFY(data.contains(QStringLiteral("[127.0.0.1]:%1").arg(targetPort_).toUtf8()));
}

void TestBuiltinSshIntegration::forwardOnlyJumpConnectionTest()
{
    if (!ready_)
        QSKIP("sshd 未就绪");
    if (QStandardPaths::findExecutable(QStringLiteral("ssh")).isEmpty())
        QSKIP("未找到系统 ssh 客户端");

    const QString knownHosts = dir_.filePath(QStringLiteral("known_hosts_forward_only"));
    {
        QFile file(knownHosts);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        for (const int port : {forwardOnlyPort_, targetPort_}) {
            for (const QString &name : {QStringLiteral("host_ed25519.pub"),
                                        QStringLiteral("host_rsa.pub")}) {
                QFile pub(dir_.filePath(name));
                QVERIFY(pub.open(QIODevice::ReadOnly));
                const QStringList parts = QString::fromLatin1(pub.readAll()).split(
                    QRegularExpression(QStringLiteral("\\s+")), ZETTY_SKIP_EMPTY_PARTS);
                if (parts.size() < 2)
                    continue;
                file.write(QStringLiteral("[127.0.0.1]:%1 %2 %3\n")
                               .arg(port)
                               .arg(parts.at(0), parts.at(1))
                               .toUtf8());
            }
        }
    }
    ScopedEnvironmentValue knownHostsEnv("ZETTY_KNOWN_HOSTS",
                                         QFile::encodeName(knownHosts));

    JumpHost jump;
    jump.id = QStringLiteral("forward-only-jump");
    jump.name = QStringLiteral("仅转发跳板");
    jump.host = QStringLiteral("127.0.0.1");
    jump.user = user_;
    jump.port = forwardOnlyPort_;
    jump.identityFile = identityFile_;
    jump.authMethod = SshAuthMethod::PublicKey;

    SshProfile profile;
    profile.id = QStringLiteral("forward-only-target");
    profile.name = QStringLiteral("目标");
    profile.host = QStringLiteral("127.0.0.1");
    profile.user = user_;
    profile.port = targetPort_;
    profile.identityFile = identityFile_;
    profile.authMethod = SshAuthMethod::PublicKey;
    profile.backend = SshBackend::OpenSsh;
    profile.jumpHostIds = QStringList{jump.id};

    AppConfigData config;
    config.jumpHosts = {jump};
    config.profiles = {profile};
    config.ssh.connectTimeout = 8;

    SshConnectionTester tester;
    QSignalSpy spy(&tester, &SshConnectionTester::finished);
    tester.testProfile(profile, config);
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 30000);
    QVERIFY2(spy.at(0).at(0).toBool(), qPrintable(spy.at(0).at(2).toString()));
    QVERIFY(!spy.at(0).at(1).toBool());
    const SshConnectionDiagnosticList diagnostics = tester.diagnostics();
    QCOMPARE(diagnostics.size(), 2);
    QCOMPARE(diagnostics.at(0).state, SshConnectionState::Succeeded);
    QCOMPARE(diagnostics.at(0).stage, SshConnectionStage::Tunnel);
    QCOMPARE(diagnostics.at(1).state, SshConnectionState::Succeeded);
    QCOMPARE(diagnostics.at(1).stage, SshConnectionStage::Ready);

    SshConnectionTester jumpTester;
    QSignalSpy jumpSpy(&jumpTester, &SshConnectionTester::finished);
    jumpTester.testJumpHost(jump, config);
    QTRY_COMPARE_WITH_TIMEOUT(jumpSpy.count(), 1, 30000);
    QVERIFY2(jumpSpy.at(0).at(0).toBool(), qPrintable(jumpSpy.at(0).at(2).toString()));
    QCOMPARE(jumpTester.diagnostics().size(), 1);
    QCOMPARE(jumpTester.diagnostics().at(0).state, SshConnectionState::Succeeded);
    QCOMPARE(jumpTester.diagnostics().at(0).stage, SshConnectionStage::Ready);
    QVERIFY(jumpSpy.at(0).at(2).toString().contains(QStringLiteral("未执行远端命令")));
}

void TestBuiltinSshIntegration::tunnelManagerForwardsToTarget()
{
    if (!ready_)
        QSKIP("sshd 未就绪");
    if (QStandardPaths::findExecutable(QStringLiteral("ssh")).isEmpty())
        QSKIP("未找到系统 ssh 客户端");

    const QString knownHosts = dir_.filePath(QStringLiteral("known_hosts_tunnel"));
    QVERIFY(writeKnownHostsForPorts(knownHosts, dir_.path(), {targetPort_}));
    ScopedEnvironmentValue knownHostsEnv("ZETTY_KNOWN_HOSTS",
                                         QFile::encodeName(knownHosts));

    SshProfile profile;
    profile.id = QStringLiteral("tunnel-target");
    profile.name = QStringLiteral("隧道目标");
    profile.host = QStringLiteral("127.0.0.1");
    profile.user = user_;
    profile.port = targetPort_;
    profile.identityFile = identityFile_;
    profile.authMethod = SshAuthMethod::PublicKey;
    profile.backend = SshBackend::OpenSsh;
    SshSettings settings;
    settings.connectTimeout = 8;
    settings.keepAlive = false;

    SshTunnelManager manager;
    const int localPort = reservePort();
    QVERIFY(localPort > 0);
    SshTunnel local;
    local.id = QStringLiteral("local");
    local.name = QStringLiteral("本地");
    local.profileId = profile.id;
    local.type = TunnelType::Local;
    local.listenAddress = QStringLiteral("127.0.0.1");
    local.listenPort = localPort;
    local.targetHost = QStringLiteral("127.0.0.1");
    local.targetPort = targetPort_;
    QString error;
    QVERIFY2(manager.startTunnel(local, profile, {}, settings, &error),
             qPrintable(error));
    QElapsedTimer timer;
    timer.start();
    QByteArray banner;
    while (timer.elapsed() < 10000 && !banner.startsWith("SSH-")) {
        if (!readSshBanner(localPort, &banner))
            QTest::qWait(100);
    }
    QVERIFY2(banner.startsWith("SSH-"), "本地隧道没有转发到目标 SSH 服务");
    QVERIFY(manager.isActive(local.id));

    SshTunnel conflict = local;
    conflict.id = QStringLiteral("local-conflict");
    conflict.name = QStringLiteral("冲突");
    QVERIFY2(manager.startTunnel(conflict, profile, {}, settings, &error),
             qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(
        manager.state(conflict.id) == SshTunnelManager::State::Failed, 10000);
    QVERIFY2(manager.lastError(conflict.id).contains(QStringLiteral("已被占用")),
             qPrintable(manager.lastError(conflict.id)));
    QVERIFY(!manager.needsInteractiveAuthentication(conflict.id));
    manager.stopTunnel(local.id);
    QCOMPARE(manager.state(local.id), SshTunnelManager::State::Stopped);
    QTRY_VERIFY_WITH_TIMEOUT(!portAcceptsConnections(localPort), 5000);

    const int remotePort = reservePort();
    QVERIFY(remotePort > 0);
    SshTunnel remote;
    remote.id = QStringLiteral("remote");
    remote.name = QStringLiteral("远程");
    remote.profileId = profile.id;
    remote.type = TunnelType::Remote;
    remote.listenAddress = QStringLiteral("127.0.0.1");
    remote.listenPort = remotePort;
    remote.targetHost = QStringLiteral("127.0.0.1");
    remote.targetPort = targetPort_;
    QVERIFY2(manager.startTunnel(remote, profile, {}, settings, &error),
             qPrintable(error));
    timer.restart();
    QByteArray remoteBanner;
    while (timer.elapsed() < 10000 && !remoteBanner.startsWith("SSH-")) {
        if (!readSshBanner(remotePort, &remoteBanner))
            QTest::qWait(100);
    }
    QVERIFY2(remoteBanner.startsWith("SSH-"), "远程隧道没有转发到目标 SSH 服务");
    SshTunnel remoteConflict = remote;
    remoteConflict.id = QStringLiteral("remote-conflict");
    remoteConflict.name = QStringLiteral("远程冲突");
    QVERIFY2(manager.startTunnel(remoteConflict, profile, {}, settings, &error),
             qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(
        manager.state(remoteConflict.id) == SshTunnelManager::State::Failed, 10000);
    QVERIFY2(manager.lastError(remoteConflict.id).contains(QStringLiteral("远端端口")),
             qPrintable(manager.lastError(remoteConflict.id)));
    QVERIFY(!manager.needsInteractiveAuthentication(remoteConflict.id));
    manager.stopTunnel(remote.id);
    QCOMPARE(manager.state(remote.id), SshTunnelManager::State::Stopped);
    QTRY_VERIFY_WITH_TIMEOUT(!portAcceptsConnections(remotePort), 5000);

    const int socksPort = reservePort();
    QVERIFY(socksPort > 0);
    SshTunnel dynamic;
    dynamic.id = QStringLiteral("dynamic");
    dynamic.name = QStringLiteral("SOCKS");
    dynamic.profileId = profile.id;
    dynamic.type = TunnelType::Dynamic;
    dynamic.listenAddress = QStringLiteral("127.0.0.1");
    dynamic.listenPort = socksPort;
    QVERIFY2(manager.startTunnel(dynamic, profile, {}, settings, &error),
             qPrintable(error));
    timer.restart();
    bool socksOk = false;
    while (timer.elapsed() < 10000 && !socksOk) {
        socksOk = socksGreetingWorks(socksPort);
        if (!socksOk)
            QTest::qWait(100);
    }
    QVERIFY2(socksOk, "动态隧道没有启动 SOCKS 监听");
    manager.stopTunnel(dynamic.id);
    QCOMPARE(manager.state(dynamic.id), SshTunnelManager::State::Stopped);
}

void TestBuiltinSshIntegration::builtinTunnelManagerForwardsToTarget()
{
    if (!ready_)
        QSKIP("sshd 未就绪");

    const QString knownHosts = dir_.filePath(QStringLiteral("known_hosts_builtin_tunnel"));
    QVERIFY(writeKnownHostsForPorts(knownHosts, dir_.path(), {targetPort_}));
    ScopedEnvironmentValue knownHostsEnv("ZETTY_KNOWN_HOSTS",
                                         QFile::encodeName(knownHosts));

    SshProfile profile;
    profile.id = QStringLiteral("builtin-tunnel-target");
    profile.name = QStringLiteral("内置隧道目标");
    profile.host = QStringLiteral("127.0.0.1");
    profile.user = user_;
    profile.port = targetPort_;
    profile.identityFile = identityFile_;
    profile.authMethod = SshAuthMethod::PublicKey;
    profile.backend = SshBackend::Builtin;
    AppConfigData config;
    config.profiles.append(profile);
    config.ssh.connectTimeout = 8;
    config.ssh.keepAlive = false;

    SshTunnelManager manager;
    QVector<SshPromptRequest> prompts;
    manager.setPromptHandler([&prompts](const SshPromptRequest &request) {
        prompts.append(request);
        SshPromptResponse response;
        if (request.type == SshPromptRequest::Type::HostKeyUnknown) {
            response.accepted = true;
            response.remember = true;
        } else if (request.type == SshPromptRequest::Type::SocksPassword) {
            response.accepted = true;
            response.secret = QStringLiteral("socks-password");
        }
        return response;
    });
    const int localPort = reservePort();
    QVERIFY(localPort > 0);
    SshTunnel local;
    local.id = QStringLiteral("builtin-local");
    local.name = QStringLiteral("内置本地");
    local.profileId = profile.id;
    local.type = TunnelType::Local;
    local.listenAddress = QStringLiteral("127.0.0.1");
    local.listenPort = localPort;
    local.targetHost = QStringLiteral("127.0.0.1");
    local.targetPort = targetPort_;
    QString error;
    QVERIFY2(manager.startTunnel(local, config, &error), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(
        manager.state(local.id) == SshTunnelManager::State::Running, 15000);
    QElapsedTimer timer;
    timer.start();
    QByteArray banner;
    while (timer.elapsed() < 10000 && !banner.startsWith("SSH-")) {
        if (!readSshBanner(localPort, &banner))
            QTest::qWait(100);
    }
    QVERIFY2(banner.startsWith("SSH-"), "内置本地隧道没有转发到目标 SSH 服务");

    const int extra1 = connectLoopback(localPort, 2000);
    const int extra2 = connectLoopback(localPort, 2000);
    QVERIFY(extra1 >= 0 && extra2 >= 0);
    const bool extra1Ok = readBannerFromFd(extra1);
    const bool extra2Ok = readBannerFromFd(extra2);
    ::close(extra1);
    ::close(extra2);
    QVERIFY2(extra1Ok && extra2Ok, "内置本地隧道未同时转发多个连接");

    SshTunnel conflict = local;
    conflict.id = QStringLiteral("builtin-local-conflict");
    conflict.name = QStringLiteral("内置本地冲突");
    QVERIFY2(manager.startTunnel(conflict, config, &error), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(
        manager.state(conflict.id) == SshTunnelManager::State::Failed, 10000);
    QVERIFY2(manager.lastError(conflict.id).contains(QStringLiteral("已被占用")),
             qPrintable(manager.lastError(conflict.id)));
    manager.stopTunnel(local.id);
    QCOMPARE(manager.state(local.id), SshTunnelManager::State::Stopped);

    const int remotePort = reservePort();
    QVERIFY(remotePort > 0);
    SshTunnel remote;
    remote.id = QStringLiteral("builtin-remote");
    remote.name = QStringLiteral("内置远程");
    remote.profileId = profile.id;
    remote.type = TunnelType::Remote;
    remote.listenAddress = QStringLiteral("127.0.0.1");
    remote.listenPort = remotePort;
    remote.targetHost = QStringLiteral("127.0.0.1");
    remote.targetPort = targetPort_;
    QVERIFY2(manager.startTunnel(remote, config, &error), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(
        manager.state(remote.id) == SshTunnelManager::State::Running, 15000);
    timer.restart();
    QByteArray remoteBanner;
    while (timer.elapsed() < 10000 && !remoteBanner.startsWith("SSH-")) {
        if (!readSshBanner(remotePort, &remoteBanner))
            QTest::qWait(100);
    }
    QVERIFY2(remoteBanner.startsWith("SSH-"), "内置远程隧道没有转发到目标 SSH 服务");

    SshTunnel remoteConflict = remote;
    remoteConflict.id = QStringLiteral("builtin-remote-conflict");
    remoteConflict.name = QStringLiteral("内置远程冲突");
    QVERIFY2(manager.startTunnel(remoteConflict, config, &error), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(
        manager.state(remoteConflict.id) == SshTunnelManager::State::Failed, 10000);
    QVERIFY2(manager.lastError(remoteConflict.id).contains(QStringLiteral("远端端口")),
             qPrintable(manager.lastError(remoteConflict.id)));
    manager.stopTunnel(remote.id);

    const int socksPort = reservePort();
    QVERIFY(socksPort > 0);
    SshTunnel dynamic;
    dynamic.id = QStringLiteral("builtin-dynamic");
    dynamic.name = QStringLiteral("内置 SOCKS");
    dynamic.profileId = profile.id;
    dynamic.type = TunnelType::Dynamic;
    dynamic.listenAddress = QStringLiteral("127.0.0.1");
    dynamic.listenPort = socksPort;
    QVERIFY2(manager.startTunnel(dynamic, config, &error), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(
        manager.state(dynamic.id) == SshTunnelManager::State::Running, 15000);
    timer.restart();
    bool socksOk = false;
    while (timer.elapsed() < 10000 && !socksOk) {
        socksOk = socksGreetingWorks(socksPort)
            && socksForwardingWorks(socksPort, targetPort_)
            && socksDomainForwardingWorks(socksPort, targetPort_);
        if (!socksOk)
            QTest::qWait(100);
    }
    QVERIFY2(socksOk, "内置动态隧道没有完成 SOCKS 握手和转发");
    QVERIFY2(socksNoAuthOnly(socksPort), "内置动态隧道应只接受 SOCKS5 无认证方式");
    manager.stopTunnel(dynamic.id);
    QCOMPARE(manager.state(dynamic.id), SshTunnelManager::State::Stopped);
    QTRY_VERIFY_WITH_TIMEOUT(!portAcceptsConnections(socksPort), 5000);

    const int authPort = reservePort();
    QVERIFY(authPort > 0);
    SshTunnel authenticated = dynamic;
    authenticated.id = QStringLiteral("builtin-dynamic-auth");
    authenticated.name = QStringLiteral("内置 SOCKS 认证");
    authenticated.listenPort = authPort;
    authenticated.socksUsername = QStringLiteral("proxy-user");
    prompts.clear();
    QVERIFY2(manager.startTunnel(authenticated, config, &error), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(
        manager.state(authenticated.id) == SshTunnelManager::State::Running, 15000);
    bool sawSocksPrompt = false;
    for (const SshPromptRequest &request : prompts) {
        if (request.type == SshPromptRequest::Type::SocksPassword) {
            sawSocksPrompt = true;
            QCOMPARE(request.vaultKey,
                     QStringLiteral("tunnel:builtin-dynamic-auth:socks-password"));
            QCOMPARE(request.user, QStringLiteral("proxy-user"));
            QCOMPARE(request.host, QStringLiteral("127.0.0.1"));
            QCOMPARE(request.port, authPort);
        }
    }
    QVERIFY2(sawSocksPrompt, "内置 SOCKS5 认证没有触发密码提示");
    QVERIFY2(socksAuthForwardingWorks(authPort, targetPort_,
                                      QByteArrayLiteral("proxy-user"),
                                      QByteArrayLiteral("socks-password")),
             "内置 SOCKS5 用户名/密码认证转发失败");
    QVERIFY2(socksAuthRejectsWrongPassword(authPort, QByteArrayLiteral("proxy-user"),
                                           QByteArrayLiteral("wrong-password")),
             "内置 SOCKS5 未拒绝错误密码");
    QVERIFY2(socksAuthRequiresUserPass(authPort),
             "内置 SOCKS5 认证未拒绝只提供无认证方式的客户端");
    manager.stopTunnel(authenticated.id);
    QCOMPARE(manager.state(authenticated.id), SshTunnelManager::State::Stopped);
    QTRY_VERIFY_WITH_TIMEOUT(!portAcceptsConnections(authPort), 5000);

    const QString emptyKnownHosts =
        dir_.filePath(QStringLiteral("known_hosts_builtin_tunnel_prompt"));
    {
        QFile file(emptyKnownHosts);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.close();
    }
    {
        ScopedEnvironmentValue emptyKnownHostsEnv("ZETTY_KNOWN_HOSTS",
                                                  QFile::encodeName(emptyKnownHosts));
        const int promptPort = reservePort();
        QVERIFY(promptPort > 0);
        SshTunnel prompted = local;
        prompted.id = QStringLiteral("builtin-tunnel-prompt");
        prompted.name = QStringLiteral("内置提示测试");
        prompted.listenPort = promptPort;
        QVERIFY2(manager.startTunnel(prompted, config, &error), qPrintable(error));
        QTRY_VERIFY_WITH_TIMEOUT(
            manager.state(prompted.id) == SshTunnelManager::State::Running, 15000);
        bool sawHostKeyPrompt = false;
        for (const SshPromptRequest &request : prompts) {
            if (request.type == SshPromptRequest::Type::HostKeyUnknown) {
                sawHostKeyPrompt = true;
                break;
            }
        }
        QVERIFY2(sawHostKeyPrompt, "内置隧道没有通过隧道管理器使用主机密钥提示");
        manager.stopTunnel(prompted.id);
    }
}

void TestBuiltinSshIntegration::sftpOperations()
{
    if (!ready_)
        QSKIP("sshd 未就绪");
    BuiltinSshPlan plan = makePlan(
        dir_.filePath(QStringLiteral("known_hosts_sftp")), {},
        BuiltinSshHop{QStringLiteral("profile-sftp"), QStringLiteral("目标"),
                      QStringLiteral("127.0.0.1"), user_, identityFile_,
                      SshAuthMethod::PublicKey, QString(), targetPort_});
    BuiltinSshBackend backend;
    backend.setPromptHandler([](const SshPromptRequest &request) {
        SshPromptResponse response;
        if (request.type == SshPromptRequest::Type::HostKeyUnknown) {
            response.accepted = true;
            response.remember = true;
        }
        return response;
    });

    QSignalSpy readySpy(&backend, &BuiltinSshBackend::sftpReady);
    QSignalSpy transferSpy(&backend, &BuiltinSshBackend::sftpTransferFinished);
    QSignalSpy operationSpy(&backend, &BuiltinSshBackend::sftpOperationFinished);
    QSignalSpy resolveSpy(&backend, &BuiltinSshBackend::sftpPathResolved);
    QVERIFY(backend.startSftp(plan));
    QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 1, 30000);
    const QString home = readySpy.at(0).at(0).toString();
    QVERIFY(home.startsWith(QLatin1Char('/')));

    QString listedPath;
    SftpEntryList listedEntries;
    QString listedError;
    QObject::connect(&backend, &BuiltinSshBackend::sftpDirectoryListed,
                     [&](const QString &path, const SftpEntryList &entries,
                         const QString &error) {
                         listedPath = path;
                         listedEntries = entries;
                         listedError = error;
                     });
    backend.listSftpDirectory(home);
    QTRY_VERIFY_WITH_TIMEOUT(listedPath == home, 10000);
    QVERIFY2(listedError.isEmpty(), qPrintable(listedError));

    QTemporaryDir transferDir;
    QVERIFY(transferDir.isValid());
    const QString localFile = transferDir.filePath(QStringLiteral("upload.txt"));
    const QByteArray content = QByteArrayLiteral("zetty sftp test content\n");
    {
        QFile file(localFile);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write(content), content.size());
    }
    const QString remoteFile = transferDir.filePath(QStringLiteral("zetty-sftp-test.txt"));
    backend.uploadSftpFile(localFile, remoteFile);
    QTRY_VERIFY_WITH_TIMEOUT(transferSpy.count() == 1, 15000);
    QVERIFY2(transferSpy.at(0).at(0).toBool(),
             qPrintable(transferSpy.at(0).at(3).toString()));

    const QString hiddenRemoteFile =
        transferDir.filePath(QStringLiteral(".zetty-hidden-listing-file"));
    const QString hiddenRemoteDir =
        transferDir.filePath(QStringLiteral(".zetty-hidden-listing-dir"));
    {
        QFile file(hiddenRemoteFile);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("hidden");
    }
    QVERIFY(QDir().mkpath(hiddenRemoteDir));
    const QString listedDirectoryTarget =
        transferDir.filePath(QStringLiteral("listed-dir-target"));
    const QString listedDirectoryLink =
        transferDir.filePath(QStringLiteral("listed-dir-link"));
    QVERIFY(QDir().mkpath(listedDirectoryTarget));
    QVERIFY(QFile::link(listedDirectoryTarget, listedDirectoryLink));

    listedPath.clear();
    listedEntries.clear();
    listedError.clear();
    backend.listSftpDirectory(transferDir.path());
    QTRY_VERIFY_WITH_TIMEOUT(listedPath == transferDir.path(), 10000);
    QVERIFY2(listedError.isEmpty(), qPrintable(listedError));
    bool found = false;
    bool hiddenFileFound = false;
    bool hiddenDirFound = false;
    bool symlinkDirFound = false;
    for (const SftpEntry &entry : listedEntries) {
        if (entry.name == QStringLiteral("zetty-sftp-test.txt")) {
            found = true;
            QCOMPARE(entry.size, static_cast<quint64>(content.size()));
            QVERIFY(!entry.isDirectory);
        } else if (entry.name == QFileInfo(hiddenRemoteFile).fileName()) {
            hiddenFileFound = true;
            QVERIFY(!entry.isDirectory);
        } else if (entry.name == QFileInfo(hiddenRemoteDir).fileName()) {
            hiddenDirFound = true;
            QVERIFY(entry.isDirectory);
        } else if (entry.name == QFileInfo(listedDirectoryLink).fileName()) {
            symlinkDirFound = true;
            QVERIFY(entry.isSymlink);
            QVERIFY(entry.isDirectory);
        }
    }
    QVERIFY(found);
    QVERIFY(hiddenFileFound);
    QVERIFY(hiddenDirFound);
    QVERIFY(symlinkDirFound);
    listedPath.clear();
    listedEntries.clear();
    listedError.clear();
    backend.listSftpDirectory(transferDir.path(), false);
    QTRY_VERIFY_WITH_TIMEOUT(listedPath == transferDir.path(), 10000);
    QVERIFY2(listedError.isEmpty(), qPrintable(listedError));
    bool unresolvedSymlinkDirFound = false;
    for (const SftpEntry &entry : listedEntries) {
        if (entry.name == QFileInfo(listedDirectoryLink).fileName()) {
            unresolvedSymlinkDirFound = true;
            QVERIFY(entry.isSymlink);
            QVERIFY(!entry.isDirectory);
        }
    }
    QVERIFY(unresolvedSymlinkDirFound);
    backend.resolveSftpPath(listedDirectoryLink);
    QTRY_COMPARE_WITH_TIMEOUT(resolveSpy.count(), 1, 10000);
    QCOMPARE(resolveSpy.at(0).at(0).toString(), listedDirectoryLink);
    QVERIFY(resolveSpy.at(0).at(1).toBool());
    QVERIFY(resolveSpy.at(0).at(2).toString().isEmpty());
    QVERIFY(QFile::remove(hiddenRemoteFile));
    QVERIFY(QDir().rmdir(hiddenRemoteDir));
    QVERIFY(QFile::remove(listedDirectoryLink));
    QVERIFY(QDir().rmdir(listedDirectoryTarget));

    const QString downloadPath = transferDir.filePath(QStringLiteral("download.txt"));
    backend.downloadSftpFile(remoteFile, downloadPath);
    QTRY_VERIFY_WITH_TIMEOUT(transferSpy.count() == 2, 15000);
    QVERIFY2(transferSpy.at(1).at(0).toBool(),
             qPrintable(transferSpy.at(1).at(3).toString()));
    {
        QFile file(downloadPath);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), content);
    }

    const QByteArray updatedContent = QByteArrayLiteral("zetty sftp updated content\n");
    {
        QFile file(localFile);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write(updatedContent), updatedContent.size());
    }
    QVERIFY(QFile::setPermissions(remoteFile, QFileDevice::ReadOwner
                                                    | QFileDevice::WriteOwner));
    QCOMPARE(QFileInfo(remoteFile).permissions(),
             QFileDevice::ReadOwner | QFileDevice::WriteOwner
                 | QFileDevice::ReadUser | QFileDevice::WriteUser);
    backend.uploadSftpFile(localFile, remoteFile);
    QTRY_VERIFY_WITH_TIMEOUT(transferSpy.count() == 3, 15000);
    QVERIFY2(!transferSpy.at(2).at(0).toBool(),
             "未确认覆盖时不应替换远端文件");
    QCOMPARE(fileContents(remoteFile), content);
    backend.uploadSftpFile(localFile, remoteFile, true);
    QTRY_VERIFY_WITH_TIMEOUT(transferSpy.count() == 4, 15000);
    const bool builtinOverwriteCommitted = transferSpy.at(3).at(0).toBool();
    QCOMPARE(fileContents(remoteFile),
             builtinOverwriteCommitted ? updatedContent : content);
    QCOMPARE(QFileInfo(remoteFile).permissions(),
             QFileDevice::ReadOwner | QFileDevice::WriteOwner
                 | QFileDevice::ReadUser | QFileDevice::WriteUser);
    const QByteArray remoteContent = fileContents(remoteFile);

    {
        QFile file(downloadPath);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write("previous download"), qint64(17));
    }
    backend.downloadSftpFile(remoteFile, downloadPath);
    QTRY_VERIFY_WITH_TIMEOUT(transferSpy.count() == 5, 15000);
    QVERIFY2(!transferSpy.at(4).at(0).toBool(),
             "未确认覆盖时不应替换本地文件");
    QCOMPARE(fileContents(downloadPath), QByteArray("previous download"));
    backend.downloadSftpFile(remoteFile, downloadPath, true);
    QTRY_VERIFY_WITH_TIMEOUT(transferSpy.count() == 6, 15000);
    QVERIFY2(transferSpy.at(5).at(0).toBool(),
             qPrintable(transferSpy.at(5).at(3).toString()));
    QCOMPARE(fileContents(downloadPath), remoteContent);
    QTRY_VERIFY_WITH_TIMEOUT(!hasTransferTempFiles(transferDir.path()), 10000);

    const QString linkTarget = transferDir.filePath(QStringLiteral("link-target.txt"));
    const QString remoteLink = transferDir.filePath(QStringLiteral("zetty-sftp-link"));
    {
        QFile file(linkTarget);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("link-target-content");
    }
    QVERIFY(QFile::link(linkTarget, remoteLink));
    backend.uploadSftpFile(localFile, remoteLink, true);
    QTRY_VERIFY_WITH_TIMEOUT(transferSpy.count() == 7, 15000);
    QVERIFY(!transferSpy.at(6).at(0).toBool());
    QVERIFY(QFileInfo(remoteLink).isSymLink());
    QCOMPARE(fileContents(linkTarget), QByteArray("link-target-content"));
    QVERIFY(QFile::remove(remoteLink));
    QVERIFY(QFile::remove(linkTarget));

    const QString fifo = transferDir.filePath(QStringLiteral("upload-source.fifo"));
    QCOMPARE(::mkfifo(QFile::encodeName(fifo).constData(), 0600), 0);
    const QString fifoRemote = transferDir.filePath(QStringLiteral("fifo-target.txt"));
    backend.uploadSftpFile(fifo, fifoRemote);
    QTRY_VERIFY_WITH_TIMEOUT(transferSpy.count() == 8, 15000);
    QVERIFY(!transferSpy.at(7).at(0).toBool());
    QVERIFY(!QFileInfo::exists(fifoRemote));
    QVERIFY(QFile::remove(fifo));

    const QString remoteDirectory = transferDir.filePath(QStringLiteral("zetty-sftp-test-dir"));
    backend.createSftpDirectory(remoteDirectory);
    QTRY_VERIFY_WITH_TIMEOUT(operationSpy.count() == 1, 10000);
    QVERIFY2(operationSpy.at(0).at(1).toBool(),
             qPrintable(operationSpy.at(0).at(3).toString()));
    const QString renamedDirectory =
        transferDir.filePath(QStringLiteral("zetty-sftp-test-dir-renamed"));
    backend.renameSftpPath(remoteDirectory, renamedDirectory);
    QTRY_VERIFY_WITH_TIMEOUT(operationSpy.count() == 2, 10000);
    QCOMPARE(operationSpy.at(1).at(0).toString(), QStringLiteral("rename"));
    QVERIFY2(operationSpy.at(1).at(1).toBool(),
             qPrintable(operationSpy.at(1).at(3).toString()));
    QVERIFY(!QFileInfo::exists(remoteDirectory));
    QVERIFY(QFileInfo(renamedDirectory).isDir());
    backend.removeSftpDirectory(renamedDirectory);
    QTRY_VERIFY_WITH_TIMEOUT(operationSpy.count() == 3, 10000);
    QVERIFY2(operationSpy.at(2).at(1).toBool(),
             qPrintable(operationSpy.at(2).at(3).toString()));
    backend.removeSftpFile(remoteFile);
    QTRY_VERIFY_WITH_TIMEOUT(operationSpy.count() == 4, 10000);
    QVERIFY2(operationSpy.at(3).at(1).toBool(),
             qPrintable(operationSpy.at(3).at(3).toString()));

    const QString chmodFile = transferDir.filePath(QStringLiteral("zetty-chmod-test.txt"));
    {
        QFile file(chmodFile);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("chmod");
    }
    backend.chmodSftpPath(chmodFile, 0750);
    QTRY_VERIFY_WITH_TIMEOUT(operationSpy.count() == 5, 10000);
    QCOMPARE(operationSpy.at(4).at(0).toString(), QStringLiteral("chmod"));
    QVERIFY2(operationSpy.at(4).at(1).toBool(),
             qPrintable(operationSpy.at(4).at(3).toString()));
    QCOMPARE(QFileInfo(chmodFile).permissions(),
             QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
                 | QFileDevice::ReadUser | QFileDevice::WriteUser | QFileDevice::ExeUser
                 | QFileDevice::ReadGroup | QFileDevice::ExeGroup);
    QVERIFY(QFile::remove(chmodFile));

    const QString largeRemote = transferDir.filePath(QStringLiteral("zetty-cancel-large.bin"));
    {
        QFile file(largeRemote);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QVERIFY(file.resize(32 * 1024 * 1024));
    }
    const QString cancelDownload = transferDir.filePath(QStringLiteral("canceled-download.bin"));
    bool cancelRequested = false;
    const int transferCountBeforeCancel = transferSpy.count();
    const QMetaObject::Connection cancelConnection = connect(
        &backend, &BuiltinSshBackend::sftpTransferProgress, &backend,
        [&](const QString &, const QString &, qint64, qint64) {
            if (!cancelRequested) {
                cancelRequested = true;
                backend.cancelSftpTransfers();
            }
        });
    backend.downloadSftpFile(largeRemote, cancelDownload, false);
    QTRY_VERIFY_WITH_TIMEOUT(cancelRequested, 10000);
    QTRY_VERIFY_WITH_TIMEOUT(transferSpy.count() > transferCountBeforeCancel, 15000);
    QVERIFY(!transferSpy.last().at(0).toBool());
    QVERIFY(transferSpy.last().at(3).toString().contains(QStringLiteral("传输已取消")));
    disconnect(cancelConnection);
    QVERIFY(QFile::remove(largeRemote));
    QVERIFY(!QFileInfo::exists(cancelDownload));

    const QString uploadSource = transferDir.filePath(QStringLiteral("zetty-cancel-upload.bin"));
    {
        QFile file(uploadSource);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QVERIFY(file.resize(32 * 1024 * 1024));
    }
    const QString cancelUploadTarget =
        transferDir.filePath(QStringLiteral("zetty-cancel-upload-target.bin"));
    bool uploadCancelRequested = false;
    const int uploadTransferCountBeforeCancel = transferSpy.count();
    const QMetaObject::Connection uploadCancelConnection = connect(
        &backend, &BuiltinSshBackend::sftpTransferProgress, &backend,
        [&](const QString &, const QString &, qint64, qint64) {
            if (!uploadCancelRequested) {
                uploadCancelRequested = true;
                backend.cancelSftpTransfers();
            }
        });
    backend.uploadSftpFile(uploadSource, cancelUploadTarget);
    QTRY_VERIFY_WITH_TIMEOUT(uploadCancelRequested, 10000);
    QTRY_VERIFY_WITH_TIMEOUT(transferSpy.count() > uploadTransferCountBeforeCancel, 15000);
    QVERIFY(!transferSpy.last().at(0).toBool());
    QVERIFY(transferSpy.last().at(3).toString().contains(QStringLiteral("传输已取消")));
    disconnect(uploadCancelConnection);
    QVERIFY(QFile::remove(uploadSource));
    QVERIFY(!QFileInfo::exists(cancelUploadTarget));
    QTRY_VERIFY_WITH_TIMEOUT(!hasTransferTempFiles(transferDir.path()), 10000);

    backend.stop();
    QTRY_VERIFY_WITH_TIMEOUT(!backend.isRunning(), 5000);
}

void TestBuiltinSshIntegration::sftpRetriesFailedTransfers()
{
    if (!ready_)
        QSKIP("sshd 未就绪");
    BuiltinSshPlan plan = makePlan(
        dir_.filePath(QStringLiteral("known_hosts_sftp_retry")), {},
        BuiltinSshHop{QStringLiteral("profile-sftp-retry"), QStringLiteral("目标"),
                      QStringLiteral("127.0.0.1"), user_, identityFile_,
                      SshAuthMethod::PublicKey, QString(), targetPort_});
    BuiltinSshBackend backend;
    backend.setPromptHandler([](const SshPromptRequest &request) {
        SshPromptResponse response;
        if (request.type == SshPromptRequest::Type::HostKeyUnknown)
            response.accepted = true;
        return response;
    });

    QSignalSpy readySpy(&backend, &BuiltinSshBackend::sftpReady);
    QSignalSpy transferSpy(&backend, &BuiltinSshBackend::sftpTransferFinished);
    QSignalSpy retrySpy(&backend, &BuiltinSshBackend::sftpTransferRetrying);
    QVERIFY(backend.startSftp(plan));
    QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 1, 30000);

    QTemporaryDir transferDir;
    QVERIFY(transferDir.isValid());
    const QString missingDir = transferDir.filePath(QStringLiteral("missing-dir"));
    const QString downloadPath = transferDir.filePath(QStringLiteral("download.txt"));
    backend.downloadSftpFile(QDir(missingDir).filePath(QStringLiteral("remote.txt")),
                             downloadPath, false);
    QTRY_COMPARE_WITH_TIMEOUT(transferSpy.count(), 1, 15000);
    QVERIFY(!transferSpy.at(0).at(0).toBool());
    QCOMPARE(retrySpy.count(), 2);
    QCOMPARE(retrySpy.at(0).at(2).toInt(), 1);
    QCOMPARE(retrySpy.at(0).at(3).toInt(), 2);
    QCOMPARE(retrySpy.at(1).at(2).toInt(), 2);
    QVERIFY(!QFileInfo::exists(downloadPath));

    const QString uploadSource = transferDir.filePath(QStringLiteral("upload.txt"));
    {
        QFile file(uploadSource);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write("retry upload"), qint64(12));
    }
    const QString uploadTarget = QDir(missingDir).filePath(QStringLiteral("upload.txt"));
    backend.uploadSftpFile(uploadSource, uploadTarget, false);
    QTRY_COMPARE_WITH_TIMEOUT(transferSpy.count(), 2, 15000);
    QVERIFY(!transferSpy.at(1).at(0).toBool());
    QCOMPARE(retrySpy.count(), 4);
    QCOMPARE(retrySpy.at(2).at(2).toInt(), 1);
    QCOMPARE(retrySpy.at(2).at(3).toInt(), 2);
    QCOMPARE(retrySpy.at(3).at(2).toInt(), 2);
    QVERIFY(!QFileInfo::exists(uploadTarget));
    QVERIFY(!hasTransferTempFiles(transferDir.path()));

    backend.stop();
    QTRY_VERIFY_WITH_TIMEOUT(!backend.isRunning(), 5000);
}

void TestBuiltinSshIntegration::sftpReconnectsAfterDisconnect()
{
    if (!ready_)
        QSKIP("sshd 未就绪");
    const QString knownHosts = dir_.filePath(QStringLiteral("known_hosts_sftp_reconnect_list"));
    QVERIFY(writeKnownHostsForPorts(knownHosts, dir_.path(), {targetPort_}));
    BuiltinSshPlan plan = makePlan(
        knownHosts, {},
        BuiltinSshHop{QStringLiteral("profile-sftp-reconnect"), QStringLiteral("目标"),
                      QStringLiteral("127.0.0.1"), user_, identityFile_,
                      SshAuthMethod::PublicKey,
                      QString(), targetPort_});
    SftpLaunchSpec spec;
    spec.builtinPlan = plan;
    spec.autoReconnect = true;
    spec.reconnectMaxAttempts = 5;
    spec.reconnectIntervalMs = 100;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy lost(client.get(), &SftpClient::connectionLost);
    QSignalSpy recovered(client.get(), &SftpClient::connectionRecovered);
    QSignalSpy scheduled(client.get(), &SftpClient::reconnectScheduled);
    QSignalSpy listed(client.get(), &SftpClient::directoryListed);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 30000);

    QVERIFY(restartTargetSshd(QStringLiteral("target-reconnect-list")));
    const SftpRequestId listId = client->listDirectory(QStringLiteral("/"), false);
    QVERIFY(listId != kInvalidSftpRequestId);
    QTRY_COMPARE_WITH_TIMEOUT(listed.count(), 1, 30000);
    QVERIFY2(listed.at(0).at(2).toString().isEmpty(),
             qPrintable(listed.at(0).at(2).toString()));
    QCOMPARE(listed.at(0).at(3).toULongLong(),
             static_cast<qulonglong>(listId));
    QCOMPARE(lost.count(), 1);
    QCOMPARE(recovered.count(), 1);
    QVERIFY(scheduled.count() >= 1);
    client->stop();
}

void TestBuiltinSshIntegration::sftpMkdirRecoversAfterDisconnect()
{
    if (!ready_)
        QSKIP("sshd 未就绪");
    const QString knownHosts = dir_.filePath(QStringLiteral("known_hosts_sftp_reconnect_mkdir"));
    QVERIFY(writeKnownHostsForPorts(knownHosts, dir_.path(), {targetPort_}));
    BuiltinSshPlan plan = makePlan(
        knownHosts, {},
        BuiltinSshHop{QStringLiteral("profile-sftp-mkdir-resume"), QStringLiteral("目标"),
                      QStringLiteral("127.0.0.1"), user_, identityFile_,
                      SshAuthMethod::PublicKey, QString(), targetPort_});
    SftpLaunchSpec spec;
    spec.builtinPlan = plan;
    spec.autoReconnect = true;
    spec.reconnectMaxAttempts = 5;
    spec.reconnectIntervalMs = 100;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy lost(client.get(), &SftpClient::connectionLost);
    QSignalSpy recovered(client.get(), &SftpClient::connectionRecovered);
    QSignalSpy scheduled(client.get(), &SftpClient::reconnectScheduled);
    QSignalSpy operations(client.get(), &SftpClient::operationFinished);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 30000);

    QTemporaryDir targetDir;
    QVERIFY(targetDir.isValid());
    const QString target = targetDir.filePath(QStringLiteral("created"));
    QVERIFY(restartTargetSshd(QStringLiteral("target-reconnect-mkdir")));
    const SftpRequestId mkdirId = client->createDirectory(target);
    QVERIFY(mkdirId != kInvalidSftpRequestId);
    QTRY_COMPARE_WITH_TIMEOUT(operations.count(), 1, 60000);
    QCOMPARE(operations.at(0).at(0).toString(), QStringLiteral("mkdir"));
    QVERIFY2(operations.at(0).at(1).toBool(),
             qPrintable(operations.at(0).at(3).toString()));
    QCOMPARE(operations.at(0).at(2).toString(), target);
    QCOMPARE(operations.at(0).at(4).toULongLong(),
             static_cast<qulonglong>(mkdirId));
    QCOMPARE(lost.count(), 1);
    QCOMPARE(recovered.count(), 1);
    QVERIFY(scheduled.count() >= 1);
    QVERIFY(QFileInfo(target).isDir());
    client->stop();
}

void TestBuiltinSshIntegration::sftpResumesUploadAfterDisconnect()
{
    if (!ready_)
        QSKIP("sshd 未就绪");
    const QString knownHosts = dir_.filePath(QStringLiteral("known_hosts_sftp_reconnect_upload"));
    QVERIFY(writeKnownHostsForPorts(knownHosts, dir_.path(), {targetPort_}));
    BuiltinSshPlan plan = makePlan(
        knownHosts, {},
        BuiltinSshHop{QStringLiteral("profile-sftp-resume"), QStringLiteral("目标"),
                      QStringLiteral("127.0.0.1"), user_, identityFile_,
                      SshAuthMethod::PublicKey,
                      QString(), targetPort_});
    SftpLaunchSpec spec;
    spec.builtinPlan = plan;
    spec.autoReconnect = true;
    spec.reconnectMaxAttempts = 5;
    spec.reconnectIntervalMs = 100;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy lost(client.get(), &SftpClient::connectionLost);
    QSignalSpy recovered(client.get(), &SftpClient::connectionRecovered);
    QSignalSpy scheduled(client.get(), &SftpClient::reconnectScheduled);
    QSignalSpy finished(client.get(), &SftpClient::transferFinished);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 30000);

    QTemporaryDir transferDir;
    QVERIFY(transferDir.isValid());
    const QString source = transferDir.filePath(QStringLiteral("source.bin"));
    const QString target = transferDir.filePath(QStringLiteral("target.bin"));
    {
        QFile file(source);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QByteArray block(64 * 1024, '\0');
        for (int i = 0; i < block.size(); ++i)
            block[i] = static_cast<char>((i % 251) + 1);
        for (int i = 0; i < 1024; ++i) {
            block[0] = static_cast<char>(i & 0xff);
            QCOMPARE(file.write(block), qint64(block.size()));
        }
    }
    bool dropped = false;
    bool restartOk = false;
    qint64 resumedOffset = -1;
    QObject::connect(
        client.get(), &SftpClient::transferProgress, client.get(),
        [&](const QString &, const QString &, qint64 done, qint64 total) {
            if (!dropped && done > 0 && done < total) {
                dropped = true;
                restartOk = restartTargetSshd(
                    QStringLiteral("target-reconnect-upload")) != nullptr;
            }
            if (recovered.count() > 0 && resumedOffset < 0)
                resumedOffset = done;
        });

    client->uploadFile(source, target, false);
    QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 60000);
    QVERIFY2(finished.at(0).at(0).toBool(),
             qPrintable(finished.at(0).at(3).toString()));
    QVERIFY(dropped);
    QVERIFY(restartOk);
    QCOMPARE(lost.count(), 1);
    QCOMPARE(recovered.count(), 1);
    QVERIFY(scheduled.count() >= 1);
    QVERIFY2(resumedOffset > 0, qPrintable(QString::number(resumedOffset)));
    QVERIFY(filesEqual(source, target));
    QVERIFY(!hasTransferTempFiles(transferDir.path()));
    client->stop();
}

void TestBuiltinSshIntegration::sftpResumesDownloadAfterDisconnect()
{
    if (!ready_)
        QSKIP("sshd 未就绪");
    const QString knownHosts = dir_.filePath(QStringLiteral("known_hosts_sftp_reconnect_download"));
    QVERIFY(writeKnownHostsForPorts(knownHosts, dir_.path(), {targetPort_}));
    BuiltinSshPlan plan = makePlan(
        knownHosts, {},
        BuiltinSshHop{QStringLiteral("profile-sftp-download-resume"), QStringLiteral("目标"),
                      QStringLiteral("127.0.0.1"), user_, identityFile_,
                      SshAuthMethod::PublicKey, QString(), targetPort_});
    SftpLaunchSpec spec;
    spec.builtinPlan = plan;
    spec.autoReconnect = true;
    spec.reconnectMaxAttempts = 5;
    spec.reconnectIntervalMs = 100;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy lost(client.get(), &SftpClient::connectionLost);
    QSignalSpy recovered(client.get(), &SftpClient::connectionRecovered);
    QSignalSpy scheduled(client.get(), &SftpClient::reconnectScheduled);
    QSignalSpy finished(client.get(), &SftpClient::transferFinished);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 30000);

    QTemporaryDir transferDir;
    QVERIFY(transferDir.isValid());
    const QString remote = transferDir.filePath(QStringLiteral("remote.bin"));
    const QString local = transferDir.filePath(QStringLiteral("local.bin"));
    {
        QFile file(remote);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QByteArray block(64 * 1024, '\0');
        for (int i = 0; i < block.size(); ++i)
            block[i] = static_cast<char>((i % 251) + 1);
        for (int i = 0; i < 1024; ++i) {
            block[0] = static_cast<char>(i & 0xff);
            QCOMPARE(file.write(block), qint64(block.size()));
        }
    }

    bool dropped = false;
    bool restartOk = false;
    qint64 resumedOffset = -1;
    QObject::connect(
        client.get(), &SftpClient::transferProgress, client.get(),
        [&](const QString &, const QString &, qint64 done, qint64 total) {
            if (!dropped && done > 0 && done < total) {
                dropped = true;
                restartOk = restartTargetSshd(
                    QStringLiteral("target-reconnect-download")) != nullptr;
            }
            if (recovered.count() > 0 && resumedOffset < 0)
                resumedOffset = done;
        });

    client->downloadFile(remote, local);
    QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 60000);
    QVERIFY2(finished.at(0).at(0).toBool(),
             qPrintable(finished.at(0).at(3).toString()));
    QVERIFY(dropped);
    QVERIFY(restartOk);
    QCOMPARE(lost.count(), 1);
    QCOMPARE(recovered.count(), 1);
    QVERIFY(scheduled.count() >= 1);
    QVERIFY2(resumedOffset > 0, qPrintable(QString::number(resumedOffset)));
    QVERIFY(filesEqual(remote, local));
    QVERIFY(!hasTransferTempFiles(transferDir.path()));
    client->stop();
}

void TestBuiltinSshIntegration::sftpCleansRemoteTempAfterManualReconnect()
{
    if (!ready_)
        QSKIP("sshd 未就绪");
    const QString knownHosts = dir_.filePath(QStringLiteral("known_hosts_sftp_cleanup"));
    QVERIFY(writeKnownHostsForPorts(knownHosts, dir_.path(), {targetPort_}));
    BuiltinSshPlan plan = makePlan(
        knownHosts, {},
        BuiltinSshHop{QStringLiteral("profile-sftp-cleanup"), QStringLiteral("目标"),
                      QStringLiteral("127.0.0.1"), user_, identityFile_,
                      SshAuthMethod::PublicKey, QString(), targetPort_});
    SftpLaunchSpec spec;
    spec.builtinPlan = plan;
    spec.autoReconnect = true;
    spec.reconnectMaxAttempts = 1;
    spec.reconnectIntervalMs = 500;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy lost(client.get(), &SftpClient::connectionLost);
    QSignalSpy recovered(client.get(), &SftpClient::connectionRecovered);
    QSignalSpy scheduled(client.get(), &SftpClient::reconnectScheduled);
    QSignalSpy closed(client.get(), &SftpClient::connectionClosed);
    QSignalSpy finished(client.get(), &SftpClient::transferFinished);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 30000);

    QTemporaryDir transferDir;
    QVERIFY(transferDir.isValid());
    const QString source = transferDir.filePath(QStringLiteral("cleanup-source.bin"));
    const QString target = transferDir.filePath(QStringLiteral("cleanup.bin"));
    {
        QFile file(source);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QByteArray block(64 * 1024, '\0');
        for (int i = 0; i < block.size(); ++i)
            block[i] = static_cast<char>((i % 251) + 1);
        for (int i = 0; i < 1024; ++i) {
            block[0] = static_cast<char>(i & 0xff);
            QCOMPARE(file.write(block), qint64(block.size()));
        }
    }

    bool dropped = false;
    QObject::connect(
        client.get(), &SftpClient::transferProgress, client.get(),
        [&](const QString &, const QString &, qint64 done, qint64 total) {
            if (!dropped && done > 0 && done < total) {
                dropped = true;
                stopTargetSshd();
            }
        });
    client->uploadFile(source, target, false);
    QTRY_COMPARE_WITH_TIMEOUT(closed.count(), 1, 60000);
    QVERIFY(dropped);
    QCOMPARE(finished.count(), 0);
    const QStringList remoteTempsBefore =
        QDir(transferDir.path()).entryList({QStringLiteral(".zetty-part-*")},
                                            QDir::Files | QDir::Hidden);
    QVERIFY(!remoteTempsBefore.isEmpty());
    QVERIFY(startTargetSshd(QStringLiteral("target-sftp-cleanup")));
    QVERIFY2(client->reconnect(&error), qPrintable(error));
    QTRY_COMPARE_WITH_TIMEOUT(recovered.count(), 1, 30000);
    QCOMPARE(lost.count(), 1);
    QVERIFY(scheduled.count() >= 1);
    QTRY_VERIFY_WITH_TIMEOUT(
        QDir(transferDir.path())
            .entryList({QStringLiteral(".zetty-part-*")}, QDir::Files | QDir::Hidden)
            .isEmpty(),
        10000);
    client->stop();
}

void TestBuiltinSshIntegration::systemSftpOperations()
{
    if (!ready_)
        QSKIP("sshd 未就绪");
    if (QStandardPaths::findExecutable(QStringLiteral("sftp")).isEmpty())
        QSKIP("未找到系统 sftp 客户端");

    const QString knownHosts = dir_.filePath(QStringLiteral("known hosts system"));
    {
        QFile file(knownHosts);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        for (const QString &name : {QStringLiteral("host_ed25519.pub"), QStringLiteral("host_rsa.pub")}) {
            QFile pub(dir_.filePath(name));
            QVERIFY(pub.open(QIODevice::ReadOnly));
            const QStringList parts = QString::fromLatin1(pub.readAll()).split(
                QRegularExpression(QStringLiteral("\\s+")), ZETTY_SKIP_EMPTY_PARTS);
            if (parts.size() < 2)
                continue;
            file.write(QStringLiteral("[127.0.0.1]:%1 %2 %3\n")
                           .arg(targetPort_)
                           .arg(parts.at(0), parts.at(1))
                           .toUtf8());
        }
    }

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.id = QStringLiteral("profile-system-sftp");
    spec.profile.name = QStringLiteral("目标");
    spec.profile.host = QStringLiteral("127.0.0.1");
    spec.profile.user = user_;
    spec.profile.port = targetPort_;
    spec.profile.identityFile = identityFile_;
    spec.profile.backend = SshBackend::OpenSsh;
    spec.sshSettings.connectTimeout = 8;
    spec.sshSettings.keepAlive = false;
    spec.knownHostsPath = knownHosts;

    std::unique_ptr<SftpClient> client(SftpClient::create(spec, SftpPromptHandler()));
    QVERIFY(client);
    QSignalSpy readySpy(client.get(), &SftpClient::ready);
    QSignalSpy transferSpy(client.get(), &SftpClient::transferFinished);
    QSignalSpy operationSpy(client.get(), &SftpClient::operationFinished);
    QString closedMessage;
    QObject::connect(client.get(), &SftpClient::connectionClosed,
                     [&](const QString &message) { closedMessage = message; });
    QString listedPath;
    SftpEntryList listedEntries;
    QString listedError;
    QObject::connect(client.get(), &SftpClient::directoryListed,
                     [&](const QString &path, const SftpEntryList &entries,
                         const QString &error) {
                         listedPath = path;
                         listedEntries = entries;
                         listedError = error;
                     });

    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 1 || !closedMessage.isEmpty(), 30000);
    QVERIFY2(closedMessage.isEmpty(), qPrintable(closedMessage));

    QTemporaryDir transferDir;
    QVERIFY(transferDir.isValid());
    const QString localFile = transferDir.filePath(QStringLiteral("system-upload.txt"));
    const QByteArray content = QByteArrayLiteral("zetty system sftp test\n");
    {
        QFile file(localFile);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write(content), content.size());
    }
    QVERIFY(QFile::setPermissions(localFile, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                               | QFileDevice::ReadGroup | QFileDevice::ReadOther));
    const QString remoteFile = transferDir.filePath(QStringLiteral("zetty-system-sftp-test.txt"));
    client->uploadFile(localFile, remoteFile);
    QTRY_VERIFY_WITH_TIMEOUT(transferSpy.count() == 1, 20000);
    QVERIFY2(transferSpy.at(0).at(0).toBool(),
             qPrintable(transferSpy.at(0).at(3).toString()));
    QCOMPARE(QFileInfo(remoteFile).permissions(),
             QFileDevice::ReadOwner | QFileDevice::WriteOwner
                 | QFileDevice::ReadUser | QFileDevice::WriteUser
                 | QFileDevice::ReadGroup | QFileDevice::ReadOther);

    const QString hiddenRemoteFile =
        transferDir.filePath(QStringLiteral(".zetty-hidden-listing-file"));
    const QString hiddenRemoteDir =
        transferDir.filePath(QStringLiteral(".zetty-hidden-listing-dir"));
    {
        QFile file(hiddenRemoteFile);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("hidden");
    }
    QVERIFY(QDir().mkpath(hiddenRemoteDir));
    const QString listedDirectoryTarget =
        transferDir.filePath(QStringLiteral("listed-dir-target"));
    const QString listedDirectoryLink =
        transferDir.filePath(QStringLiteral("listed-dir-link"));
    QVERIFY(QDir().mkpath(listedDirectoryTarget));
    QVERIFY(QFile::link(listedDirectoryTarget, listedDirectoryLink));

    client->listDirectory(transferDir.path());
    QTRY_VERIFY_WITH_TIMEOUT(listedPath == transferDir.path(), 20000);
    QVERIFY2(listedError.isEmpty(), qPrintable(listedError));
    bool found = false;
    bool hiddenFileFound = false;
    bool hiddenDirFound = false;
    bool symlinkDirFound = false;
    for (const SftpEntry &entry : listedEntries) {
        if (entry.name == QStringLiteral("zetty-system-sftp-test.txt")) {
            found = true;
            QCOMPARE(entry.size, static_cast<quint64>(content.size()));
            QVERIFY(!entry.isDirectory);
        } else if (entry.name == QFileInfo(hiddenRemoteFile).fileName()) {
            hiddenFileFound = true;
            QVERIFY(!entry.isDirectory);
        } else if (entry.name == QFileInfo(hiddenRemoteDir).fileName()) {
            hiddenDirFound = true;
            QVERIFY(entry.isDirectory);
        } else if (entry.name == QFileInfo(listedDirectoryLink).fileName()) {
            symlinkDirFound = true;
            QVERIFY(entry.isSymlink);
            QVERIFY(entry.isDirectory);
        }
    }
    QVERIFY(found);
    QVERIFY(hiddenFileFound);
    QVERIFY(hiddenDirFound);
    QVERIFY(symlinkDirFound);
    listedPath.clear();
    listedEntries.clear();
    listedError.clear();
    client->listDirectory(transferDir.path(), false);
    QTRY_VERIFY_WITH_TIMEOUT(listedPath == transferDir.path(), 20000);
    QVERIFY2(listedError.isEmpty(), qPrintable(listedError));
    bool unresolvedSymlinkDirFound = false;
    for (const SftpEntry &entry : listedEntries) {
        if (entry.name == QFileInfo(listedDirectoryLink).fileName()) {
            unresolvedSymlinkDirFound = true;
            QVERIFY(entry.isSymlink);
            QVERIFY(!entry.isDirectory);
        }
    }
    QVERIFY(unresolvedSymlinkDirFound);
    QVERIFY(QFile::remove(hiddenRemoteFile));
    QVERIFY(QDir().rmdir(hiddenRemoteDir));
    QVERIFY(QFile::remove(listedDirectoryLink));
    QVERIFY(QDir().rmdir(listedDirectoryTarget));

    const QString downloadPath = transferDir.filePath(QStringLiteral("system-download.txt"));
    client->downloadFile(remoteFile, downloadPath);
    QTRY_VERIFY_WITH_TIMEOUT(transferSpy.count() == 2, 20000);
    QVERIFY2(transferSpy.at(1).at(0).toBool(),
             qPrintable(transferSpy.at(1).at(3).toString()));
    {
        QFile file(downloadPath);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), content);
    }

    const QByteArray updatedContent = QByteArrayLiteral("zetty system sftp updated content\n");
    {
        QFile file(localFile);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write(updatedContent), updatedContent.size());
    }
    QVERIFY(QFile::setPermissions(remoteFile, QFileDevice::ReadOwner
                                                    | QFileDevice::WriteOwner));
    QCOMPARE(QFileInfo(remoteFile).permissions(),
             QFileDevice::ReadOwner | QFileDevice::WriteOwner
                 | QFileDevice::ReadUser | QFileDevice::WriteUser);
    client->uploadFile(localFile, remoteFile);
    QTRY_VERIFY_WITH_TIMEOUT(transferSpy.count() == 3, 20000);
    QVERIFY2(!transferSpy.at(2).at(0).toBool(),
             "未确认覆盖时不应替换远端文件");
    QCOMPARE(fileContents(remoteFile), content);
    client->uploadFile(localFile, remoteFile, true);
    QTRY_VERIFY_WITH_TIMEOUT(transferSpy.count() == 4, 20000);
    QVERIFY2(transferSpy.at(3).at(0).toBool(),
             qPrintable(transferSpy.at(3).at(3).toString()));
    QCOMPARE(fileContents(remoteFile), updatedContent);
    QCOMPARE(QFileInfo(remoteFile).permissions(),
             QFileDevice::ReadOwner | QFileDevice::WriteOwner
                 | QFileDevice::ReadUser | QFileDevice::WriteUser);
    const QByteArray remoteContent = fileContents(remoteFile);

    {
        QFile file(downloadPath);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write("previous download"), qint64(17));
    }
    client->downloadFile(remoteFile, downloadPath);
    QTRY_VERIFY_WITH_TIMEOUT(transferSpy.count() == 5, 20000);
    QVERIFY2(!transferSpy.at(4).at(0).toBool(),
             "未确认覆盖时不应替换本地文件");
    QCOMPARE(fileContents(downloadPath), QByteArray("previous download"));
    client->downloadFile(remoteFile, downloadPath, -1, true);
    QTRY_VERIFY_WITH_TIMEOUT(transferSpy.count() == 6, 20000);
    QVERIFY2(transferSpy.at(5).at(0).toBool(),
             qPrintable(transferSpy.at(5).at(3).toString()));
    QCOMPARE(fileContents(downloadPath), remoteContent);
    QTRY_VERIFY_WITH_TIMEOUT(!hasTransferTempFiles(transferDir.path()), 10000);

    const QString hiddenRemote = transferDir.filePath(QStringLiteral(".zetty-hidden-target"));
    {
        QFile file(hiddenRemote);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write(content), content.size());
    }
    QVERIFY(QFile::setPermissions(hiddenRemote, QFileDevice::ReadOwner
                                                  | QFileDevice::WriteOwner));
    client->uploadFile(localFile, hiddenRemote);
    QTRY_VERIFY_WITH_TIMEOUT(transferSpy.count() == 7, 20000);
    QVERIFY(!transferSpy.at(6).at(0).toBool());
    QCOMPARE(fileContents(hiddenRemote), content);
    client->uploadFile(localFile, hiddenRemote, true);
    QTRY_VERIFY_WITH_TIMEOUT(transferSpy.count() == 8, 20000);
    QVERIFY2(transferSpy.at(7).at(0).toBool(),
             qPrintable(transferSpy.at(7).at(3).toString()));
    QCOMPARE(fileContents(hiddenRemote), updatedContent);
    QCOMPARE(QFileInfo(hiddenRemote).permissions(),
             QFileDevice::ReadOwner | QFileDevice::WriteOwner
                 | QFileDevice::ReadUser | QFileDevice::WriteUser);
    QFile::remove(hiddenRemote);
    QTRY_VERIFY_WITH_TIMEOUT(!hasTransferTempFiles(transferDir.path()), 10000);

    const QString setuidSource = transferDir.filePath(QStringLiteral("setuid-source"));
    const QString setuidTarget = transferDir.filePath(QStringLiteral("setuid-target"));
    {
        QFile file(setuidSource);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write(updatedContent), updatedContent.size());
    }
    QCOMPARE(::chmod(QFile::encodeName(setuidSource).constData(), 04755), 0);
    QCOMPARE(fileMode(setuidSource), 04755);
    client->uploadFile(setuidSource, setuidTarget);
    QTRY_VERIFY_WITH_TIMEOUT(transferSpy.count() == 9, 20000);
    QVERIFY2(transferSpy.at(8).at(0).toBool(),
             qPrintable(transferSpy.at(8).at(3).toString()));
    QCOMPARE(fileContents(setuidTarget), updatedContent);
    QCOMPARE(fileMode(setuidTarget), 0755);

    const QString linkTarget = transferDir.filePath(QStringLiteral("link-target.txt"));
    const QString remoteLink = transferDir.filePath(QStringLiteral("zetty-system-sftp-link"));
    {
        QFile file(linkTarget);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("link-target-content");
    }
    QVERIFY(QFile::link(linkTarget, remoteLink));
    client->uploadFile(localFile, remoteLink, true);
    QTRY_VERIFY_WITH_TIMEOUT(transferSpy.count() == 10, 20000);
    QVERIFY(!transferSpy.at(9).at(0).toBool());
    QVERIFY(QFileInfo(remoteLink).isSymLink());
    QCOMPARE(fileContents(linkTarget), QByteArray("link-target-content"));
    QVERIFY(QFile::remove(remoteLink));
    QVERIFY(QFile::remove(linkTarget));

    const QString remoteDirectory = transferDir.filePath(QStringLiteral("zetty-system-sftp-dir"));
    client->createDirectory(remoteDirectory);
    QTRY_VERIFY_WITH_TIMEOUT(operationSpy.count() == 1, 20000);
    QVERIFY2(operationSpy.at(0).at(1).toBool(),
             qPrintable(operationSpy.at(0).at(3).toString()));
    const QString renamedDirectory =
        transferDir.filePath(QStringLiteral("zetty-system-sftp-dir-renamed"));
    client->renamePath(remoteDirectory, renamedDirectory);
    QTRY_VERIFY_WITH_TIMEOUT(operationSpy.count() == 2, 20000);
    QCOMPARE(operationSpy.at(1).at(0).toString(), QStringLiteral("rename"));
    QVERIFY2(operationSpy.at(1).at(1).toBool(),
             qPrintable(operationSpy.at(1).at(3).toString()));
    QVERIFY(!QFileInfo::exists(remoteDirectory));
    QVERIFY(QFileInfo(renamedDirectory).isDir());
    client->removeDirectory(renamedDirectory);
    QTRY_VERIFY_WITH_TIMEOUT(operationSpy.count() == 3, 20000);
    QVERIFY2(operationSpy.at(2).at(1).toBool(),
             qPrintable(operationSpy.at(2).at(3).toString()));
    client->removeFile(remoteFile);
    QTRY_VERIFY_WITH_TIMEOUT(operationSpy.count() == 4, 20000);
    QVERIFY2(operationSpy.at(3).at(1).toBool(),
             qPrintable(operationSpy.at(3).at(3).toString()));
    client->stop();
}

void TestBuiltinSshIntegration::systemSftpReusesOpenSshConnection()
{
    if (!ready_)
        QSKIP("sshd 未就绪");
    const QString ssh = QStandardPaths::findExecutable(QStringLiteral("ssh"));
    const QString sftp = QStandardPaths::findExecutable(QStringLiteral("sftp"));
    if (ssh.isEmpty() || sftp.isEmpty())
        QSKIP("未找到系统 ssh/sftp 客户端");

    const QString knownHosts = dir_.filePath(QStringLiteral("known_hosts_shared"));
    {
        QFile file(knownHosts);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        for (const QString &name : {QStringLiteral("host_ed25519.pub"), QStringLiteral("host_rsa.pub")}) {
            QFile pub(dir_.filePath(name));
            QVERIFY(pub.open(QIODevice::ReadOnly));
            const QStringList parts = QString::fromLatin1(pub.readAll()).split(
                QRegularExpression(QStringLiteral("\\s+")), ZETTY_SKIP_EMPTY_PARTS);
            if (parts.size() < 2)
                continue;
            file.write(QStringLiteral("[127.0.0.1]:%1 %2 %3\n")
                           .arg(targetPort_)
                           .arg(parts.at(0), parts.at(1))
                           .toUtf8());
        }
    }

    SshProfile profile;
    profile.id = QStringLiteral("profile-shared-sftp");
    profile.name = QStringLiteral("共享连接");
    profile.host = QStringLiteral("127.0.0.1");
    profile.user = user_;
    profile.port = targetPort_;
    profile.identityFile = dir_.filePath(QStringLiteral("id_rsa_unauthorized"));
    profile.backend = SshBackend::OpenSsh;
    {
        QProcess keygen;
        keygen.start(QStringLiteral("ssh-keygen"),
                     {QStringLiteral("-q"), QStringLiteral("-t"), QStringLiteral("rsa"),
                      QStringLiteral("-b"), QStringLiteral("2048"), QStringLiteral("-m"),
                      QStringLiteral("PEM"), QStringLiteral("-N"), QString(),
                      QStringLiteral("-f"), profile.identityFile});
        QVERIFY(keygen.waitForFinished(15000) && keygen.exitCode() == 0);
    }

    const QString controlPath = SshCommandBuilder::sharedControlPath(profile, {});
    QVERIFY(!controlPath.isEmpty());

    QProcess master;
    master.setProcessChannelMode(QProcess::MergedChannels);
    master.start(ssh, {QStringLiteral("-M"), QStringLiteral("-N"), QStringLiteral("-S"),
                       controlPath, QStringLiteral("-o"), QStringLiteral("BatchMode=yes"),
                       QStringLiteral("-o"),
                       QStringLiteral("UserKnownHostsFile=%1").arg(knownHosts),
                       QStringLiteral("-o"), QStringLiteral("StrictHostKeyChecking=yes"),
                       QStringLiteral("-i"), identityFile_,
                       QStringLiteral("-p"), QString::number(targetPort_),
                       QStringLiteral("%1@127.0.0.1").arg(user_)});
    QVERIFY2(master.waitForStarted(3000), qPrintable(master.errorString()));
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 10000 && !QFileInfo::exists(controlPath))
        QTest::qWait(50);
    QVERIFY2(QFileInfo::exists(controlPath), qPrintable(master.readAll()));

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile = profile;
    spec.sshSettings.connectTimeout = 8;
    spec.sshSettings.keepAlive = false;
    spec.knownHostsPath = knownHosts;
    spec.controlPath = controlPath;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, SftpPromptHandler()));
    QVERIFY(client);
    QSignalSpy readySpy(client.get(), &SftpClient::ready);
    QString closedMessage;
    QObject::connect(client.get(), &SftpClient::connectionClosed,
                     [&](const QString &message) { closedMessage = message; });
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    timer.restart();
    while (timer.elapsed() < 30000 && readySpy.count() == 0 && closedMessage.isEmpty())
        QTest::qWait(50);
    master.terminate();
    if (!master.waitForFinished(3000)) {
        master.kill();
        master.waitForFinished(1000);
    }
    QFile::remove(controlPath);
    QVERIFY2(readySpy.count() == 1, qPrintable(closedMessage.isEmpty()
                                                  ? QStringLiteral("shared sftp did not become ready")
                                                  : closedMessage));
    client->stop();
}

void TestBuiltinSshIntegration::systemSftpCleanupSurvivesMasterReplacement()
{
    if (!ready_)
        QSKIP("sshd 未就绪");
    const QString ssh = QStandardPaths::findExecutable(QStringLiteral("ssh"));
    const QString sftp = QStandardPaths::findExecutable(QStringLiteral("sftp"));
    if (ssh.isEmpty() || sftp.isEmpty())
        QSKIP("未找到系统 ssh/sftp 客户端");

    const QString knownHosts = dir_.filePath(QStringLiteral("known_hosts_reconnect_cleanup"));
    {
        QFile file(knownHosts);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        for (const QString &name : {QStringLiteral("host_ed25519.pub"), QStringLiteral("host_rsa.pub")}) {
            QFile pub(dir_.filePath(name));
            QVERIFY(pub.open(QIODevice::ReadOnly));
            const QStringList parts = QString::fromLatin1(pub.readAll()).split(
                QRegularExpression(QStringLiteral("\\s+")), ZETTY_SKIP_EMPTY_PARTS);
            if (parts.size() < 2)
                continue;
            file.write(QStringLiteral("[127.0.0.1]:%1 %2 %3\n")
                           .arg(targetPort_)
                           .arg(parts.at(0), parts.at(1))
                           .toUtf8());
        }
    }

    SshProfile sftpProfile;
    sftpProfile.id = QStringLiteral("profile-reconnect-cleanup");
    sftpProfile.name = QStringLiteral("重连清理");
    sftpProfile.host = QStringLiteral("127.0.0.1");
    sftpProfile.user = user_;
    sftpProfile.port = targetPort_;
    sftpProfile.identityFile = dir_.filePath(QStringLiteral("id_rsa_reconnect_unauthorized"));
    sftpProfile.backend = SshBackend::OpenSsh;
    sftpProfile.extraArgs = QStringLiteral("-l 2000");
    {
        QProcess keygen;
        keygen.start(QStringLiteral("ssh-keygen"),
                     {QStringLiteral("-q"), QStringLiteral("-t"), QStringLiteral("rsa"),
                      QStringLiteral("-b"), QStringLiteral("2048"), QStringLiteral("-m"),
                      QStringLiteral("PEM"), QStringLiteral("-N"), QString(),
                      QStringLiteral("-f"), sftpProfile.identityFile});
        QVERIFY(keygen.waitForFinished(15000) && keygen.exitCode() == 0);
    }

    // macOS TMPDIR can exceed sun_path once OpenSSH adds its random suffix.
    QTemporaryDir socketDir(QStringLiteral("/tmp/zetty-XXXXXX"));
    QVERIFY(socketDir.isValid());
    const QString controlPath = socketDir.filePath(QStringLiteral("control.sock"));
    QProcess master;
    master.setProcessChannelMode(QProcess::MergedChannels);
    master.start(ssh, {QStringLiteral("-M"), QStringLiteral("-N"), QStringLiteral("-S"),
                       controlPath, QStringLiteral("-o"), QStringLiteral("BatchMode=yes"),
                       QStringLiteral("-o"), QStringLiteral("ControlMaster=auto"),
                       QStringLiteral("-o"), QStringLiteral("ControlPersist=10"),
                       QStringLiteral("-o"),
                       QStringLiteral("UserKnownHostsFile=%1").arg(knownHosts),
                       QStringLiteral("-o"), QStringLiteral("StrictHostKeyChecking=yes"),
                       QStringLiteral("-i"), identityFile_,
                       QStringLiteral("-p"), QString::number(targetPort_),
                       QStringLiteral("%1@127.0.0.1").arg(user_)});
    QVERIFY2(master.waitForStarted(3000), qPrintable(master.errorString()));
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 10000 && !QFileInfo::exists(controlPath))
        QTest::qWait(50);
    QVERIFY2(QFileInfo::exists(controlPath), qPrintable(master.readAll()));

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile = sftpProfile;
    spec.sshSettings.connectTimeout = 8;
    spec.sshSettings.keepAlive = false;
    spec.knownHostsPath = knownHosts;
    spec.controlPath = controlPath;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, SftpPromptHandler()));
    QVERIFY(client);
    QSignalSpy readySpy(client.get(), &SftpClient::ready);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 20000);

    QTemporaryDir transferDir;
    QVERIFY(transferDir.isValid());
    QTemporaryDir sourceDir;
    QVERIFY(sourceDir.isValid());
    const QString sourceFile = sourceDir.filePath(QStringLiteral("large-source.bin"));
    {
        QFile file(sourceFile);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QVERIFY(file.resize(4 * 1024 * 1024));
    }
    const QString targetFile = transferDir.filePath(QStringLiteral("reconnect-target.bin"));
    client->uploadFile(sourceFile, targetFile, false);

    auto findRemoteTemp = [&transferDir]() -> QString {
        const QFileInfoList entries = QDir(transferDir.path()).entryInfoList(
            QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot);
        for (const QFileInfo &entry : entries) {
            if (entry.fileName().startsWith(QStringLiteral(".zetty-part-")))
                return entry.absoluteFilePath();
        }
        return QString();
    };
    QString remoteTemp;
    timer.restart();
    while (timer.elapsed() < 20000 && remoteTemp.isEmpty()) {
        remoteTemp = findRemoteTemp();
        if (remoteTemp.isEmpty())
            QTest::qWait(10);
    }
    QVERIFY2(!remoteTemp.isEmpty(), "没有观察到正在上传的远端暂存文件");

    master.terminate();
    if (!master.waitForFinished(3000)) {
        master.kill();
        master.waitForFinished(1000);
    }
    QVERIFY2(QFileInfo::exists(controlPath),
             "ControlPersist 未保住旧 SSH 主连接");

    client->stop();
    QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(remoteTemp), 15000);
    QVERIFY(!QFileInfo::exists(targetFile));

    QProcess closeMaster;
    closeMaster.start(ssh, {QStringLiteral("-S"), controlPath, QStringLiteral("-O"),
                            QStringLiteral("exit"), QStringLiteral("-o"),
                            QStringLiteral("BatchMode=yes"), QStringLiteral("-o"),
                            QStringLiteral("UserKnownHostsFile=%1").arg(knownHosts),
                            QStringLiteral("-o"), QStringLiteral("StrictHostKeyChecking=yes"),
                            QStringLiteral("-i"), identityFile_,
                            QStringLiteral("-p"), QString::number(targetPort_),
                            QStringLiteral("%1@127.0.0.1").arg(user_)});
    if (!closeMaster.waitForFinished(3000)) {
        closeMaster.kill();
        closeMaster.waitForFinished(1000);
    }
}

void TestBuiltinSshIntegration::systemSftpReportsProgress()
{
    if (!ready_)
        QSKIP("sshd 未就绪");
    if (QStandardPaths::findExecutable(QStringLiteral("sftp")).isEmpty())
        QSKIP("未找到系统 sftp 客户端");

    const QString knownHosts = dir_.filePath(QStringLiteral("known_hosts_progress"));
    {
        QFile file(knownHosts);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        for (const QString &name : {QStringLiteral("host_ed25519.pub"), QStringLiteral("host_rsa.pub")}) {
            QFile pub(dir_.filePath(name));
            QVERIFY(pub.open(QIODevice::ReadOnly));
            const QStringList parts = QString::fromLatin1(pub.readAll()).split(
                QRegularExpression(QStringLiteral("\\s+")), ZETTY_SKIP_EMPTY_PARTS);
            if (parts.size() < 2)
                continue;
            file.write(QStringLiteral("[127.0.0.1]:%1 %2 %3\n")
                           .arg(targetPort_)
                           .arg(parts.at(0), parts.at(1))
                           .toUtf8());
        }
    }

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.id = QStringLiteral("profile-progress-sftp");
    spec.profile.name = QStringLiteral("进度测试");
    spec.profile.host = QStringLiteral("127.0.0.1");
    spec.profile.user = user_;
    spec.profile.port = targetPort_;
    spec.profile.identityFile = identityFile_;
    spec.profile.extraArgs = QStringLiteral("-l 2000");
    spec.profile.backend = SshBackend::OpenSsh;
    spec.sshSettings.connectTimeout = 8;
    spec.sshSettings.keepAlive = false;
    spec.knownHostsPath = knownHosts;

    std::unique_ptr<SftpClient> client(SftpClient::create(spec, SftpPromptHandler()));
    QVERIFY(client);
    QSignalSpy readySpy(client.get(), &SftpClient::ready);
    QSignalSpy transferSpy(client.get(), &SftpClient::transferFinished);
    QString closedMessage;
    QObject::connect(client.get(), &SftpClient::connectionClosed,
                     [&](const QString &message) { closedMessage = message; });
    qint64 uploadTotal = 0;
    int uploadPartial = 0;
    qint64 downloadTotal = 0;
    int downloadPartial = 0;
    bool downloading = false;
    QObject::connect(client.get(), &SftpClient::transferProgress,
                     [&](const QString &, const QString &, qint64 done, qint64 total) {
                         if (done > 0 && done < total && total == 512 * 1024) {
                             if (downloading) {
                                 ++downloadPartial;
                                 downloadTotal = total;
                             } else {
                                 ++uploadPartial;
                                 uploadTotal = total;
                             }
                         }
                     });

    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 1 || !closedMessage.isEmpty(), 30000);
    QVERIFY2(closedMessage.isEmpty(), qPrintable(closedMessage));

    QTemporaryDir transferDir;
    QVERIFY(transferDir.isValid());
    const QString localUpload = transferDir.filePath(QStringLiteral("upload.bin"));
    const QByteArray content(512 * 1024, 'x');
    {
        QFile file(localUpload);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write(content), content.size());
    }
    const QString remoteUpload = transferDir.filePath(QStringLiteral("zetty-system-sftp-upload.bin"));
    client->uploadFile(localUpload, remoteUpload);
    QTRY_VERIFY_WITH_TIMEOUT(transferSpy.count() == 1, 20000);
    QVERIFY2(transferSpy.at(0).at(0).toBool(),
             qPrintable(transferSpy.at(0).at(3).toString()));

    const QString localDownload = transferDir.filePath(QStringLiteral("download.bin"));
    downloading = true;
    client->downloadFile(remoteUpload, localDownload, content.size());
    QTRY_VERIFY_WITH_TIMEOUT(transferSpy.count() == 2, 20000);
    QVERIFY2(transferSpy.at(1).at(0).toBool(),
             qPrintable(transferSpy.at(1).at(3).toString()));

    client->stop();

    QVERIFY2(uploadPartial > 0, "upload progress was not reported");
    QVERIFY2(downloadPartial > 0, "download progress was not reported");
    QVERIFY(uploadTotal == content.size());
    QVERIFY(downloadTotal == content.size());
}

QTEST_GUILESS_MAIN(TestBuiltinSshIntegration)
#include "test_builtinssh_integration.moc"
