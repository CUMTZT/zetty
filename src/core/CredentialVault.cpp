#include "core/CredentialVault.h"

#include "core/BoundedIo.h"
#include "core/SecureMemory.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLockFile>
#include <QSaveFile>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <cstring>

namespace zerminal {

namespace {

constexpr int kSaltLen = 16;
constexpr int kKeyLen = 32;
constexpr int kIvLen = 12;
constexpr int kTagLen = 16;
constexpr qint64 kMaxVaultSize = 16 * 1024 * 1024;

QString opensslError()
{
    // Avoid depending on the human-readable error string tables; callers
    // already prefix a specific operation description.
    return QStringLiteral("加密操作失败");
}

QByteArray randomBytes(int length)
{
    QByteArray out(length, '\0');
    if (RAND_bytes(reinterpret_cast<unsigned char *>(out.data()), length) != 1)
        return QByteArray();
    return out;
}

QByteArray vaultAad(int version, int iterations, const QByteArray &salt, const QByteArray &iv)
{
    return QByteArrayLiteral("zerminal-vault-v")
        + QByteArray::number(version)
        + QByteArrayLiteral("\nkdf=pbkdf2-sha256\ncipher=aes-256-gcm\niterations=")
        + QByteArray::number(iterations)
        + QByteArrayLiteral("\nsalt=") + salt.toBase64()
        + QByteArrayLiteral("\niv=") + iv.toBase64();
}

} // namespace

CredentialVault::CredentialVault(const QString &filePath)
    : filePath_(filePath)
{
}

CredentialVault::~CredentialVault()
{
    lock();
}

QString CredentialVault::vaultFilePath(const QString &configDir)
{
    return QDir(configDir).filePath(QStringLiteral("vault.json"));
}

bool CredentialVault::exists() const
{
    return QFileInfo::exists(filePath_) && QFileInfo(filePath_).isFile();
}

bool CredentialVault::deriveKey(const QString &password, const QByteArray &salt, int iterations,
                                QByteArray *key, QString *error) const
{
    if (!key || salt.isEmpty() || iterations <= 0) {
        if (error)
            *error = QStringLiteral("保险库参数无效");
        return false;
    }
    QByteArray pass = password.toUtf8();
    ByteArrayCleanser passCleanser(&pass);
    key->resize(kKeyLen);
    const int ok = PKCS5_PBKDF2_HMAC(pass.constData(), pass.size(),
                                     reinterpret_cast<const unsigned char *>(salt.constData()),
                                     salt.size(), iterations, EVP_sha256(), kKeyLen,
                                     reinterpret_cast<unsigned char *>(key->data()));
    if (ok != 1) {
        cleanseByteArray(key);
        if (error)
            *error = QStringLiteral("无法派生保险库密钥（%1）").arg(opensslError());
        return false;
    }
    return true;
}

bool CredentialVault::decryptEntries(const QString &password, const QByteArray &salt,
                                     int iterations, const QByteArray &iv, const QByteArray &aad,
                                     const QByteArray &tag, const QByteArray &cipherText,
                                     QByteArray *key, QMap<QString, QString> *entries,
                                     QString *error) const
{
    QByteArray derived;
    if (!deriveKey(password, salt, iterations, &derived, error))
        return false;

    QByteArray plain(cipherText.size() + kTagLen, '\0');
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) {
        OPENSSL_cleanse(derived.data(), static_cast<size_t>(derived.size()));
        if (error)
            *error = opensslError();
        return false;
    }

    bool ok = false;
    do {
        if (EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1)
            break;
        if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, iv.size(), nullptr) != 1)
            break;
        if (EVP_DecryptInit_ex(ctx, nullptr, nullptr,
                               reinterpret_cast<const unsigned char *>(derived.constData()),
                               reinterpret_cast<const unsigned char *>(iv.constData())) != 1) {
            break;
        }
        int len = 0;
        int total = 0;
        if (!aad.isEmpty()
            && EVP_DecryptUpdate(ctx, nullptr, &len,
                                 reinterpret_cast<const unsigned char *>(aad.constData()),
                                 aad.size()) != 1) {
            break;
        }
        if (EVP_DecryptUpdate(ctx, reinterpret_cast<unsigned char *>(plain.data()), &len,
                              reinterpret_cast<const unsigned char *>(cipherText.constData()),
                              cipherText.size()) != 1) {
            break;
        }
        total += len;
        unsigned char tagCopy[kTagLen];
        std::memcpy(tagCopy, tag.constData(), kTagLen);
        if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, kTagLen, tagCopy) != 1)
            break;
        int finalLen = 0;
        if (EVP_DecryptFinal_ex(ctx, reinterpret_cast<unsigned char *>(plain.data()) + total,
                                &finalLen) != 1) {
            break;
        }
        total += finalLen;
        plain.truncate(total);
        ok = true;
    } while (false);
    EVP_CIPHER_CTX_free(ctx);

    if (!ok) {
        OPENSSL_cleanse(plain.data(), static_cast<size_t>(plain.size()));
        OPENSSL_cleanse(derived.data(), static_cast<size_t>(derived.size()));
        if (error)
            *error = QStringLiteral("主密码错误或保险库已损坏");
        return false;
    }

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(plain, &parseError);
    OPENSSL_cleanse(plain.data(), static_cast<size_t>(plain.size()));
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        OPENSSL_cleanse(derived.data(), static_cast<size_t>(derived.size()));
        if (error)
            *error = QStringLiteral("保险库内容格式无效");
        return false;
    }
    QMap<QString, QString> parsed;
    const QJsonObject obj = doc.object();
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        if (!it.value().isString()) {
            OPENSSL_cleanse(derived.data(), static_cast<size_t>(derived.size()));
            if (error)
                *error = QStringLiteral("保险库内容格式无效");
            return false;
        }
        parsed.insert(it.key(), it.value().toString());
    }
    if (entries)
        *entries = parsed;
    if (key)
        *key = derived;
    else
        OPENSSL_cleanse(derived.data(), static_cast<size_t>(derived.size()));
    return true;
}

bool CredentialVault::writeEncrypted(const QMap<QString, QString> &entries,
                                     const QByteArray &key, const QByteArray &salt,
                                     int iterations, QString *error)
{
    QJsonObject obj;
    for (auto it = entries.constBegin(); it != entries.constEnd(); ++it)
        obj.insert(it.key(), it.value());
    QByteArray payload = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    ByteArrayCleanser payloadCleanser(&payload);
    if (payload.size() > kMaxVaultSize) {
        if (error)
            *error = QStringLiteral("密码保险库内容过大");
        return false;
    }
    const QByteArray iv = randomBytes(kIvLen);
    if (iv.isEmpty()) {
        if (error)
            *error = QStringLiteral("无法生成随机数（%1）").arg(opensslError());
        return false;
    }
    constexpr int kVaultVersion = 2;
    const QByteArray aad = vaultAad(kVaultVersion, iterations, salt, iv);

    QByteArray cipherText(payload.size() + kTagLen, '\0');
    QByteArray tag(kTagLen, '\0');
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) {
        if (error)
            *error = opensslError();
        return false;
    }
    bool ok = false;
    do {
        if (EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1)
            break;
        if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, iv.size(), nullptr) != 1)
            break;
        if (EVP_EncryptInit_ex(ctx, nullptr, nullptr,
                               reinterpret_cast<const unsigned char *>(key.constData()),
                               reinterpret_cast<const unsigned char *>(iv.constData())) != 1) {
            break;
        }
        int len = 0;
        int total = 0;
        if (EVP_EncryptUpdate(ctx, nullptr, &len,
                              reinterpret_cast<const unsigned char *>(aad.constData()),
                              aad.size()) != 1) {
            break;
        }
        if (EVP_EncryptUpdate(ctx, reinterpret_cast<unsigned char *>(cipherText.data()), &len,
                              reinterpret_cast<const unsigned char *>(payload.constData()),
                              payload.size()) != 1) {
            break;
        }
        total += len;
        int finalLen = 0;
        if (EVP_EncryptFinal_ex(ctx, reinterpret_cast<unsigned char *>(cipherText.data()) + total,
                                &finalLen) != 1) {
            break;
        }
        total += finalLen;
        if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, kTagLen, tag.data()) != 1)
            break;
        cipherText.truncate(total);
        ok = true;
    } while (false);
    EVP_CIPHER_CTX_free(ctx);
    if (!ok) {
        if (error)
            *error = QStringLiteral("无法加密保险库（%1）").arg(opensslError());
        return false;
    }

    QJsonObject root;
    root.insert(QStringLiteral("version"), kVaultVersion);
    root.insert(QStringLiteral("kdf"), QStringLiteral("pbkdf2-sha256"));
    root.insert(QStringLiteral("iterations"), iterations);
    root.insert(QStringLiteral("cipher"), QStringLiteral("aes-256-gcm"));
    root.insert(QStringLiteral("salt"), QString::fromLatin1(salt.toBase64()));
    root.insert(QStringLiteral("iv"), QString::fromLatin1(iv.toBase64()));
    root.insert(QStringLiteral("tag"), QString::fromLatin1(tag.toBase64()));
    root.insert(QStringLiteral("ciphertext"), QString::fromLatin1(cipherText.toBase64()));

    const QString dir = QFileInfo(filePath_).absolutePath();
    if (!QDir().mkpath(dir)) {
        if (error)
            *error = QStringLiteral("无法创建保险库目录 %1").arg(dir);
        return false;
    }
    QLockFile vaultLock(filePath_ + QStringLiteral(".lock"));
    vaultLock.setStaleLockTime(30000);
    if (!vaultLock.tryLock(2000)) {
        if (error)
            *error = QStringLiteral("无法锁定密码保险库（可能正被其他进程写入）");
        return false;
    }
    QSaveFile file(filePath_);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error)
            *error = QStringLiteral("无法写入密码保险库：%1").arg(file.errorString());
        return false;
    }
    if (!file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
        if (error)
            *error = QStringLiteral("无法设置密码保险库权限：%1").arg(file.errorString());
        file.cancelWriting();
        return false;
    }
    const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (bytes.size() > kMaxVaultSize) {
        if (error)
            *error = QStringLiteral("密码保险库文件过大");
        file.cancelWriting();
        return false;
    }
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        if (error)
            *error = QStringLiteral("无法保存密码保险库：%1").arg(file.errorString());
        return false;
    }
    ++writeRevision_;
    return true;
}

bool CredentialVault::create(const QString &masterPassword, QString *error)
{
    if (exists()) {
        if (error)
            *error = QStringLiteral("密码保险库已存在");
        return false;
    }
    if (masterPassword.size() < minimumMasterPasswordLength()) {
        if (error)
            *error = QStringLiteral("主密码至少需要 %1 个字符").arg(minimumMasterPasswordLength());
        return false;
    }
    const QByteArray salt = randomBytes(kSaltLen);
    if (salt.isEmpty()) {
        if (error)
            *error = opensslError();
        return false;
    }
    QByteArray key;
    ByteArrayCleanser keyCleanser(&key);
    if (!deriveKey(masterPassword, salt, kdfIterations(), &key, error))
        return false;
    QMap<QString, QString> empty;
    if (!writeEncrypted(empty, key, salt, kdfIterations(), error))
        return false;
    unlocked_ = true;
    cleanseByteArray(&key_);
    key_ = key;
    salt_ = salt;
    iterations_ = kdfIterations();
    secrets_ = empty;
    return true;
}

bool CredentialVault::unlock(const QString &masterPassword, QString *error)
{
    if (unlocked_) {
        if (error)
            error->clear();
        return true;
    }
    QByteArray raw;
    QString readError;
    if (!readRegularFileBounded(filePath_, kMaxVaultSize, &raw, &readError)) {
        if (error) {
            *error = raw.isEmpty() && !QFileInfo::exists(filePath_) && !QFileInfo(filePath_).isSymLink()
                ? QStringLiteral("密码保险库尚未创建")
                : QStringLiteral("无法读取密码保险库：%1").arg(readError);
        }
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error)
            *error = QStringLiteral("密码保险库文件格式无效");
        return false;
    }
    const QJsonObject root = doc.object();

    const int version = root.value(QStringLiteral("version")).toInt();
    if ((version != 1 && version != 2)
        || root.value(QStringLiteral("kdf")).toString() != QLatin1String("pbkdf2-sha256")
        || root.value(QStringLiteral("cipher")).toString() != QLatin1String("aes-256-gcm")) {
        if (error)
            *error = QStringLiteral("密码保险库使用了不支持的格式版本");
        return false;
    }
    const int iterations = root.value(QStringLiteral("iterations")).toInt();
    if (iterations < 10000 || iterations > 5000000) {
        if (error)
            *error = QStringLiteral("密码保险库的 KDF 参数无效");
        return false;
    }
    const auto decodeBase64 = [](const QJsonValue &value) -> QByteArray {
        const QByteArray encoded = value.toString().toLatin1();
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
        return QByteArray::fromBase64(encoded, QByteArray::AbortOnBase64DecodingErrors);
#else
        return QByteArray::fromBase64(encoded);
#endif
    };
    const QByteArray salt = decodeBase64(root.value(QStringLiteral("salt")));
    const QByteArray iv = decodeBase64(root.value(QStringLiteral("iv")));
    const QByteArray tag = decodeBase64(root.value(QStringLiteral("tag")));
    const QByteArray cipherText = decodeBase64(root.value(QStringLiteral("ciphertext")));
    if (salt.size() != kSaltLen || iv.size() != kIvLen || tag.size() != kTagLen
        || cipherText.isEmpty()) {
        if (error)
            *error = QStringLiteral("密码保险库文件已损坏");
        return false;
    }

    QMap<QString, QString> entries;
    QByteArray derived;
    const QByteArray aad = version >= 2 ? vaultAad(version, iterations, salt, iv) : QByteArray();
    if (!decryptEntries(masterPassword, salt, iterations, iv, aad, tag, cipherText, &derived,
                        &entries, error)) {
        return false;
    }
    unlocked_ = true;
    cleanseByteArray(&key_);
    key_ = derived;
    cleanseByteArray(&derived);
    salt_ = salt;
    iterations_ = iterations;
    secrets_ = entries;
    return true;
}

void CredentialVault::lock()
{
    cleanseByteArray(&key_);
    cleanseByteArray(&salt_);
    iterations_ = 0;
    for (auto it = secrets_.begin(); it != secrets_.end(); ++it)
        cleanseString(&it.value());
    secrets_.clear();
    unlocked_ = false;
}

bool CredentialVault::changeMasterPassword(const QString &newMasterPassword, QString *error)
{
    if (!unlocked_) {
        if (error)
            *error = QStringLiteral("请先解锁密码保险库");
        return false;
    }
    if (newMasterPassword.size() < minimumMasterPasswordLength()) {
        if (error)
            *error = QStringLiteral("主密码至少需要 %1 个字符").arg(minimumMasterPasswordLength());
        return false;
    }
    const QByteArray newSalt = randomBytes(kSaltLen);
    if (newSalt.isEmpty()) {
        if (error)
            *error = opensslError();
        return false;
    }
    QByteArray newKey;
    ByteArrayCleanser newKeyCleanser(&newKey);
    if (!deriveKey(newMasterPassword, newSalt, kdfIterations(), &newKey, error))
        return false;
    if (!writeEncrypted(secrets_, newKey, newSalt, kdfIterations(), error))
        return false;
    cleanseByteArray(&key_);
    key_ = newKey;
    salt_ = newSalt;
    iterations_ = kdfIterations();
    return true;
}

QStringList CredentialVault::keys() const
{
    return secrets_.keys();
}

bool CredentialVault::contains(const QString &key) const
{
    return unlocked_ && secrets_.contains(key);
}

QString CredentialVault::secret(const QString &key) const
{
    if (!unlocked_)
        return QString();
    return secrets_.value(key);
}

bool CredentialVault::setSecret(const QString &key, const QString &secret, QString *error)
{
    if (!unlocked_) {
        if (error)
            *error = QStringLiteral("请先解锁密码保险库");
        return false;
    }
    if (key.trimmed().isEmpty()) {
        if (error)
            *error = QStringLiteral("保险库条目名称不能为空");
        return false;
    }
    QMap<QString, QString> updated = secrets_;
    if (secret.trimmed().isEmpty())
        updated.remove(key);
    else
        updated.insert(key, secret);
    if (!writeEncrypted(updated, key_, salt_, iterations_, error))
        return false;
    auto old = secrets_.find(key);
    if (old != secrets_.end())
        cleanseString(&old.value());
    secrets_ = updated;
    return true;
}

bool CredentialVault::removeSecret(const QString &key, QString *error)
{
    if (!unlocked_) {
        if (error)
            *error = QStringLiteral("请先解锁密码保险库");
        return false;
    }
    if (!secrets_.contains(key)) {
        if (error)
            error->clear();
        return true;
    }
    QMap<QString, QString> updated = secrets_;
    updated.remove(key);
    if (!writeEncrypted(updated, key_, salt_, iterations_, error))
        return false;
    auto old = secrets_.find(key);
    if (old != secrets_.end())
        cleanseString(&old.value());
    secrets_ = updated;
    return true;
}

} // namespace zerminal
