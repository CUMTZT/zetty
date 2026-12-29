#include "core/ProxyClient.h"
#include "core/SshValidation.h"
#include "core/TcpConnector.h"

#include <QElapsedTimer>
#include <QtTest>

#include <atomic>
#include <cerrno>
#include <cstring>
#include <functional>
#include <thread>

using namespace zerminal;

namespace {

class MockTcpServer {
public:
    explicit MockTcpServer(std::function<void(SocketHandle)> handler)
        : handler_(std::move(handler))
    {
        if (!ensureSocketRuntime())
            return;
        listener_.reset(createSocket(AF_INET, SOCK_STREAM, 0));
        if (!listener_.isValid())
            return;
        int one = 1;
        ::setsockopt(listener_.get(), SOL_SOCKET, listenerOption, reinterpret_cast<const char *>(&one), sizeof(one));
        struct sockaddr_in addr {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (::bind(listener_.get(), reinterpret_cast<struct sockaddr *>(&addr),
                   sizeof(addr)) != 0) {
            listener_.reset();
            return;
        }
        if (::listen(listener_.get(), 4) != 0) {
            listener_.reset();
            return;
        }
        SocketLength len = sizeof(addr);
        if (::getsockname(listener_.get(), reinterpret_cast<struct sockaddr *>(&addr),
                          &len) != 0) {
            listener_.reset();
            return;
        }
        port_ = ntohs(addr.sin_port);
        thread_ = std::thread([this]() {
            const SocketHandle client = acceptSocket(listener_.get());
            if (client != invalidSocket) {
                UniqueSocket clientFd(client);
                if (handler_)
                    handler_(clientFd.get());
            }
        });
    }

    ~MockTcpServer()
    {
        listener_.reset();
        if (thread_.joinable())
            thread_.join();
    }

    int port() const { return port_; }
    bool isValid() const { return port_ > 0; }

private:
    std::function<void(SocketHandle)> handler_;
    UniqueSocket listener_;
    int port_ = 0;
    std::thread thread_;
};

bool readAll(SocketHandle fd, void *buf, size_t count)
{
    char *p = static_cast<char *>(buf);
    size_t got = 0;
    while (got < count) {
        const auto rc = ::recv(fd, p + got, count - got, 0);
        if (rc <= 0)
            return false;
        got += static_cast<size_t>(rc);
    }
    return true;
}

bool writeAll(SocketHandle fd, const void *buf, size_t count)
{
    const char *p = static_cast<const char *>(buf);
    size_t sent = 0;
    while (sent < count) {
        const auto rc = ::send(fd, p + sent, count - sent, kSocketSendFlags);
        if (rc <= 0)
            return false;
        sent += static_cast<size_t>(rc);
    }
    return true;
}

QByteArray readUntilDoubleCrLf(SocketHandle fd)
{
    QByteArray out;
    char ch = 0;
    while (out.size() < 4096) {
        const auto rc = ::recv(fd, &ch, 1, 0);
        if (rc <= 0)
            break;
        out.append(ch);
        if (out.endsWith("\r\n\r\n"))
            break;
    }
    return out;
}

} // namespace

class TestProxyClient : public QObject {
    Q_OBJECT

private slots:
    void validationRules();
    void socks5NoAuthDomainConnect();
    void socks5AuthSuccessAndBannerIntact();
    void socks5AuthFailure();
    void socks5ReplyRejected();
    void socks5Ipv6Target();
    void httpConnectSuccessPreservesBannerInSamePacket();
    void httpConnectAuthAnd407();
    void httpConnectIpv6Authority();
    void httpConnectRejectsHeaderInjection();
    void httpConnectRejectsOversizedHeaders();
    void cancelledBeforeConnect();
};

void TestProxyClient::validationRules()
{
    QCOMPARE(normalizeProxyHost(QStringLiteral(" [::1] ")), QStringLiteral("::1"));
    QVERIFY(isValidProxyHost(QStringLiteral("127.0.0.1")));
    QVERIFY(isValidProxyHost(QStringLiteral("proxy.example.com")));
    QVERIFY(isValidProxyHost(QStringLiteral("::1")));
    QVERIFY(isValidProxyHost(QStringLiteral("[2001:db8::1]")));
    QVERIFY(!isValidProxyHost(QString()));
    QVERIFY(!isValidProxyHost(QStringLiteral("-bad")));
    QVERIFY(!isValidProxyHost(QStringLiteral("a b")));
    QVERIFY(!isValidProxyHost(QStringLiteral("a\r\nb")));
    QVERIFY(!isValidProxyHost(QStringLiteral("user@host")));

    QVERIFY(isValidProxyUsername(QStringLiteral("alice"), ProxyType::Socks5));
    QVERIFY(!isValidProxyUsername(QString(), ProxyType::Socks5));
    QVERIFY(!isValidProxyUsername(QString(256, QLatin1Char('a')), ProxyType::Socks5));
    QVERIFY(isValidProxyUsername(QStringLiteral("alice"), ProxyType::Http));
    QVERIFY(!isValidProxyUsername(QStringLiteral("ali:ce"), ProxyType::Http));
    QVERIFY(!isValidProxyUsername(QStringLiteral("ali\nce"), ProxyType::Http));
}

void TestProxyClient::socks5NoAuthDomainConnect()
{
    QByteArray seenRequest;
    MockTcpServer server([&seenRequest](SocketHandle fd) {
        unsigned char greet[3] = {};
        if (!readAll(fd, greet, 3) || greet[0] != 0x05 || greet[2] != 0x00)
            return;
        const unsigned char chosen[2] = {0x05, 0x00};
        writeAll(fd, chosen, 2);
        unsigned char hdr[4] = {};
        if (!readAll(fd, hdr, 4))
            return;
        seenRequest.append(reinterpret_cast<const char *>(hdr), 4);
        unsigned char len = 0;
        if (!readAll(fd, &len, 1))
            return;
        seenRequest.append(static_cast<char>(len));
        QByteArray rest(len + 2, Qt::Uninitialized);
        if (!readAll(fd, rest.data(), static_cast<size_t>(rest.size())))
            return;
        seenRequest.append(rest);
        const unsigned char okReply[10] = {0x05, 0x00, 0x00, 0x01, 127, 0, 0, 1, 0, 22};
        writeAll(fd, okReply, sizeof(okReply));
        const char banner[] = "SSH-2.0-Mock\r\n";
        writeAll(fd, banner, sizeof(banner) - 1);
    });
    QVERIFY(server.isValid());

    ProxyConnectRequest req;
    req.config.type = ProxyType::Socks5;
    req.config.host = QStringLiteral("127.0.0.1");
    req.config.port = server.port();
    req.targetHost = QStringLiteral("example.internal");
    req.targetPort = 2222;
    req.timeoutMs = 3000;

    std::atomic<bool> cancel{false};
    ProxyConnectResult res = connectViaProxy(req, cancel);
    UniqueSocket fd(res.fd);
    QVERIFY2(res.fd != invalidSocket, qPrintable(res.error));
    QCOMPARE(res.failedStage, SshConnectionStage::None);
    QCOMPARE(static_cast<unsigned char>(seenRequest.at(3)), static_cast<unsigned char>(0x03));
    QVERIFY(seenRequest.contains("example.internal"));

    char buf[32] = {};
    QVERIFY(readAll(fd.get(), buf, 14));
    QCOMPARE(QByteArray(buf, 14), QByteArray("SSH-2.0-Mock\r\n"));
}

void TestProxyClient::socks5AuthSuccessAndBannerIntact()
{
    QByteArray seenUser;
    QByteArray seenPass;
    MockTcpServer server([&seenUser, &seenPass](SocketHandle fd) {
        unsigned char greet[3] = {};
        if (!readAll(fd, greet, 3) || greet[2] != 0x02)
            return;
        const unsigned char chosen[2] = {0x05, 0x02};
        writeAll(fd, chosen, 2);
        unsigned char ver = 0;
        unsigned char ulen = 0;
        if (!readAll(fd, &ver, 1) || !readAll(fd, &ulen, 1) || ver != 0x01)
            return;
        seenUser.resize(ulen);
        if (!readAll(fd, seenUser.data(), ulen))
            return;
        unsigned char plen = 0;
        if (!readAll(fd, &plen, 1))
            return;
        seenPass.resize(plen);
        if (!readAll(fd, seenPass.data(), plen))
            return;
        const unsigned char authOk[2] = {0x01, 0x00};
        writeAll(fd, authOk, 2);
        unsigned char req[10] = {};
        if (!readAll(fd, req, 10))
            return;
        const unsigned char reply[10] = {0x05, 0x00, 0x00, 0x01, 0, 0, 0, 0, 0, 0};
        writeAll(fd, reply, 10);
        const char banner[] = "SSH-2.0-Auth\r\n";
        writeAll(fd, banner, sizeof(banner) - 1);
    });
    QVERIFY(server.isValid());

    ProxyConnectRequest req;
    req.config.type = ProxyType::Socks5;
    req.config.host = QStringLiteral("127.0.0.1");
    req.config.port = server.port();
    req.config.authEnabled = true;
    req.config.username = QStringLiteral("alice");
    req.password.assign("s3cr3t");
    req.targetHost = QStringLiteral("10.0.0.2");
    req.targetPort = 22;
    req.timeoutMs = 3000;

    std::atomic<bool> cancel{false};
    ProxyConnectResult res = connectViaProxy(req, cancel);
    UniqueSocket fd(res.fd);
    QVERIFY2(res.fd != invalidSocket, qPrintable(res.error));
    QCOMPARE(seenUser, QByteArray("alice"));
    QCOMPARE(seenPass, QByteArray("s3cr3t"));
    char buf[16] = {};
    QVERIFY(readAll(fd.get(), buf, 14));
    QCOMPARE(QByteArray(buf, 14), QByteArray("SSH-2.0-Auth\r\n"));
}

void TestProxyClient::socks5AuthFailure()
{
    MockTcpServer server([](SocketHandle fd) {
        unsigned char greet[3] = {};
        if (!readAll(fd, greet, 3))
            return;
        const unsigned char chosen[2] = {0x05, 0x02};
        writeAll(fd, chosen, 2);
        unsigned char hdr[2] = {};
        if (!readAll(fd, hdr, 2))
            return;
        QByteArray user(hdr[1], Qt::Uninitialized);
        readAll(fd, user.data(), static_cast<size_t>(user.size()));
        unsigned char plen = 0;
        readAll(fd, &plen, 1);
        QByteArray pass(plen, Qt::Uninitialized);
        readAll(fd, pass.data(), static_cast<size_t>(pass.size()));
        const unsigned char fail[2] = {0x01, 0x01};
        writeAll(fd, fail, 2);
    });
    QVERIFY(server.isValid());

    ProxyConnectRequest req;
    req.config.type = ProxyType::Socks5;
    req.config.host = QStringLiteral("127.0.0.1");
    req.config.port = server.port();
    req.config.authEnabled = true;
    req.config.username = QStringLiteral("alice");
    req.password.assign("wrong");
    req.targetHost = QStringLiteral("10.0.0.2");
    req.targetPort = 22;

    std::atomic<bool> cancel{false};
    ProxyConnectResult res = connectViaProxy(req, cancel);
    QCOMPARE(res.fd, invalidSocket);
    QVERIFY(res.authFailed);
    QCOMPARE(res.failedStage, SshConnectionStage::Proxy);
}

void TestProxyClient::socks5ReplyRejected()
{
    MockTcpServer server([](SocketHandle fd) {
        unsigned char greet[3] = {};
        readAll(fd, greet, 3);
        const unsigned char chosen[2] = {0x05, 0x00};
        writeAll(fd, chosen, 2);
        unsigned char req[10] = {};
        readAll(fd, req, 10);
        const unsigned char refused[10] = {0x05, 0x05, 0x00, 0x01, 0, 0, 0, 0, 0, 0};
        writeAll(fd, refused, 10);
    });
    QVERIFY(server.isValid());

    ProxyConnectRequest req;
    req.config.type = ProxyType::Socks5;
    req.config.host = QStringLiteral("127.0.0.1");
    req.config.port = server.port();
    req.targetHost = QStringLiteral("10.0.0.2");
    req.targetPort = 22;

    std::atomic<bool> cancel{false};
    ProxyConnectResult res = connectViaProxy(req, cancel);
    QCOMPARE(res.fd, invalidSocket);
    QVERIFY(res.error.contains(QStringLiteral("拒绝")));
}

void TestProxyClient::socks5Ipv6Target()
{
    unsigned char seenAtyp = 0;
    MockTcpServer server([&seenAtyp](SocketHandle fd) {
        unsigned char greet[3] = {};
        readAll(fd, greet, 3);
        const unsigned char chosen[2] = {0x05, 0x00};
        writeAll(fd, chosen, 2);
        unsigned char req[22] = {};
        if (!readAll(fd, req, 22))
            return;
        seenAtyp = req[3];
        unsigned char reply[22] = {0x05, 0x00, 0x00, 0x04};
        writeAll(fd, reply, sizeof(reply));
    });
    QVERIFY(server.isValid());

    ProxyConnectRequest req;
    req.config.type = ProxyType::Socks5;
    req.config.host = QStringLiteral("127.0.0.1");
    req.config.port = server.port();
    req.targetHost = QStringLiteral("[::1]");
    req.targetPort = 22;

    std::atomic<bool> cancel{false};
    ProxyConnectResult res = connectViaProxy(req, cancel);
    UniqueSocket fd(res.fd);
    QVERIFY2(res.fd != invalidSocket, qPrintable(res.error));
    QCOMPARE(seenAtyp, static_cast<unsigned char>(0x04));
}

void TestProxyClient::httpConnectSuccessPreservesBannerInSamePacket()
{
    QByteArray seenRequest;
    MockTcpServer server([&seenRequest](SocketHandle fd) {
        seenRequest = readUntilDoubleCrLf(fd);
        // Send HTTP headers AND SSH banner in a single packet.
        const char combined[] =
            "HTTP/1.1 200 Connection Established\r\n"
            "Proxy-Agent: test\r\n\r\n"
            "SSH-2.0-Combined\r\n";
        writeAll(fd, combined, sizeof(combined) - 1);
    });
    QVERIFY(server.isValid());

    ProxyConnectRequest req;
    req.config.type = ProxyType::Http;
    req.config.host = QStringLiteral("127.0.0.1");
    req.config.port = server.port();
    req.targetHost = QStringLiteral("ssh.example.com");
    req.targetPort = 2202;

    std::atomic<bool> cancel{false};
    ProxyConnectResult res = connectViaProxy(req, cancel);
    UniqueSocket fd(res.fd);
    QVERIFY2(res.fd != invalidSocket, qPrintable(res.error));
    QVERIFY(seenRequest.startsWith("CONNECT ssh.example.com:2202 HTTP/1.1\r\n"));
    QVERIFY(seenRequest.contains("Host: ssh.example.com:2202\r\n"));

    char buf[32] = {};
    QVERIFY(readAll(fd.get(), buf, 18));
    QCOMPARE(QByteArray(buf, 18), QByteArray("SSH-2.0-Combined\r\n"));
}

void TestProxyClient::httpConnectAuthAnd407()
{
    QByteArray seenRequest;
    MockTcpServer server([&seenRequest](SocketHandle fd) {
        seenRequest = readUntilDoubleCrLf(fd);
        const char reply[] = "HTTP/1.1 407 Proxy Authentication Required\r\n\r\n";
        writeAll(fd, reply, sizeof(reply) - 1);
    });
    QVERIFY(server.isValid());

    ProxyConnectRequest req;
    req.config.type = ProxyType::Http;
    req.config.host = QStringLiteral("127.0.0.1");
    req.config.port = server.port();
    req.config.authEnabled = true;
    req.config.username = QStringLiteral("alice");
    req.password.assign("secret");
    req.targetHost = QStringLiteral("ssh.example.com");
    req.targetPort = 22;

    std::atomic<bool> cancel{false};
    ProxyConnectResult res = connectViaProxy(req, cancel);
    QCOMPARE(res.fd, invalidSocket);
    QVERIFY(res.authFailed);
    QVERIFY(seenRequest.contains("Proxy-Authorization: Basic YWxpY2U6c2VjcmV0\r\n"));
}

void TestProxyClient::httpConnectIpv6Authority()
{
    QByteArray seenRequest;
    MockTcpServer server([&seenRequest](SocketHandle fd) {
        seenRequest = readUntilDoubleCrLf(fd);
        const char reply[] = "HTTP/1.1 200 OK\r\n\r\n";
        writeAll(fd, reply, sizeof(reply) - 1);
    });
    QVERIFY(server.isValid());

    ProxyConnectRequest req;
    req.config.type = ProxyType::Http;
    req.config.host = QStringLiteral("127.0.0.1");
    req.config.port = server.port();
    req.targetHost = QStringLiteral("::1");
    req.targetPort = 22;

    std::atomic<bool> cancel{false};
    ProxyConnectResult res = connectViaProxy(req, cancel);
    UniqueSocket fd(res.fd);
    QVERIFY2(res.fd != invalidSocket, qPrintable(res.error));
    QVERIFY(seenRequest.startsWith("CONNECT [::1]:22 HTTP/1.1\r\n"));
}

void TestProxyClient::httpConnectRejectsHeaderInjection()
{
    ProxyConnectRequest req;
    req.config.type = ProxyType::Http;
    req.config.host = QStringLiteral("127.0.0.1");
    req.config.port = 8080;
    req.targetHost = QStringLiteral("example.com\r\nX-Bad: 1");
    req.targetPort = 22;

    std::atomic<bool> cancel{false};
    ProxyConnectResult res = connectViaProxy(req, cancel);
    QCOMPARE(res.fd, invalidSocket);
    QCOMPARE(res.failedStage, SshConnectionStage::LocalConfig);
}

void TestProxyClient::httpConnectRejectsOversizedHeaders()
{
    MockTcpServer server([](SocketHandle fd) {
        readUntilDoubleCrLf(fd);
        const QByteArray huge = "HTTP/1.1 200 OK\r\nX-Pad: "
            + QByteArray(20 * 1024, 'A') + "\r\n\r\n";
        writeAll(fd, huge.constData(), static_cast<size_t>(huge.size()));
    });
    QVERIFY(server.isValid());

    ProxyConnectRequest req;
    req.config.type = ProxyType::Http;
    req.config.host = QStringLiteral("127.0.0.1");
    req.config.port = server.port();
    req.targetHost = QStringLiteral("example.com");
    req.targetPort = 22;
    req.timeoutMs = 3000;

    std::atomic<bool> cancel{false};
    ProxyConnectResult res = connectViaProxy(req, cancel);
    QCOMPARE(res.fd, invalidSocket);
    QVERIFY(res.error.contains(QStringLiteral("过大")));
}

void TestProxyClient::cancelledBeforeConnect()
{
    ProxyConnectRequest req;
    req.config.type = ProxyType::Socks5;
    req.config.host = QStringLiteral("127.0.0.1");
    req.config.port = 1080;
    req.targetHost = QStringLiteral("example.com");
    req.targetPort = 22;

    std::atomic<bool> cancel{true};
    ProxyConnectResult res = connectViaProxy(req, cancel);
    QCOMPARE(res.fd, invalidSocket);
    QVERIFY(res.error.contains(QStringLiteral("取消")));
}

QTEST_MAIN(TestProxyClient)
#include "test_proxyclient.moc"
