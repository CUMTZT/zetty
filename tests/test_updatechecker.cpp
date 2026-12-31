#include "core/UpdateChecker.h"

#include <QEventLoop>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QtTest>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

using namespace zerminal;

namespace {

struct TestKeyPair {
    QByteArray privatePem;
    QByteArray publicPem;
    EVP_PKEY *pkey = nullptr;

    ~TestKeyPair()
    {
        if (pkey)
            EVP_PKEY_free(pkey);
    }
};

bool generateEd25519(TestKeyPair *out)
{
    EVP_PKEY_CTX *kctx = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr);
    if (!kctx)
        return false;
    EVP_PKEY *pkey = nullptr;
    const bool ok = EVP_PKEY_keygen_init(kctx) == 1
        && EVP_PKEY_keygen(kctx, &pkey) == 1;
    EVP_PKEY_CTX_free(kctx);
    if (!ok || !pkey)
        return false;
    out->pkey = pkey;
    BIO *pubBio = BIO_new(BIO_s_mem());
    PEM_write_bio_PUBKEY(pubBio, pkey);
    char *pubData = nullptr;
    const long pubLen = BIO_get_mem_data(pubBio, &pubData);
    out->publicPem = QByteArray(pubData, static_cast<int>(pubLen));
    BIO_free(pubBio);
    return true;
}

QByteArray signEd25519(EVP_PKEY *pkey, const QByteArray &data)
{
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    size_t sigLen = 0;
    QByteArray sig;
    if (ctx
        && EVP_DigestSignInit(ctx, nullptr, nullptr, nullptr, pkey) == 1
        && EVP_DigestSign(ctx, nullptr, &sigLen,
                          reinterpret_cast<const unsigned char *>(data.constData()),
                          static_cast<size_t>(data.size())) == 1) {
        sig.resize(static_cast<int>(sigLen));
        if (EVP_DigestSign(ctx,
                           reinterpret_cast<unsigned char *>(sig.data()), &sigLen,
                           reinterpret_cast<const unsigned char *>(data.constData()),
                           static_cast<size_t>(data.size())) == 1) {
            sig.resize(static_cast<int>(sigLen));
        } else {
            sig.clear();
        }
    }
    if (ctx)
        EVP_MD_CTX_free(ctx);
    return sig;
}

} // namespace

class TestUpdateChecker : public QObject {
    Q_OBJECT

private slots:
    void comparesVersionsNumerically();
    void verifiesManifestSignatureAndRejectsTampering();
    void rejectsUnsafeAssetSchemes();
    void defaultPublicKeyIsValidEd25519();
    void fetchesAndVerifiesOverHttp();
};

void TestUpdateChecker::comparesVersionsNumerically()
{
    QCOMPARE(UpdateChecker::compareVersions(QStringLiteral("0.1.0"),
                                            QStringLiteral("0.1.0")), 0);
    QCOMPARE(UpdateChecker::compareVersions(QStringLiteral("0.1.0"),
                                            QStringLiteral("0.2.0")), -1);
    QCOMPARE(UpdateChecker::compareVersions(QStringLiteral("0.2.0"),
                                            QStringLiteral("0.10.0")), -1);
    QCOMPARE(UpdateChecker::compareVersions(QStringLiteral("v1.0.0"),
                                            QStringLiteral("0.9.9")), 1);
    QCOMPARE(UpdateChecker::compareVersions(QStringLiteral("0.2.0-beta.1"),
                                            QStringLiteral("0.2.0")), -1);
}

void TestUpdateChecker::verifiesManifestSignatureAndRejectsTampering()
{
    TestKeyPair kp;
    QVERIFY(generateEd25519(&kp));
    TestKeyPair other;
    QVERIFY(generateEd25519(&other));

    const QJsonObject doc{
        {QStringLiteral("version"), QStringLiteral("0.2.0")},
        {QStringLiteral("releaseDate"), QStringLiteral("2026-12-30T00:00:00Z")},
        {QStringLiteral("notes"), QStringLiteral("test release")},
        {QStringLiteral("platforms"),
         QJsonObject{
             {QStringLiteral("linux-amd64-deb"),
              QJsonObject{
                  {QStringLiteral("file"), QStringLiteral("zerminal_0.2.0_amd64.deb")},
                  {QStringLiteral("url"), QStringLiteral("http://47.94.215.223:18080/zerminal/releases/0.2.0/zerminal_0.2.0_amd64.deb")},
                  {QStringLiteral("sha256"), QStringLiteral("abc123")},
                  {QStringLiteral("size"), 12345},
              }},
         }},
    };
    const QByteArray json = QJsonDocument(doc).toJson(QJsonDocument::Indented);
    const QByteArray sig = signEd25519(kp.pkey, json);
    QCOMPARE(sig.size(), UpdateChecker::kEd25519SignatureBytes);

    UpdateManifest manifest;
    QString error;
    QVERIFY2(UpdateChecker::parseVerifiedManifest(json, sig, kp.publicPem,
                                                  &manifest, &error),
             qPrintable(error));
    QCOMPARE(manifest.version, QStringLiteral("0.2.0"));
    QVERIFY(manifest.platforms.contains(QStringLiteral("linux-amd64-deb")));
    QCOMPARE(manifest.platforms.value(QStringLiteral("linux-amd64-deb")).size, 12345LL);

    // Tampered manifest must fail signature verification.
    QByteArray tampered = json;
    tampered.replace("0.2.0", "9.9.9");
    QVERIFY(!UpdateChecker::parseVerifiedManifest(tampered, sig, kp.publicPem,
                                                  &manifest, &error));

    // Wrong public key must fail.
    QVERIFY(!UpdateChecker::parseVerifiedManifest(json, sig, other.publicPem,
                                                  &manifest, &error));

    // Truncated signature must fail.
    QVERIFY(!UpdateChecker::parseVerifiedManifest(json, sig.left(32), kp.publicPem,
                                                  &manifest, &error));
}

void TestUpdateChecker::rejectsUnsafeAssetSchemes()
{
    TestKeyPair kp;
    QVERIFY(generateEd25519(&kp));
    const QJsonObject doc{
        {QStringLiteral("version"), QStringLiteral("0.3.0")},
        {QStringLiteral("platforms"),
         QJsonObject{
             {QStringLiteral("linux-amd64-deb"),
              QJsonObject{{QStringLiteral("url"), QStringLiteral("file:///tmp/evil.deb")}}},
             {QStringLiteral("macos-arm64-dmg"),
              QJsonObject{{QStringLiteral("url"), QStringLiteral("javascript:alert(1)")}}},
             {QStringLiteral("windows-x64-msi"),
              QJsonObject{{QStringLiteral("url"), QStringLiteral("https://example.com/z.msi")}}},
         }},
    };
    const QByteArray json = QJsonDocument(doc).toJson(QJsonDocument::Compact);
    const QByteArray sig = signEd25519(kp.pkey, json);
    UpdateManifest manifest;
    QString error;
    QVERIFY2(UpdateChecker::parseVerifiedManifest(json, sig, kp.publicPem,
                                                  &manifest, &error),
             qPrintable(error));
    QVERIFY(!manifest.platforms.contains(QStringLiteral("linux-amd64-deb")));
    QVERIFY(!manifest.platforms.contains(QStringLiteral("macos-arm64-dmg")));
    QVERIFY(manifest.platforms.contains(QStringLiteral("windows-x64-msi")));
}

void TestUpdateChecker::defaultPublicKeyIsValidEd25519()
{
    QString error;
    QByteArray dummySig(UpdateChecker::kEd25519SignatureBytes, '\0');
    QVERIFY(!UpdateChecker::verifyEd25519Signature(
        QByteArrayLiteral("hello"), dummySig,
        UpdateChecker::defaultPublicKeyPem(), &error));
    QVERIFY(error.contains(QStringLiteral("签名校验失败")));
}

void TestUpdateChecker::fetchesAndVerifiesOverHttp()
{
    TestKeyPair kp;
    QVERIFY(generateEd25519(&kp));
    const QByteArray json = QJsonDocument(QJsonObject{
        {QStringLiteral("version"), QStringLiteral("0.2.0")},
        {QStringLiteral("notes"), QStringLiteral("ok")},
        {QStringLiteral("platforms"), QJsonObject{}},
    }).toJson(QJsonDocument::Compact);
    const QByteArray sig = signEd25519(kp.pkey, json);

    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&]() {
        while (QTcpSocket *sock = server.nextPendingConnection()) {
            QObject::connect(sock, &QTcpSocket::readyRead, sock, [sock, json, sig]() {
                const QByteArray req = sock->readAll();
                const bool wantSig = req.startsWith("GET /latest.json.sig");
                const QByteArray body = wantSig ? sig : json;
                const QByteArray resp =
                    "HTTP/1.1 200 OK\r\n"
                    "Content-Length: " + QByteArray::number(body.size()) + "\r\n"
                    "Connection: close\r\n\r\n" + body;
                sock->write(resp);
                sock->disconnectFromHost();
            });
            QObject::connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
        }
    });

    UpdateChecker checker;
    checker.setManifestUrl(QUrl(QStringLiteral("http://127.0.0.1:%1/latest.json")
                                    .arg(server.serverPort())));
    checker.setPublicKeyPem(kp.publicPem);
    checker.setCurrentVersion(QStringLiteral("0.1.0"));

    bool received = false;
    UpdateCheckResult result;
    QEventLoop loop;
    QObject::connect(&checker, &UpdateChecker::checkFinished, &loop,
                     [&](const UpdateCheckResult &r) {
                         result = r;
                         received = true;
                         loop.quit();
                     });
    QTimer::singleShot(5000, &loop, &QEventLoop::quit);
    checker.checkForUpdates();
    loop.exec();
    QVERIFY(received);
    QVERIFY2(result.ok, qPrintable(result.error));
    QVERIFY(result.updateAvailable);
    QCOMPARE(result.latestVersion, QStringLiteral("0.2.0"));
}

QTEST_GUILESS_MAIN(TestUpdateChecker)
#include "test_updatechecker.moc"
