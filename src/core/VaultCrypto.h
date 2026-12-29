#pragma once

#include "core/SecretBuffer.h"

#include <QByteArray>
#include <QString>
#include <QtGlobal>

namespace zerminal {

namespace vault_crypto {

constexpr int kKeyLen = 32;
constexpr int kIvLen = 12;
constexpr int kTagLen = 16;
constexpr int kLegacySaltLen = 16;
constexpr int kV3SaltLen = 32;
constexpr int kLegacyPbkdf2Iterations = 210000;
constexpr quint64 kMaxScryptMemoryBytes = 256ULL * 1024ULL * 1024ULL;

struct ScryptParams {
    quint64 n = 32768; // 2^15 (32 MiB with r=8, p=1)
    quint64 r = 8;
    quint64 p = 1;
    int dkLen = kKeyLen;

    bool operator==(const ScryptParams &o) const
    {
        return n == o.n && r == o.r && p == o.p && dkLen == o.dkLen;
    }
};

QString opensslGenericError();
QByteArray randomBytes(int length);
bool constantTimeEqual(const char *a, const char *b, int size);

bool validateScryptParams(const ScryptParams &params, QString *error = nullptr);
QByteArray canonicalScryptParams(const ScryptParams &params);

bool deriveKeyPbkdf2(const QString &password, const QByteArray &salt,
                     int iterations, SecretBuffer *key,
                     QString *error = nullptr);
bool deriveKeyScrypt(const QString &password, const QByteArray &salt,
                     const ScryptParams &params, SecretBuffer *key,
                     QString *error = nullptr);

bool aeadEncryptAes256Gcm(const SecretBuffer &key, const QByteArray &iv,
                          const QByteArray &aad, const QByteArray &plain,
                          QByteArray *cipherText, QByteArray *tag,
                          QString *error = nullptr);
bool aeadDecryptAes256Gcm(const SecretBuffer &key, const QByteArray &iv,
                          const QByteArray &aad, const QByteArray &tag,
                          const QByteArray &cipherText, QByteArray *plain,
                          QString *error = nullptr);

QByteArray legacyVaultAad(int version, int iterations,
                          const QByteArray &salt, const QByteArray &iv);
QByteArray slotV3Aad(const QString &vaultId, const QString &slotId,
                     const QString &slotType, const QString &kdf,
                     const QByteArray &canonicalParams, const QString &cipher,
                     const QByteArray &salt, const QByteArray &iv);
QByteArray entryV3Aad(const QString &vaultId, const QString &entryId,
                      const QString &cipher, quint64 rev, bool deleted,
                      const QByteArray &iv);

QByteArray decodeBase64Strict(const QString &text);
/// Local heuristic returning 0 (too short) .. 4 (strong) without network calls.
int estimatePasswordStrength(const QString &password);

} // namespace vault_crypto

} // namespace zerminal
