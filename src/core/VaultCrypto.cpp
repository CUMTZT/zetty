#include "core/VaultCrypto.h"

#include "core/SecureMemory.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <cstring>
#include <QCoreApplication>

namespace zetty {
namespace vault_crypto {

namespace {

bool isPowerOfTwo(quint64 value)
{
    return value != 0 && (value & (value - 1)) == 0;
}

} // namespace

QString opensslGenericError()
{
    return QCoreApplication::translate("zetty", "加密操作失败");
}

QByteArray randomBytes(int length)
{
    if (length <= 0)
        return QByteArray();
    QByteArray out(length, '\0');
    if (RAND_bytes(reinterpret_cast<unsigned char *>(out.data()), length) != 1)
        return QByteArray();
    return out;
}

bool constantTimeEqual(const char *a, const char *b, int size)
{
    if (!a || !b || size < 0)
        return false;
    return CRYPTO_memcmp(a, b, static_cast<size_t>(size)) == 0;
}

bool validateScryptParams(const ScryptParams &params, QString *error)
{
    const auto fail = [error](const QString &msg) {
        if (error)
            *error = msg;
        return false;
    };
    if (params.dkLen != kKeyLen)
        return fail(QCoreApplication::translate("zetty", "密码保险库的 KDF 输出长度无效"));
    if (params.n < 1024 || params.n > 1048576 || !isPowerOfTwo(params.n))
        return fail(QCoreApplication::translate("zetty", "密码保险库的 scrypt N 参数无效"));
    if (params.r < 1 || params.r > 32)
        return fail(QCoreApplication::translate("zetty", "密码保险库的 scrypt r 参数无效"));
    if (params.p < 1 || params.p > 8)
        return fail(QCoreApplication::translate("zetty", "密码保险库的 scrypt p 参数无效"));
    // Guard against overflow and DoS before asking OpenSSL to allocate memory.
    const quint64 nr = params.n * params.r;
    if (nr > kMaxScryptMemoryBytes / 128ULL)
        return fail(QCoreApplication::translate("zetty", "密码保险库的 scrypt 内存参数超出安全上限"));
    const quint64 totalMem = 128ULL * nr;
    if (totalMem > kMaxScryptMemoryBytes)
        return fail(QCoreApplication::translate("zetty", "密码保险库的 scrypt 内存参数超出安全上限"));
    return true;
}

QByteArray canonicalScryptParams(const ScryptParams &params)
{
    return QByteArrayLiteral("n=") + QByteArray::number(params.n)
        + QByteArrayLiteral(",r=") + QByteArray::number(params.r)
        + QByteArrayLiteral(",p=") + QByteArray::number(params.p)
        + QByteArrayLiteral(",dkLen=") + QByteArray::number(params.dkLen);
}

bool deriveKeyPbkdf2(const QString &password, const QByteArray &salt,
                     int iterations, SecretBuffer *key, QString *error)
{
    if (!key || salt.isEmpty() || iterations <= 0) {
        if (error)
            *error = QCoreApplication::translate("zetty", "保险库参数无效");
        return false;
    }
    QByteArray pass = password.toUtf8();
    ByteArrayCleanser passCleanser(&pass);
    key->resize(kKeyLen);
    const int ok = PKCS5_PBKDF2_HMAC(
        pass.constData(), pass.size(),
        reinterpret_cast<const unsigned char *>(salt.constData()), salt.size(),
        iterations, EVP_sha256(), kKeyLen,
        reinterpret_cast<unsigned char *>(key->data()));
    if (ok != 1) {
        key->clear();
        if (error)
            *error = QCoreApplication::translate("zetty", "无法派生保险库密钥（%1）").arg(opensslGenericError());
        return false;
    }
    return true;
}

bool deriveKeyScrypt(const QString &password, const QByteArray &salt,
                     const ScryptParams &params, SecretBuffer *key,
                     QString *error)
{
    if (!key || salt.isEmpty()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "保险库参数无效");
        return false;
    }
    if (!validateScryptParams(params, error))
        return false;
    QByteArray pass = password.toUtf8();
    ByteArrayCleanser passCleanser(&pass);
    key->resize(params.dkLen);
    const int ok = EVP_PBE_scrypt(
        pass.constData(), static_cast<size_t>(pass.size()),
        reinterpret_cast<const unsigned char *>(salt.constData()),
        static_cast<size_t>(salt.size()), params.n, params.r, params.p,
        kMaxScryptMemoryBytes,
        reinterpret_cast<unsigned char *>(key->data()),
        static_cast<size_t>(params.dkLen));
    if (ok != 1) {
        key->clear();
        if (error)
            *error = QCoreApplication::translate("zetty", "无法派生保险库密钥（%1）").arg(opensslGenericError());
        return false;
    }
    return true;
}

bool aeadEncryptAes256Gcm(const SecretBuffer &key, const QByteArray &iv,
                          const QByteArray &aad, const QByteArray &plain,
                          QByteArray *cipherText, QByteArray *tag,
                          QString *error)
{
    if (key.size() != kKeyLen || iv.size() != kIvLen || !cipherText || !tag) {
        if (error)
            *error = opensslGenericError();
        return false;
    }
    QByteArray out(plain.size() + kTagLen, '\0');
    QByteArray outTag(kTagLen, '\0');
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) {
        if (error)
            *error = opensslGenericError();
        return false;
    }
    bool ok = false;
    do {
        if (EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1)
            break;
        if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, iv.size(), nullptr) != 1)
            break;
        if (EVP_EncryptInit_ex(
                ctx, nullptr, nullptr,
                reinterpret_cast<const unsigned char *>(key.constData()),
                reinterpret_cast<const unsigned char *>(iv.constData())) != 1) {
            break;
        }
        int len = 0;
        int total = 0;
        if (!aad.isEmpty()
            && EVP_EncryptUpdate(ctx, nullptr, &len,
                                 reinterpret_cast<const unsigned char *>(aad.constData()),
                                 aad.size()) != 1) {
            break;
        }
        if (!plain.isEmpty()) {
            if (EVP_EncryptUpdate(ctx, reinterpret_cast<unsigned char *>(out.data()),
                                  &len,
                                  reinterpret_cast<const unsigned char *>(plain.constData()),
                                  plain.size()) != 1) {
                break;
            }
            total += len;
        }
        int finalLen = 0;
        if (EVP_EncryptFinal_ex(
                ctx, reinterpret_cast<unsigned char *>(out.data()) + total,
                &finalLen) != 1) {
            break;
        }
        total += finalLen;
        if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, kTagLen,
                                outTag.data()) != 1) {
            break;
        }
        out.truncate(total);
        ok = true;
    } while (false);
    EVP_CIPHER_CTX_free(ctx);
    if (!ok) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法加密保险库（%1）").arg(opensslGenericError());
        return false;
    }
    *cipherText = out;
    *tag = outTag;
    return true;
}

bool aeadDecryptAes256Gcm(const SecretBuffer &key, const QByteArray &iv,
                          const QByteArray &aad, const QByteArray &tag,
                          const QByteArray &cipherText, QByteArray *plain,
                          QString *error)
{
    if (key.size() != kKeyLen || iv.size() != kIvLen || tag.size() != kTagLen
        || !plain) {
        if (error)
            *error = QCoreApplication::translate("zetty", "主密码错误或保险库已损坏");
        return false;
    }
    QByteArray out(cipherText.size() + kTagLen, '\0');
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx) {
        if (error)
            *error = opensslGenericError();
        return false;
    }
    bool ok = false;
    do {
        if (EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1)
            break;
        if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, iv.size(), nullptr) != 1)
            break;
        if (EVP_DecryptInit_ex(
                ctx, nullptr, nullptr,
                reinterpret_cast<const unsigned char *>(key.constData()),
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
        if (!cipherText.isEmpty()) {
            if (EVP_DecryptUpdate(
                    ctx, reinterpret_cast<unsigned char *>(out.data()), &len,
                    reinterpret_cast<const unsigned char *>(cipherText.constData()),
                    cipherText.size()) != 1) {
                break;
            }
            total += len;
        }
        unsigned char tagCopy[kTagLen];
        std::memcpy(tagCopy, tag.constData(), kTagLen);
        if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, kTagLen, tagCopy) != 1)
            break;
        int finalLen = 0;
        if (EVP_DecryptFinal_ex(
                ctx, reinterpret_cast<unsigned char *>(out.data()) + total,
                &finalLen) != 1) {
            break;
        }
        total += finalLen;
        out.truncate(total);
        ok = true;
    } while (false);
    EVP_CIPHER_CTX_free(ctx);
    if (!ok) {
        OPENSSL_cleanse(out.data(), static_cast<size_t>(out.size()));
        if (error)
            *error = QCoreApplication::translate("zetty", "主密码错误或保险库已损坏");
        return false;
    }
    *plain = out;
    return true;
}

QByteArray legacyVaultAad(int version, int iterations,
                          const QByteArray &salt, const QByteArray &iv)
{
    return QByteArrayLiteral("zetty-vault-v")
        + QByteArray::number(version)
        + QByteArrayLiteral("\nkdf=pbkdf2-sha256\ncipher=aes-256-gcm\niterations=")
        + QByteArray::number(iterations)
        + QByteArrayLiteral("\nsalt=") + salt.toBase64()
        + QByteArrayLiteral("\niv=") + iv.toBase64();
}

QByteArray slotV3Aad(const QString &vaultId, const QString &slotId,
                     const QString &slotType, const QString &kdf,
                     const QByteArray &canonicalParams, const QString &cipher,
                     const QByteArray &salt, const QByteArray &iv)
{
    return QByteArrayLiteral("zetty-vault-slot-v3\nvaultId=")
        + vaultId.toUtf8()
        + QByteArrayLiteral("\nslotId=") + slotId.toUtf8()
        + QByteArrayLiteral("\nslotType=") + slotType.toUtf8()
        + QByteArrayLiteral("\nkdf=") + kdf.toUtf8()
        + QByteArrayLiteral("\nparams=") + canonicalParams
        + QByteArrayLiteral("\ncipher=") + cipher.toUtf8()
        + QByteArrayLiteral("\nsalt=") + salt.toBase64()
        + QByteArrayLiteral("\niv=") + iv.toBase64();
}

QByteArray entryV3Aad(const QString &vaultId, const QString &entryId,
                      const QString &cipher, quint64 rev, bool deleted,
                      const QByteArray &iv)
{
    return QByteArrayLiteral("zetty-vault-entry-v3\nvaultId=")
        + vaultId.toUtf8()
        + QByteArrayLiteral("\nentryId=") + entryId.toUtf8()
        + QByteArrayLiteral("\ncipher=") + cipher.toUtf8()
        + QByteArrayLiteral("\nrev=") + QByteArray::number(rev)
        + QByteArrayLiteral("\ndeleted=") + (deleted ? QByteArrayLiteral("1") : QByteArrayLiteral("0"))
        + QByteArrayLiteral("\niv=") + iv.toBase64();
}

QByteArray decodeBase64Strict(const QString &text)
{
    const QByteArray encoded = text.toLatin1();
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
    return QByteArray::fromBase64(encoded, QByteArray::AbortOnBase64DecodingErrors);
#else
    return QByteArray::fromBase64(encoded);
#endif
}

int estimatePasswordStrength(const QString &password)
{
    if (password.size() < 8)
        return 0;
    bool hasLower = false;
    bool hasUpper = false;
    bool hasDigit = false;
    bool hasSymbol = false;
    for (const QChar ch : password) {
        if (ch.isLower())
            hasLower = true;
        else if (ch.isUpper())
            hasUpper = true;
        else if (ch.isDigit())
            hasDigit = true;
        else
            hasSymbol = true;
    }
    const int classes = (hasLower ? 1 : 0) + (hasUpper ? 1 : 0)
        + (hasDigit ? 1 : 0) + (hasSymbol ? 1 : 0);
    int score = 1;
    if (password.size() >= 12)
        ++score;
    if (password.size() >= 16)
        ++score;
    if (classes >= 3)
        ++score;
    return qBound(1, score, 4);
}

} // namespace vault_crypto
} // namespace zetty
