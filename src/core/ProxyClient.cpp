#include "core/ProxyClient.h"

#include "core/SecureMemory.h"
#include "core/SshValidation.h"
#include "core/TcpConnector.h"

#include <QByteArray>
#include <QElapsedTimer>

#include <cerrno>
#include <cstring>
#include <QCoreApplication>

namespace zetty {

namespace {

constexpr int kMaxHttpHeaderBytes = 16 * 1024;
constexpr int kPollSliceMs = 100;

bool hasCrLfOrNul(const QByteArray &bytes)
{
    return bytes.contains('\r') || bytes.contains('\n') || bytes.contains('\0');
}

bool hasCrLfOrNul(const QString &text)
{
    return text.contains(QLatin1Char('\r'))
        || text.contains(QLatin1Char('\n'))
        || text.contains(QChar(0));
}

int remainingMs(const QElapsedTimer &timer, int budgetMs)
{
    return budgetMs - static_cast<int>(timer.elapsed());
}

bool waitFd(SocketHandle fd, short events, const QElapsedTimer &timer, int budgetMs,
            const std::atomic<bool> &cancel, QString *error)
{
    while (!cancel.load()) {
        const int left = remainingMs(timer, budgetMs);
        if (left <= 0) {
            if (error) {
                *error = QCoreApplication::translate("zetty", "代理握手超时（%1 秒）")
                             .arg(qMax(1, (budgetMs + 999) / 1000));
            }
            return false;
        }
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = events;
        pfd.revents = 0;
        const int pr = pollSockets(&pfd, 1, qMin(left, kPollSliceMs));
        if (pr > 0)
            return true;
        if (pr < 0 && !socketInterrupted()) {
            if (error)
                *error = socketErrorText();
            return false;
        }
    }
    if (error)
        *error = QCoreApplication::translate("zetty", "连接已取消");
    return false;
}

bool sendAll(SocketHandle fd, const char *data, int length, const QElapsedTimer &timer,
             int budgetMs, const std::atomic<bool> &cancel, QString *error)
{
    int sent = 0;
    while (sent < length) {
        if (!waitFd(fd, POLLOUT, timer, budgetMs, cancel, error))
            return false;
        const auto rc = ::send(fd, data + sent, length - sent,
                                  kSocketSendFlags);
        if (rc > 0) {
            sent += static_cast<int>(rc);
            continue;
        }
        if (rc < 0 && (socketInterrupted() || socketWouldBlock()))
            continue;
        if (error)
            *error = rc == 0 ? QCoreApplication::translate("zetty", "代理提前关闭连接") : socketErrorText();
        return false;
    }
    return true;
}

bool recvExact(SocketHandle fd, char *out, int length, const QElapsedTimer &timer,
               int budgetMs, const std::atomic<bool> &cancel, QString *error)
{
    int got = 0;
    while (got < length) {
        if (!waitFd(fd, POLLIN, timer, budgetMs, cancel, error))
            return false;
        const auto rc = ::recv(fd, out + got, length - got, 0);
        if (rc > 0) {
            got += static_cast<int>(rc);
            continue;
        }
        if (rc == 0) {
            if (error)
                *error = QCoreApplication::translate("zetty", "代理提前关闭连接");
            return false;
        }
        if (socketInterrupted() || socketWouldBlock())
            continue;
        if (error)
            *error = socketErrorText();
        return false;
    }
    return true;
}

QString socks5ReplyError(unsigned char code)
{
    switch (code) {
    case 0x01:
        return QCoreApplication::translate("zetty", "SOCKS5 代理发生常规故障");
    case 0x02:
        return QCoreApplication::translate("zetty", "SOCKS5 代理规则拒绝了连接");
    case 0x03:
        return QCoreApplication::translate("zetty", "通过 SOCKS5 代理目标网络不可达");
    case 0x04:
        return QCoreApplication::translate("zetty", "通过 SOCKS5 代理目标主机不可达");
    case 0x05:
        return QCoreApplication::translate("zetty", "通过 SOCKS5 代理目标拒绝连接");
    case 0x06:
        return QCoreApplication::translate("zetty", "SOCKS5 代理连接 TTL 已过期");
    case 0x07:
        return QCoreApplication::translate("zetty", "SOCKS5 代理不支持 CONNECT 命令");
    case 0x08:
        return QCoreApplication::translate("zetty", "SOCKS5 代理不支持该地址类型");
    default:
        return QCoreApplication::translate("zetty", "SOCKS5 代理返回错误码 0x%1")
            .arg(QString::number(code, 16));
    }
}

QString formatHttpAuthority(const QString &host, int port)
{
    const QString clean = normalizeProxyHost(host);
    if (clean.contains(QLatin1Char(':')))
        return QStringLiteral("[%1]:%2").arg(clean, QString::number(port));
    return QStringLiteral("%1:%2").arg(clean, QString::number(port));
}

ProxyConnectResult handshakeSocks5(SocketHandle fd, const ProxyConnectRequest &request,
                                   const QElapsedTimer &timer, int budgetMs,
                                   const std::atomic<bool> &cancel)
{
    ProxyConnectResult result;
    result.failedStage = SshConnectionStage::Proxy;

    const bool useAuth = request.config.authEnabled;
    const unsigned char greeting[3] = {
        0x05,
        0x01,
        static_cast<unsigned char>(useAuth ? 0x02 : 0x00),
    };
    if (!sendAll(fd, reinterpret_cast<const char *>(greeting), 3, timer, budgetMs,
                 cancel, &result.error)) {
        return result;
    }

    unsigned char methodReply[2] = {0, 0};
    if (!recvExact(fd, reinterpret_cast<char *>(methodReply), 2, timer, budgetMs,
                   cancel, &result.error)) {
        return result;
    }
    if (methodReply[0] != 0x05) {
        result.error = QCoreApplication::translate("zetty", "代理响应不是有效的 SOCKS5 协议");
        return result;
    }
    if (methodReply[1] == 0xFF) {
        result.authFailed = useAuth;
        result.error = useAuth
            ? QCoreApplication::translate("zetty", "SOCKS5 代理不支持用户名/密码认证")
            : QCoreApplication::translate("zetty", "SOCKS5 代理拒绝无认证连接（可能需要用户名/密码）");
        return result;
    }
    if (methodReply[1] != (useAuth ? 0x02 : 0x00)) {
        result.error = QCoreApplication::translate("zetty", "SOCKS5 代理协商了不支持的认证方式（0x%1）")
                           .arg(QString::number(methodReply[1], 16));
        return result;
    }

    if (useAuth) {
        const QByteArray userBytes = request.config.username.toUtf8();
        if (userBytes.isEmpty() || userBytes.size() > 255) {
            result.error = QCoreApplication::translate("zetty", "SOCKS5 用户名长度必须为 1–255 字节");
            return result;
        }
        const int passLen = request.password.size();
        if (passLen > 255) {
            result.error = QCoreApplication::translate("zetty", "SOCKS5 密码长度不能超过 255 字节");
            return result;
        }
        QByteArray authPacket;
        ByteArrayCleanser cleanser(&authPacket);
        authPacket.reserve(3 + userBytes.size() + passLen);
        authPacket.append(static_cast<char>(0x01));
        authPacket.append(static_cast<char>(static_cast<unsigned char>(userBytes.size())));
        authPacket.append(userBytes);
        authPacket.append(static_cast<char>(static_cast<unsigned char>(passLen)));
        if (passLen > 0)
            authPacket.append(request.password.constData(), passLen);

        if (!sendAll(fd, authPacket.constData(), authPacket.size(), timer, budgetMs,
                     cancel, &result.error)) {
            return result;
        }
        unsigned char authReply[2] = {0, 0};
        if (!recvExact(fd, reinterpret_cast<char *>(authReply), 2, timer, budgetMs,
                       cancel, &result.error)) {
            return result;
        }
        if (authReply[0] != 0x01 || authReply[1] != 0x00) {
            result.authFailed = true;
            result.error = QCoreApplication::translate("zetty", "SOCKS5 代理认证失败，请检查用户名和密码");
            return result;
        }
    }

    const QString targetHost = normalizeProxyHost(request.targetHost);
    QByteArray connectReq;
    connectReq.reserve(22 + targetHost.size());
    connectReq.append(static_cast<char>(0x05)); // VER
    connectReq.append(static_cast<char>(0x01)); // CMD: CONNECT
    connectReq.append(static_cast<char>(0x00)); // RSV

    const QByteArray targetAscii = targetHost.toUtf8();
    struct in_addr v4Addr;
    struct in6_addr v6Addr;
    if (::inet_pton(AF_INET, targetAscii.constData(), &v4Addr) == 1) {
        connectReq.append(static_cast<char>(0x01));
        connectReq.append(reinterpret_cast<const char *>(&v4Addr), 4);
    } else if (::inet_pton(AF_INET6, targetAscii.constData(), &v6Addr) == 1) {
        connectReq.append(static_cast<char>(0x04));
        connectReq.append(reinterpret_cast<const char *>(&v6Addr), 16);
    } else {
        if (targetAscii.isEmpty() || targetAscii.size() > 255) {
            result.error = QCoreApplication::translate("zetty", "SOCKS5 目标主机名长度必须为 1–255 字节");
            return result;
        }
        connectReq.append(static_cast<char>(0x03));
        connectReq.append(static_cast<char>(static_cast<unsigned char>(targetAscii.size())));
        connectReq.append(targetAscii);
    }
    const unsigned short port = static_cast<unsigned short>(request.targetPort);
    connectReq.append(static_cast<char>((port >> 8) & 0xFF));
    connectReq.append(static_cast<char>(port & 0xFF));

    if (!sendAll(fd, connectReq.constData(), connectReq.size(), timer, budgetMs,
                 cancel, &result.error)) {
        return result;
    }

    unsigned char header[4] = {0, 0, 0, 0};
    if (!recvExact(fd, reinterpret_cast<char *>(header), 4, timer, budgetMs,
                   cancel, &result.error)) {
        return result;
    }
    if (header[0] != 0x05) {
        result.error = QCoreApplication::translate("zetty", "SOCKS5 代理连接响应版本无效");
        return result;
    }
    if (header[1] != 0x00) {
        result.error = socks5ReplyError(header[1]);
        return result;
    }

    int remainAddr = 0;
    if (header[3] == 0x01) {
        remainAddr = 4;
    } else if (header[3] == 0x04) {
        remainAddr = 16;
    } else if (header[3] == 0x03) {
        unsigned char domainLen = 0;
        if (!recvExact(fd, reinterpret_cast<char *>(&domainLen), 1, timer, budgetMs,
                       cancel, &result.error)) {
            return result;
        }
        remainAddr = domainLen;
    } else {
        result.error = QCoreApplication::translate("zetty", "SOCKS5 代理返回未知地址类型（0x%1）")
                           .arg(QString::number(header[3], 16));
        return result;
    }

    char discard[257];
    if (!recvExact(fd, discard, remainAddr + 2, timer, budgetMs,
                   cancel, &result.error)) {
        return result;
    }

    result.failedStage = SshConnectionStage::None;
    return result;
}

bool readHttpResponseHeaders(SocketHandle fd, QByteArray *headers, const QElapsedTimer &timer,
                             int budgetMs, const std::atomic<bool> &cancel,
                             QString *error)
{
    headers->clear();
    QByteArray peekBuf(kMaxHttpHeaderBytes, Qt::Uninitialized);
    while (!cancel.load()) {
        if (!waitFd(fd, POLLIN, timer, budgetMs, cancel, error))
            return false;
        const auto peeked = ::recv(fd, peekBuf.data(),
                                      kMaxHttpHeaderBytes,
                                      MSG_PEEK);
        if (peeked == 0) {
            if (error)
                *error = QCoreApplication::translate("zetty", "HTTP 代理提前关闭连接");
            return false;
        }
        if (peeked < 0) {
            if (socketInterrupted() || socketWouldBlock())
                continue;
            if (error)
                *error = socketErrorText();
            return false;
        }
        const int peekLen = static_cast<int>(peeked);
        const int endIdx = peekBuf.left(peekLen).indexOf("\r\n\r\n");
        if (endIdx >= 0) {
            const int consumeLen = endIdx + 4;
            headers->resize(consumeLen);
            return recvExact(fd, headers->data(), consumeLen, timer, budgetMs,
                             cancel, error);
        }
        if (peekLen >= kMaxHttpHeaderBytes) {
            if (error)
                *error = QCoreApplication::translate("zetty", "HTTP 代理响应头过大（超过 16 KiB）");
            return false;
        }
        // Only a partial header is buffered in the kernel so far; wait briefly
        // without consuming so we never eat SSH banner bytes following \r\n\r\n.
        const int left = remainingMs(timer, budgetMs);
        if (left <= 0) {
            if (error) {
                *error = QCoreApplication::translate("zetty", "HTTP 代理响应超时（%1 秒）")
                             .arg(qMax(1, (budgetMs + 999) / 1000));
            }
            return false;
        }
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = 0;
        pfd.revents = 0;
        pollSockets(&pfd, 1, qMin(left, 20));
    }
    if (error)
        *error = QCoreApplication::translate("zetty", "连接已取消");
    return false;
}

ProxyConnectResult handshakeHttpConnect(SocketHandle fd, const ProxyConnectRequest &request,
                                        const QElapsedTimer &timer, int budgetMs,
                                        const std::atomic<bool> &cancel)
{
    ProxyConnectResult result;
    result.failedStage = SshConnectionStage::Proxy;

    const QString authority = formatHttpAuthority(request.targetHost, request.targetPort);
    const QByteArray authorityBytes = authority.toUtf8();
    if (hasCrLfOrNul(authorityBytes)) {
        result.error = QCoreApplication::translate("zetty", "目标地址包含非法控制字符");
        return result;
    }

    QByteArray httpReq;
    ByteArrayCleanser reqCleanser(&httpReq);
    httpReq.append("CONNECT ");
    httpReq.append(authorityBytes);
    httpReq.append(" HTTP/1.1\r\nHost: ");
    httpReq.append(authorityBytes);
    httpReq.append("\r\n");

    if (request.config.authEnabled) {
        const QByteArray userBytes = request.config.username.toUtf8();
        if (userBytes.isEmpty() || userBytes.contains(':') || hasCrLfOrNul(userBytes)) {
            result.error = QCoreApplication::translate("zetty", "HTTP 代理用户名无效（不能为空或包含冒号/换行符）");
            return result;
        }
        QByteArray creds;
        ByteArrayCleanser credsCleanser(&creds);
        creds.reserve(userBytes.size() + 1 + request.password.size());
        creds.append(userBytes);
        creds.append(':');
        if (request.password.size() > 0) {
            const QByteArray passView = QByteArray::fromRawData(
                request.password.constData(), request.password.size());
            if (hasCrLfOrNul(passView)) {
                result.error = QCoreApplication::translate("zetty", "HTTP 代理密码包含非法换行或空字符");
                return result;
            }
            creds.append(request.password.constData(), request.password.size());
        }
        QByteArray encoded = creds.toBase64();
        ByteArrayCleanser encodedCleanser(&encoded);
        httpReq.append("Proxy-Authorization: Basic ");
        httpReq.append(encoded);
        httpReq.append("\r\n");
    }
    httpReq.append("\r\n");

    if (!sendAll(fd, httpReq.constData(), httpReq.size(), timer, budgetMs,
                 cancel, &result.error)) {
        return result;
    }

    QByteArray headers;
    if (!readHttpResponseHeaders(fd, &headers, timer, budgetMs, cancel, &result.error))
        return result;

    const int lineEnd = headers.indexOf("\r\n");
    const QByteArray statusLine = lineEnd >= 0 ? headers.left(lineEnd) : headers;
    const QList<QByteArray> parts = statusLine.split(' ');
    if (parts.size() < 2 || !parts.at(0).startsWith("HTTP/1.")) {
        result.error = QCoreApplication::translate("zetty", "HTTP 代理返回无效状态行：%1")
                           .arg(QString::fromLatin1(statusLine.left(120)));
        return result;
    }
    bool codeOk = false;
    const int statusCode = parts.at(1).toInt(&codeOk);
    if (!codeOk) {
        result.error = QCoreApplication::translate("zetty", "HTTP 代理返回无效状态码：%1")
                           .arg(QString::fromLatin1(statusLine.left(120)));
        return result;
    }
    if (statusCode == 407) {
        result.authFailed = true;
        result.error = QCoreApplication::translate("zetty", "HTTP 代理认证失败（407），请检查用户名和密码");
        return result;
    }
    if (statusCode < 200 || statusCode >= 300) {
        result.error = QCoreApplication::translate("zetty", "HTTP 代理拒绝连接：%1")
                           .arg(QString::fromLatin1(statusLine.left(160)));
        return result;
    }

    result.failedStage = SshConnectionStage::None;
    return result;
}

} // namespace

ProxyConnectResult connectViaProxy(const ProxyConnectRequest &request,
                                   const std::atomic<bool> &cancel)
{
    ProxyConnectResult result;
    const ProxyConfig &cfg = request.config;
    if (!cfg.isEnabled()) {
        result.failedStage = SshConnectionStage::LocalConfig;
        result.error = QCoreApplication::translate("zetty", "未启用代理配置");
        return result;
    }
    if (!isValidProxyHost(cfg.host) || !isValidSshPort(cfg.port)) {
        result.failedStage = SshConnectionStage::LocalConfig;
        result.error = QCoreApplication::translate("zetty", "代理地址或端口配置无效");
        return result;
    }
    if (!isValidProxyHost(request.targetHost) || !isValidSshPort(request.targetPort)) {
        result.failedStage = SshConnectionStage::LocalConfig;
        result.error = QCoreApplication::translate("zetty", "目标主机地址或端口无效");
        return result;
    }
    if (cfg.authEnabled && !isValidProxyUsername(cfg.username, cfg.type)) {
        result.failedStage = SshConnectionStage::LocalConfig;
        result.error = QCoreApplication::translate("zetty", "代理用户名无效");
        return result;
    }
    if (hasCrLfOrNul(request.targetHost) || hasCrLfOrNul(cfg.username)) {
        result.failedStage = SshConnectionStage::LocalConfig;
        result.error = QCoreApplication::translate("zetty", "代理参数包含非法控制字符");
        return result;
    }

    const int budgetMs = request.timeoutMs > 0 ? request.timeoutMs : 15000;
    QElapsedTimer timer;
    timer.start();

    bool resolveFailed = false;
    QString tcpError;
    const QString proxyHost = normalizeProxyHost(cfg.host);
    UniqueSocket fd(connectTcpSocket(proxyHost, cfg.port, budgetMs, cancel,
                                 &tcpError, &resolveFailed));
    if (!fd.isValid()) {
        result.failedStage = resolveFailed ? SshConnectionStage::Resolve
                                           : SshConnectionStage::Tcp;
        result.error = QCoreApplication::translate("zetty", "无法连接代理 %1:%2：%3")
                           .arg(cfg.host, QString::number(cfg.port), tcpError);
        return result;
    }

    if (!setNonBlocking(fd.get(), true)) {
        result.failedStage = SshConnectionStage::Proxy;
        result.error = socketErrorText();
        return result;
    }

    ProxyConnectResult hs = cfg.type == ProxyType::Socks5
        ? handshakeSocks5(fd.get(), request, timer, budgetMs, cancel)
        : handshakeHttpConnect(fd.get(), request, timer, budgetMs, cancel);
    if (!hs.error.isEmpty())
        return hs;

    if (!setNonBlocking(fd.get(), false)) {
        result.failedStage = SshConnectionStage::Proxy;
        result.error = socketErrorText();
        return result;
    }

    result.fd = fd.release();
    result.failedStage = SshConnectionStage::None;
    return result;
}

} // namespace zetty
