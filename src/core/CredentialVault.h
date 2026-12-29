#pragma once

#include "core/SecretBuffer.h"
#include "core/VaultCrypto.h"

#include <QByteArray>
#include <QHash>
#include <QMap>
#include <QString>
#include <QtGlobal>

class QJsonObject;

namespace zerminal {

/// Encrypted credential store for SSH passwords, key passphrases, SOCKS5
/// passwords and proxy passwords.
///
/// Newly created vaults use the v3 envelope format:
///   - scrypt (memory-hard KDF, OpenSSL 1.1.1+ & 3.x) derives a KEK that wraps
///     a random 256-bit DEK inside unlockSlots[].
///   - Every entry is encrypted individually with AES-256-GCM under the DEK
///     using an opaque entryId and AAD bound to vaultId/entryId/rev/deleted/iv.
///     Both the logical key name and the secret value reside inside ciphertext.
///   - While unlocked, only the DEK and entry ciphertexts remain in memory;
///     secrets are decrypted on demand into a SecretBuffer and cleansed on drop.
///
/// Legacy v1/v2 PBKDF2-SHA256 vaults remain readable and can be upgraded to v3
/// explicitly via upgradeToV3() while preserving a 0600 backup file.
class CredentialVault {
public:
    explicit CredentialVault(const QString &filePath);
    ~CredentialVault();
    CredentialVault(const CredentialVault &) = delete;
    CredentialVault &operator=(const CredentialVault &) = delete;

    static QString vaultFilePath(const QString &configDir);
    static int minimumMasterPasswordLength() { return 8; }
    static int kdfIterations() { return vault_crypto::kLegacyPbkdf2Iterations; }
    static constexpr int currentFormatVersion() { return 3; }

    QString filePath() const { return filePath_; }
    /// Monotonically increasing in-process write counter.  UI coordinators use
    /// it to detect writes performed through the shared vault while a dialog
    /// is open.
    quint64 writeRevision() const { return writeRevision_; }
    int formatVersion() const { return formatVersion_; }
    QString kdfName() const { return kdfName_; }
    QString vaultId() const { return vaultId_; }
    quint64 revision() const { return revision_; }
    int failedUnlockAttempts() const { return failedUnlockAttempts_; }
    int unlockCooldownSecondsRemaining() const;
    void resetUnlockBackoff();
    bool needsUpgrade() const { return unlocked_ && formatVersion_ > 0 && formatVersion_ < 3; }
    bool exists() const;
    bool isUnlocked() const { return unlocked_; }

    /// Creates a new empty v3 vault. Fails if the file already exists.
    bool create(const QString &masterPassword, QString *error = nullptr);
    /// Decrypts a v1/v2/v3 vault. Returns false with a user-facing error
    /// message on wrong master password or corrupted/tampered file.
    bool unlock(const QString &masterPassword, QString *error = nullptr);
    void lock();
    /// Verifies currentPassword before replacing the master password. On v3
    /// vaults, only the DEK unlock slot is re-wrapped (instant).
    bool changeMasterPassword(const QString &currentPassword,
                              const QString &newMasterPassword,
                              QString *error = nullptr);
    /// Generates a new random DEK and re-encrypts every entry atomically after
    /// verifying currentPassword.
    bool rotateDataKey(const QString &currentPassword, QString *error = nullptr);
    enum class ImportMergePolicy {
        SkipExisting,
        OverwriteExisting,
    };

    struct ImportResult {
        int added = 0;
        int overwritten = 0;
        int skipped = 0;
    };

    /// Upgrades an unlocked legacy v1/v2 vault to v3 after verifying
    /// currentPassword, writing a 0600 backup copy before atomic replacement.
    bool upgradeToV3(const QString &currentPassword, QString *error = nullptr);
    /// Exports all active entries into an independent v3 .zvault backup file
    /// encrypted under exportPassword (0600 permissions).
    bool exportEncrypted(const QString &currentPassword,
                         const QString &exportPassword,
                         const QString &exportFilePath,
                         int *exportedCount = nullptr,
                         QString *error = nullptr) const;
    /// Validates and decrypts an encrypted .zvault (or v1/v2) backup file in
    /// memory before atomically merging entries into the unlocked live vault.
    bool importEncrypted(const QString &importFilePath,
                         const QString &importPassword,
                         ImportMergePolicy policy,
                         ImportResult *result = nullptr,
                         QString *error = nullptr);

    QStringList keys() const;
    bool contains(const QString &key) const;
    /// Decrypts a single entry on demand into an exclusive SecretBuffer.
    bool readSecret(const QString &key, SecretBuffer *out,
                    QString *error = nullptr) const;
    /// Compatibility wrapper returning a QString decrypted on demand.
    QString secret(const QString &key) const;
    /// Empty/whitespace-only secrets are removed instead of stored.
    bool setSecret(const QString &key, const QString &secret,
                   QString *error = nullptr);
    bool removeSecret(const QString &key, QString *error = nullptr);

private:
    struct EncryptedEntry {
        QString entryId;
        QByteArray iv;
        QByteArray tag;
        QByteArray cipherText;
        quint64 rev = 1;
        QString updatedAt;
        bool deleted = false;
    };

    struct UnlockSlot {
        QString id;
        QString type;
        QString kdf;
        vault_crypto::ScryptParams scryptParams;
        QByteArray salt;
        QByteArray iv;
        QByteArray tag;
        QByteArray wrappedDek;
    };

    bool verifyCurrentPassword(const QString &currentPassword,
                               SecretBuffer *verifiedKek,
                               QString *error) const;
    bool encryptEntryRecord(const SecretBuffer &dek, const QString &vaultId,
                            const QString &entryId, const QString &key,
                            const QString &secretValue, quint64 rev,
                            EncryptedEntry *out, QString *error) const;
    bool decryptEntryRecord(const SecretBuffer &dek, const QString &vaultId,
                            const EncryptedEntry &entry, QString *keyOut,
                            SecretBuffer *secretOut, QString *error) const;
    bool wrapDek(const SecretBuffer &kek, const SecretBuffer &dek,
                 const QString &vaultId, const QString &slotId,
                 const vault_crypto::ScryptParams &params,
                 const QByteArray &salt, UnlockSlot *out,
                 QString *error) const;
    bool unwrapDek(const SecretBuffer &kek, const QString &vaultId,
                   const UnlockSlot &slot, SecretBuffer *dekOut,
                   QString *error) const;
    bool writeAtomic(const QByteArray &bytes, QString *error);
    QByteArray serializeV3(const QString &vaultId, quint64 revision,
                           const UnlockSlot &slot,
                           const QMap<QString, EncryptedEntry> &entries,
                           const QString &formatTag = QString()) const;
    bool writeV3(const QString &vaultId, quint64 revision,
                 const UnlockSlot &slot,
                 const QMap<QString, EncryptedEntry> &entries,
                 QString *error);
    bool writeLegacyV2(const QMap<QString, EncryptedEntry> &entries,
                       const SecretBuffer &dek, const SecretBuffer &legacyKey,
                       const QByteArray &salt, int iterations, QString *error);
    bool decryptV3Object(const QJsonObject &root, const QString &password,
                         QString *vaultIdOut, quint64 *revisionOut,
                         SecretBuffer *dekOut, UnlockSlot *slotOut,
                         QMap<QString, EncryptedEntry> *entriesOut,
                         QHash<QString, QString> *keyIndexOut,
                         QString *error) const;
    bool decryptLegacyObject(const QJsonObject &root, int version,
                             const QString &password,
                             QString *ephemeralVaultIdOut,
                             SecretBuffer *ephemeralDekOut,
                             SecretBuffer *legacyKeyOut,
                             QByteArray *legacySaltOut,
                             int *legacyIterationsOut,
                             QMap<QString, EncryptedEntry> *entriesOut,
                             QHash<QString, QString> *keyIndexOut,
                             QString *error) const;
    bool unlockV3(const QJsonObject &root, const QString &masterPassword,
                  QString *error);
    bool unlockLegacy(const QJsonObject &root, int version,
                      const QString &masterPassword, QString *error);
    bool writeBackupFile(const QString &backupPath, QString *error) const;
    bool writeRollingBackup(QString *error) const;

    QString filePath_;
    bool unlocked_ = false;
    int formatVersion_ = 0;
    QString kdfName_;
    QString vaultId_;
    quint64 revision_ = 0;
    quint64 writeRevision_ = 0;
    int failedUnlockAttempts_ = 0;
    qint64 unlockCooldownUntilMs_ = 0;
    SecretBuffer dek_;
    UnlockSlot slot_;
    // Used only while operating on an un-upgraded v1/v2 vault.
    SecretBuffer legacyKey_;
    QByteArray legacySalt_;
    int legacyIterations_ = 0;
    // Keyed by opaque random entryId; plain logical keys never sit in memory
    // outside keyToEntryId_ (values remain encrypted in entries_).
    QMap<QString, EncryptedEntry> entries_;
    QHash<QString, QString> keyToEntryId_;
};

} // namespace zerminal
