#pragma once

#include "core/SecretBuffer.h"

#include <QByteArray>
#include <QMap>
#include <QString>
#include <QtGlobal>

namespace zerminal {

/// A small encrypted credential store for the built-in SSH backend.
///
/// vault.json stores a PBKDF2-HMAC-SHA256 derived key (AES-256-GCM) over a JSON
/// map of opaque keys to secrets. Passwords and key passphrases never appear in
/// config.json. The vault is unlocked with a master password once per run; the
/// derived key is kept in memory only until lock()/destruction.
class CredentialVault {
public:
    explicit CredentialVault(const QString &filePath);
    ~CredentialVault();
    CredentialVault(const CredentialVault &) = delete;
    CredentialVault &operator=(const CredentialVault &) = delete;

    static QString vaultFilePath(const QString &configDir);
    static int minimumMasterPasswordLength() { return 8; }
    static int kdfIterations() { return 210000; }

    QString filePath() const { return filePath_; }
    /// Monotonically increasing in-process write counter.  UI coordinators use
    /// it to detect writes performed through the shared vault while a dialog
    /// is open.
    quint64 writeRevision() const { return writeRevision_; }
    bool exists() const;
    bool isUnlocked() const { return unlocked_; }

    /// Creates a new empty vault. Fails if the file already exists.
    bool create(const QString &masterPassword, QString *error = nullptr);
    /// Decrypts the vault. Returns false with a user-facing error message on
    /// wrong master password or corrupted file.
    bool unlock(const QString &masterPassword, QString *error = nullptr);
    void lock();
    bool changeMasterPassword(const QString &newMasterPassword, QString *error = nullptr);

    QStringList keys() const;
    bool contains(const QString &key) const;
    QString secret(const QString &key) const;
    /// Empty/whitespace-only secrets are removed instead of stored.
    bool setSecret(const QString &key, const QString &secret, QString *error = nullptr);
    bool removeSecret(const QString &key, QString *error = nullptr);

private:
    bool deriveKey(const QString &password, const QByteArray &salt, int iterations,
                   SecretBuffer *key, QString *error) const;
    bool decryptEntries(const QString &password, const QByteArray &salt, int iterations,
                        const QByteArray &iv, const QByteArray &aad, const QByteArray &tag,
                        const QByteArray &cipherText, SecretBuffer *key,
                        QMap<QString, QString> *entries, QString *error) const;
    bool writeEncrypted(const QMap<QString, QString> &entries, const SecretBuffer &key,
                        const QByteArray &salt, int iterations, QString *error);

    QString filePath_;
    bool unlocked_ = false;
    SecretBuffer key_;
    QByteArray salt_;
    int iterations_ = 0;
    quint64 writeRevision_ = 0;
    QMap<QString, QString> secrets_;
};

} // namespace zerminal

