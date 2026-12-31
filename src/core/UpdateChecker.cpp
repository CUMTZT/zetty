#include "core/UpdateChecker.h"

#include "Version.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSysInfo>
#include <QTimer>
#include <QVector>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <QCoreApplication>

namespace zetty {

namespace {

bool isHttpOrHttps(const QUrl &url)
{
    if (!url.isValid())
        return false;
    const QString scheme = url.scheme().toLower();
    return scheme == QLatin1String("http") || scheme == QLatin1String("https");
}

bool parseVersion(const QString &raw, QVector<int> *numbers, QString *preRelease)
{
    QString text = raw.trimmed();
    if (text.startsWith(QLatin1Char('v')) || text.startsWith(QLatin1Char('V')))
        text.remove(0, 1);
    const int dash = text.indexOf(QLatin1Char('-'));
    const QString core = dash >= 0 ? text.left(dash) : text;
    if (preRelease)
        *preRelease = dash >= 0 ? text.mid(dash + 1) : QString();
    const QStringList parts = core.split(QLatin1Char('.'));
    if (parts.isEmpty() || parts.size() > 4)
        return false;
    numbers->clear();
    for (const QString &part : parts) {
        if (part.isEmpty())
            return false;
        bool ok = false;
        const int value = part.toInt(&ok);
        if (!ok || value < 0)
            return false;
        numbers->append(value);
    }
    while (numbers->size() < 3)
        numbers->append(0);
    return true;
}

} // namespace

UpdateChecker::UpdateChecker(QObject *parent)
    : QObject(parent)
    , network_(new QNetworkAccessManager(this))
    , timeoutTimer_(new QTimer(this))
    , manifestUrl_(defaultManifestUrl())
    , publicKeyPem_(defaultPublicKeyPem())
    , currentVersion_(QStringLiteral(ZETTY_VERSION_STRING))
{
    timeoutTimer_->setSingleShot(true);
    timeoutTimer_->setInterval(10000);
    connect(timeoutTimer_, &QTimer::timeout, this, [this]() {
        if (checking_)
            finishWithError(QCoreApplication::translate("zetty", "检查更新超时，请稍后重试。"));
    });
}

UpdateChecker::~UpdateChecker()
{
    cancel();
}

QUrl UpdateChecker::defaultManifestUrl()
{
    return QUrl(QStringLiteral("http://47.94.215.223:18080/zetty/latest.json"));
}

QByteArray UpdateChecker::defaultPublicKeyPem()
{
    return QByteArrayLiteral(
        "-----BEGIN PUBLIC KEY-----\n"
        "MCowBQYDK2VwAyEA0FHx6qJJ1KMTYe/5CqIErfWIuPJD1QxA9EEuvtaxLa8=\n"
        "-----END PUBLIC KEY-----\n");
}

QString UpdateChecker::currentPlatformKey()
{
    const QString arch = QSysInfo::currentCpuArchitecture().toLower();
    const bool isArm64 = arch.contains(QLatin1String("arm64"))
        || arch.contains(QLatin1String("aarch64"));
#if defined(Q_OS_LINUX)
    return isArm64 ? QStringLiteral("linux-arm64-deb")
                   : QStringLiteral("linux-amd64-deb");
#elif defined(Q_OS_MACOS)
    return isArm64 ? QStringLiteral("macos-arm64-dmg")
                   : QStringLiteral("macos-x86_64-dmg");
#elif defined(Q_OS_WIN)
    return QStringLiteral("windows-x64-msi");
#else
    return QString();
#endif
}

int UpdateChecker::compareVersions(const QString &lhs, const QString &rhs)
{
    QVector<int> a;
    QVector<int> b;
    QString preA;
    QString preB;
    if (!parseVersion(lhs, &a, &preA) || !parseVersion(rhs, &b, &preB))
        return 0;
    const int count = qMax(a.size(), b.size());
    for (int i = 0; i < count; ++i) {
        const int va = i < a.size() ? a.at(i) : 0;
        const int vb = i < b.size() ? b.at(i) : 0;
        if (va != vb)
            return va < vb ? -1 : 1;
    }
    if (preA == preB)
        return 0;
    if (preA.isEmpty())
        return 1;
    if (preB.isEmpty())
        return -1;
    return QString::compare(preA, preB, Qt::CaseInsensitive);
}

bool UpdateChecker::verifyEd25519Signature(const QByteArray &data,
                                           const QByteArray &signature,
                                           const QByteArray &publicKeyPem,
                                           QString *error)
{
    if (signature.size() != kEd25519SignatureBytes) {
        if (error)
            *error = QCoreApplication::translate("zetty", "更新清单签名长度无效。");
        return false;
    }
    if (publicKeyPem.isEmpty()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "缺少更新验签公钥。");
        return false;
    }
    BIO *bio = BIO_new_mem_buf(publicKeyPem.constData(), publicKeyPem.size());
    if (!bio) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法初始化验签公钥缓冲。");
        return false;
    }
    EVP_PKEY *pkey = PEM_read_bio_PUBKEY(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    if (!pkey) {
        if (error)
            *error = QCoreApplication::translate("zetty", "更新验签公钥格式无效。");
        return false;
    }
    if (EVP_PKEY_base_id(pkey) != EVP_PKEY_ED25519) {
        EVP_PKEY_free(pkey);
        if (error)
            *error = QCoreApplication::translate("zetty", "更新验签公钥不是 Ed25519 类型。");
        return false;
    }
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    bool ok = false;
    if (ctx
        && EVP_DigestVerifyInit(ctx, nullptr, nullptr, nullptr, pkey) == 1
        && EVP_DigestVerify(
               ctx,
               reinterpret_cast<const unsigned char *>(signature.constData()),
               static_cast<size_t>(signature.size()),
               reinterpret_cast<const unsigned char *>(data.constData()),
               static_cast<size_t>(data.size()))
            == 1) {
        ok = true;
    }
    if (ctx)
        EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(pkey);
    if (!ok && error)
        *error = QCoreApplication::translate("zetty", "更新清单 Ed25519 签名校验失败，已拒绝本次更新信息。");
    return ok;
}

bool UpdateChecker::parseVerifiedManifest(const QByteArray &jsonBytes,
                                          const QByteArray &signatureBytes,
                                          const QByteArray &publicKeyPem,
                                          UpdateManifest *out,
                                          QString *error)
{
    if (jsonBytes.isEmpty() || jsonBytes.size() > kMaxManifestBytes) {
        if (error)
            *error = QCoreApplication::translate("zetty", "更新清单大小异常。");
        return false;
    }
    if (!verifyEd25519Signature(jsonBytes, signatureBytes, publicKeyPem, error))
        return false;

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "更新清单 JSON 格式无效。");
        return false;
    }
    const QJsonObject root = doc.object();
    const QString version = root.value(QStringLiteral("version")).toString().trimmed();
    QVector<int> parsedNums;
    if (!parseVersion(version, &parsedNums, nullptr)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "更新清单版本号无效。");
        return false;
    }

    UpdateManifest manifest;
    manifest.version = version;
    manifest.releaseDate = root.value(QStringLiteral("releaseDate")).toString().trimmed();
    manifest.notes = root.value(QStringLiteral("notes")).toString().trimmed();
    const QJsonObject platformsObj = root.value(QStringLiteral("platforms")).toObject();
    for (auto it = platformsObj.constBegin(); it != platformsObj.constEnd(); ++it) {
        if (!it.value().isObject())
            continue;
        const QJsonObject o = it.value().toObject();
        const QUrl url(o.value(QStringLiteral("url")).toString().trimmed());
        if (!isHttpOrHttps(url))
            continue;
        UpdatePlatformAsset asset;
        asset.file = o.value(QStringLiteral("file")).toString().trimmed();
        asset.url = url;
        asset.sha256 = o.value(QStringLiteral("sha256")).toString().trimmed().toLower();
        asset.size = static_cast<qint64>(o.value(QStringLiteral("size")).toDouble(0));
        manifest.platforms.insert(it.key(), asset);
    }
    if (out)
        *out = manifest;
    return true;
}

void UpdateChecker::checkForUpdates()
{
    if (checking_)
        return;
    if (!isHttpOrHttps(manifestUrl_)) {
        UpdateCheckResult result;
        result.currentVersion = currentVersion_;
        result.error = QCoreApplication::translate("zetty", "更新源地址无效。");
        emit checkFinished(result);
        return;
    }
    checking_ = true;
    pendingManifest_.clear();
    pendingBuffer_.clear();
    timeoutTimer_->start();
    fetchUrl(manifestUrl_, kMaxManifestBytes, false);
}

void UpdateChecker::cancel()
{
    checking_ = false;
    if (timeoutTimer_)
        timeoutTimer_->stop();
    if (activeReply_) {
        QNetworkReply *reply = activeReply_.data();
        activeReply_.clear();
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    pendingManifest_.clear();
    pendingBuffer_.clear();
}

void UpdateChecker::fetchUrl(const QUrl &url, int maxBytes, bool isSignature)
{
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setRawHeader("Cache-Control", "no-cache");
    request.setRawHeader("User-Agent",
                         QByteArray("Zetty/") + currentVersion_.toUtf8());

    pendingBuffer_.clear();
    QNetworkReply *reply = network_->get(request);
    activeReply_ = reply;

    connect(reply, &QNetworkReply::readyRead, this, [this, reply, maxBytes]() {
        if (!checking_ || activeReply_.data() != reply)
            return;
        pendingBuffer_.append(reply->readAll());
        if (pendingBuffer_.size() > maxBytes)
            finishWithError(QCoreApplication::translate("zetty", "更新响应超过允许大小上限。"));
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, maxBytes, isSignature]() {
        if (activeReply_.data() != reply) {
            reply->deleteLater();
            return;
        }
        activeReply_.clear();
        const QByteArray rest = reply->readAll();
        if (!rest.isEmpty())
            pendingBuffer_.append(rest);
        const QNetworkReply::NetworkError netErr = reply->error();
        const QString errStr = reply->errorString();
        reply->deleteLater();

        if (!checking_)
            return;
        if (pendingBuffer_.size() > maxBytes) {
            finishWithError(QCoreApplication::translate("zetty", "更新响应超过允许大小上限。"));
            return;
        }
        if (netErr != QNetworkReply::NoError) {
            finishWithError(QCoreApplication::translate("zetty", "无法连接更新服务器：%1").arg(errStr));
            return;
        }
        if (!isSignature) {
            pendingManifest_ = pendingBuffer_;
            const QUrl sigUrl(manifestUrl_.toString() + QStringLiteral(".sig"));
            fetchUrl(sigUrl, kEd25519SignatureBytes + 16, true);
        } else {
            finishWithManifest(pendingManifest_, pendingBuffer_);
        }
    });
}

void UpdateChecker::finishWithError(const QString &message)
{
    cancel();
    UpdateCheckResult result;
    result.ok = false;
    result.currentVersion = currentVersion_;
    result.error = message;
    emit checkFinished(result);
}

void UpdateChecker::finishWithManifest(const QByteArray &manifestBytes,
                                       const QByteArray &signatureBytes)
{
    // Copy before cancel(), because callers pass pendingManifest_/pendingBuffer_
    // by reference and cancel() clears both members.
    const QByteArray manifestCopy = manifestBytes;
    const QByteArray signatureCopy = signatureBytes;
    cancel();
    UpdateCheckResult result;
    result.currentVersion = currentVersion_;
    UpdateManifest manifest;
    QString error;
    if (!parseVerifiedManifest(manifestCopy, signatureCopy, publicKeyPem_,
                               &manifest, &error)) {
        result.error = error;
        emit checkFinished(result);
        return;
    }
    result.ok = true;
    result.latestVersion = manifest.version;
    result.releaseDate = manifest.releaseDate;
    result.notes = manifest.notes;
    result.updateAvailable = compareVersions(manifest.version, currentVersion_) > 0;
    const QString platformKey = currentPlatformKey();
    if (!platformKey.isEmpty() && manifest.platforms.contains(platformKey)) {
        result.hasAsset = true;
        result.asset = manifest.platforms.value(platformKey);
    }
    emit checkFinished(result);
}

} // namespace zetty
