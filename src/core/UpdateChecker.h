#pragma once

#include <QByteArray>
#include <QMap>
#include <QMetaType>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>

class QNetworkAccessManager;
class QNetworkReply;
class QTimer;

namespace zerminal {

struct UpdatePlatformAsset {
    QString file;
    QUrl url;
    QString sha256;
    qint64 size = 0;
};

struct UpdateManifest {
    QString version;
    QString releaseDate;
    QString notes;
    QMap<QString, UpdatePlatformAsset> platforms;
};

struct UpdateCheckResult {
    bool ok = false;
    bool updateAvailable = false;
    QString currentVersion;
    QString latestVersion;
    QString releaseDate;
    QString notes;
    bool hasAsset = false;
    UpdatePlatformAsset asset;
    QString error;
};

/// Offline-first, user-initiated update checker backed by a static manifest
/// server.  Manifests are verified with an embedded Ed25519 public key before
/// any JSON field is trusted.
class UpdateChecker : public QObject {
    Q_OBJECT

public:
    static constexpr int kMaxManifestBytes = 256 * 1024;
    static constexpr int kEd25519SignatureBytes = 64;

    explicit UpdateChecker(QObject *parent = nullptr);
    ~UpdateChecker() override;

    static QUrl defaultManifestUrl();
    static QByteArray defaultPublicKeyPem();
    static QString currentPlatformKey();
    static int compareVersions(const QString &lhs, const QString &rhs);
    static bool verifyEd25519Signature(const QByteArray &data,
                                       const QByteArray &signature,
                                       const QByteArray &publicKeyPem,
                                       QString *error = nullptr);
    static bool parseVerifiedManifest(const QByteArray &jsonBytes,
                                      const QByteArray &signatureBytes,
                                      const QByteArray &publicKeyPem,
                                      UpdateManifest *out,
                                      QString *error = nullptr);

    void setManifestUrl(const QUrl &url) { manifestUrl_ = url; }
    void setPublicKeyPem(const QByteArray &pem) { publicKeyPem_ = pem; }
    void setCurrentVersion(const QString &version) { currentVersion_ = version; }
    bool isChecking() const { return checking_; }

    void checkForUpdates();
    void cancel();

signals:
    void checkFinished(const UpdateCheckResult &result);

private:
    void fetchUrl(const QUrl &url, int maxBytes, bool isSignature);
    void finishWithError(const QString &message);
    void finishWithManifest(const QByteArray &manifestBytes,
                            const QByteArray &signatureBytes);

    QNetworkAccessManager *network_ = nullptr;
    QPointer<QNetworkReply> activeReply_;
    QTimer *timeoutTimer_ = nullptr;
    QUrl manifestUrl_;
    QByteArray publicKeyPem_;
    QString currentVersion_;
    QByteArray pendingManifest_;
    QByteArray pendingBuffer_;
    bool checking_ = false;
};

} // namespace zerminal

Q_DECLARE_METATYPE(zerminal::UpdateCheckResult)
