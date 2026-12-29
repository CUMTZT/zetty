#include "core/CredentialVault.h"
#include "core/CredentialVaultKey.h"
#include "core/VaultCrypto.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

using namespace zerminal;

class TestCredentialVault : public QObject {
    Q_OBJECT

private slots:
    void createAndPersist();
    void wrongPasswordAndTamper();
    void entrySwapAndSlotParamTamper();
    void scryptDosParametersRejected();
    void masterPasswordChange();
    void masterPasswordRules();
    void rotateDataKey();
    void legacyV2UnlockAndUpgradeToV3();
    void filePermissionsAndPlaintext();
    void whitespaceSecretsPreserved();
    void unlockBackoffAndPasswordStrength();
    void exportAndImportEncryptedBackup();
    void changeMasterPasswordWritesRollingBackup();
    void identityVaultKeyRoundTrip();
};

void TestCredentialVault::createAndPersist()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = CredentialVault::vaultFilePath(dir.path());

    CredentialVault vault(path);
    QVERIFY(!vault.exists());
    QVERIFY(!vault.isUnlocked());
    QString error;
    QVERIFY(!vault.unlock(QStringLiteral("whatever"), &error));
    QVERIFY(!error.isEmpty());

    QVERIFY2(vault.create(QStringLiteral("correct horse battery"), &error), qPrintable(error));
    QVERIFY(vault.exists());
    QVERIFY(vault.isUnlocked());
    QCOMPARE(vault.formatVersion(), 3);
    QCOMPARE(vault.kdfName(), QStringLiteral("scrypt"));
    QVERIFY(!vault.needsUpgrade());
    QVERIFY(!vault.vaultId().isEmpty());
    QVERIFY(vault.keys().isEmpty());

    QVERIFY2(vault.setSecret(QStringLiteral("profile:abc"), QStringLiteral("s3cret!\""), &error),
             qPrintable(error));
    QVERIFY2(vault.setSecret(QStringLiteral("jump:xyz"), QStringLiteral("跳板口令"), &error),
             qPrintable(error));
    QVERIFY(vault.contains(QStringLiteral("profile:abc")));
    QCOMPARE(vault.secret(QStringLiteral("profile:abc")), QStringLiteral("s3cret!\""));
    SecretBuffer buf;
    QVERIFY2(vault.readSecret(QStringLiteral("jump:xyz"), &buf, &error), qPrintable(error));
    QCOMPARE(QString::fromUtf8(buf.constData(), buf.size()), QStringLiteral("跳板口令"));
    QCOMPARE(vault.keys().size(), 2);

    // Setting an empty or whitespace-only secret removes the entry.
    QVERIFY2(vault.setSecret(QStringLiteral("profile:abc"), QString(), &error), qPrintable(error));
    QVERIFY(!vault.contains(QStringLiteral("profile:abc")));
    QVERIFY2(vault.setSecret(QStringLiteral("profile:ws"), QStringLiteral(" \t "), &error),
             qPrintable(error));
    QVERIFY(!vault.contains(QStringLiteral("profile:ws")));
    QCOMPARE(vault.keys(), QStringList{QStringLiteral("jump:xyz")});

    vault.lock();
    QVERIFY(!vault.isUnlocked());
    QVERIFY(!vault.contains(QStringLiteral("jump:xyz")));
    QCOMPARE(vault.secret(QStringLiteral("jump:xyz")), QString());
    QVERIFY(!vault.readSecret(QStringLiteral("jump:xyz"), &buf, &error));
    QVERIFY(vault.keys().isEmpty());

    QVERIFY(!vault.setSecret(QStringLiteral("x"), QStringLiteral("y"), &error));
    QVERIFY(!error.isEmpty());

    QVERIFY2(vault.unlock(QStringLiteral("correct horse battery"), &error), qPrintable(error));
    QCOMPARE(vault.formatVersion(), 3);
    QCOMPARE(vault.secret(QStringLiteral("jump:xyz")), QStringLiteral("跳板口令"));
    QVERIFY(!vault.contains(QStringLiteral("profile:abc")));
    QVERIFY2(vault.removeSecret(QStringLiteral("jump:xyz"), &error), qPrintable(error));
    QVERIFY(vault.keys().isEmpty());
    QVERIFY2(vault.removeSecret(QStringLiteral("missing"), &error), qPrintable(error));

    CredentialVault reopened(path);
    QVERIFY2(reopened.unlock(QStringLiteral("correct horse battery"), &error), qPrintable(error));
    QVERIFY(reopened.keys().isEmpty());
}

void TestCredentialVault::wrongPasswordAndTamper()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = CredentialVault::vaultFilePath(dir.path());
    CredentialVault vault(path);
    QString error;
    QVERIFY2(vault.create(QStringLiteral("master-pass-123"), &error), qPrintable(error));
    QVERIFY2(vault.setSecret(QStringLiteral("profile:p1"), QStringLiteral("top-secret"), &error),
             qPrintable(error));
    vault.lock();

    CredentialVault other(path);
    QVERIFY(!other.unlock(QStringLiteral("wrong-password"), &error));
    QVERIFY(error.contains(QStringLiteral("主密码错误")));
    QVERIFY(!other.isUnlocked());

    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonObject original = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    QVERIFY(original.value(QStringLiteral("version")).toInt() == 3);

    // Tampering an entry's ciphertext must fail GCM authentication.
    QJsonObject tamperedEntry = original;
    QJsonObject entries = tamperedEntry.value(QStringLiteral("entries")).toObject();
    const QString firstId = entries.keys().first();
    QJsonObject entryObj = entries.value(firstId).toObject();
    QByteArray cipher = QByteArray::fromBase64(
        entryObj.value(QStringLiteral("ciphertext")).toString().toLatin1());
    QVERIFY(!cipher.isEmpty());
    cipher[0] = static_cast<char>(cipher[0] ^ 0x01);
    entryObj.insert(QStringLiteral("ciphertext"), QString::fromLatin1(cipher.toBase64()));
    entries.insert(firstId, entryObj);
    tamperedEntry.insert(QStringLiteral("entries"), entries);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(QJsonDocument(tamperedEntry).toJson());
    file.close();

    QVERIFY(!other.unlock(QStringLiteral("master-pass-123"), &error));
    QVERIFY(!other.isUnlocked());

    // Downgrading version metadata must not authenticate.
    QJsonObject downgraded = original;
    downgraded.insert(QStringLiteral("version"), 2);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(QJsonDocument(downgraded).toJson());
    file.close();
    QVERIFY(!other.unlock(QStringLiteral("master-pass-123"), &error));
    QVERIFY(!other.isUnlocked());
}

void TestCredentialVault::entrySwapAndSlotParamTamper()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = CredentialVault::vaultFilePath(dir.path());
    CredentialVault vault(path);
    QString error;
    QVERIFY2(vault.create(QStringLiteral("master-pass-123"), &error), qPrintable(error));
    QVERIFY2(vault.setSecret(QStringLiteral("profile:a:password"),
                             QStringLiteral("secret-a"), &error),
             qPrintable(error));
    QVERIFY2(vault.setSecret(QStringLiteral("profile:b:password"),
                             QStringLiteral("secret-b"), &error),
             qPrintable(error));
    vault.lock();

    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonObject original = QJsonDocument::fromJson(file.readAll()).object();
    file.close();

    // Swapping ciphertext objects between two entryIds must fail entry AAD.
    QJsonObject swapped = original;
    QJsonObject entries = swapped.value(QStringLiteral("entries")).toObject();
    const QStringList ids = entries.keys();
    QCOMPARE(ids.size(), 2);
    const QJsonObject e0 = entries.value(ids.at(0)).toObject();
    const QJsonObject e1 = entries.value(ids.at(1)).toObject();
    entries.insert(ids.at(0), e1);
    entries.insert(ids.at(1), e0);
    swapped.insert(QStringLiteral("entries"), entries);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(QJsonDocument(swapped).toJson());
    file.close();

    CredentialVault other(path);
    QVERIFY(!other.unlock(QStringLiteral("master-pass-123"), &error));
    QVERIFY(!other.isUnlocked());

    // Tampering vaultId must break slot AAD.
    QJsonObject badVaultId = original;
    badVaultId.insert(QStringLiteral("vaultId"),
                      QStringLiteral("00000000-0000-0000-0000-000000000000"));
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(QJsonDocument(badVaultId).toJson());
    file.close();
    QVERIFY(!other.unlock(QStringLiteral("master-pass-123"), &error));
    QVERIFY(!other.isUnlocked());
}

void TestCredentialVault::scryptDosParametersRejected()
{
    vault_crypto::ScryptParams huge;
    huge.n = 1ULL << 26;
    QString error;
    QVERIFY(!vault_crypto::validateScryptParams(huge, &error));
    QVERIFY(!error.isEmpty());

    vault_crypto::ScryptParams notPow2;
    notPow2.n = 3000;
    QVERIFY(!vault_crypto::validateScryptParams(notPow2, &error));

    vault_crypto::ScryptParams overMem;
    overMem.n = 1048576;
    overMem.r = 32;
    QVERIFY(!vault_crypto::validateScryptParams(overMem, &error));
}

void TestCredentialVault::masterPasswordChange()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = CredentialVault::vaultFilePath(dir.path());
    CredentialVault vault(path);
    QString error;
    QVERIFY2(vault.create(QStringLiteral("old-master-pass"), &error), qPrintable(error));
    const QString originalVaultId = vault.vaultId();
    QVERIFY2(vault.setSecret(QStringLiteral("jump:j1"), QStringLiteral("jump-pass"), &error),
             qPrintable(error));
    QVERIFY2(vault.setSecret(QStringLiteral("profile:p1-key"), QStringLiteral("key-passphrase"),
                             &error),
             qPrintable(error));

    // Wrong or empty current password must be rejected.
    QVERIFY(!vault.changeMasterPassword(QString(), QStringLiteral("new-master-pass"), &error));
    QVERIFY(!vault.changeMasterPassword(QStringLiteral("wrong-current"),
                                        QStringLiteral("new-master-pass"), &error));
    QVERIFY(error.contains(QStringLiteral("当前主密码")));

    QVERIFY2(vault.changeMasterPassword(QStringLiteral("old-master-pass"),
                                        QStringLiteral("new-master-pass"), &error),
             qPrintable(error));
    QVERIFY(vault.isUnlocked());
    QCOMPARE(vault.vaultId(), originalVaultId);
    QCOMPARE(vault.secret(QStringLiteral("profile:p1-key")), QStringLiteral("key-passphrase"));
    vault.lock();

    CredentialVault reopened(path);
    QVERIFY(!reopened.unlock(QStringLiteral("old-master-pass"), &error));
    QVERIFY2(reopened.unlock(QStringLiteral("new-master-pass"), &error), qPrintable(error));
    QCOMPARE(reopened.vaultId(), originalVaultId);
    QCOMPARE(reopened.secret(QStringLiteral("jump:j1")), QStringLiteral("jump-pass"));
    QCOMPARE(reopened.secret(QStringLiteral("profile:p1-key")), QStringLiteral("key-passphrase"));
}

void TestCredentialVault::masterPasswordRules()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    CredentialVault vault(CredentialVault::vaultFilePath(dir.path()));
    QString error;
    QVERIFY(!vault.create(QStringLiteral("short"), &error));
    QVERIFY(error.contains(QStringLiteral("主密码")));
    QVERIFY(!vault.exists());
    QVERIFY2(vault.create(QStringLiteral("long-enough-master"), &error), qPrintable(error));
    QVERIFY(!vault.changeMasterPassword(QStringLiteral("long-enough-master"),
                                        QStringLiteral("tiny"), &error));
    QVERIFY(vault.isUnlocked());
    QVERIFY(!vault.create(QStringLiteral("another-long-master"), &error));
    QVERIFY(error.contains(QStringLiteral("已存在")));

    vault.lock();
    QVERIFY(!vault.changeMasterPassword(QStringLiteral("long-enough-master"),
                                        QStringLiteral("another-long-master"), &error));
    QVERIFY(error.contains(QStringLiteral("解锁")));
}

void TestCredentialVault::rotateDataKey()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = CredentialVault::vaultFilePath(dir.path());
    CredentialVault vault(path);
    QString error;
    QVERIFY2(vault.create(QStringLiteral("master-pass-123"), &error), qPrintable(error));
    QVERIFY2(vault.setSecret(QStringLiteral("profile:r1:password"),
                             QStringLiteral("rotate-me"), &error),
             qPrintable(error));
    QFile before(path);
    QVERIFY(before.open(QIODevice::ReadOnly));
    const QJsonObject beforeObj = QJsonDocument::fromJson(before.readAll()).object();
    before.close();
    const QStringList beforeIds =
        beforeObj.value(QStringLiteral("entries")).toObject().keys();

    QVERIFY(!vault.rotateDataKey(QStringLiteral("wrong-password"), &error));
    QVERIFY2(vault.rotateDataKey(QStringLiteral("master-pass-123"), &error),
             qPrintable(error));
    QCOMPARE(vault.secret(QStringLiteral("profile:r1:password")), QStringLiteral("rotate-me"));

    QFile after(path);
    QVERIFY(after.open(QIODevice::ReadOnly));
    const QJsonObject afterObj = QJsonDocument::fromJson(after.readAll()).object();
    after.close();
    const QStringList afterIds =
        afterObj.value(QStringLiteral("entries")).toObject().keys();
    QCOMPARE(afterIds.size(), 1);
    QVERIFY(beforeIds != afterIds);

    vault.lock();
    CredentialVault reopened(path);
    QVERIFY2(reopened.unlock(QStringLiteral("master-pass-123"), &error), qPrintable(error));
    QCOMPARE(reopened.secret(QStringLiteral("profile:r1:password")),
             QStringLiteral("rotate-me"));
}

void TestCredentialVault::legacyV2UnlockAndUpgradeToV3()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = CredentialVault::vaultFilePath(dir.path());
    const QString password = QStringLiteral("legacy-master-pass");
    const QByteArray salt = vault_crypto::randomBytes(vault_crypto::kLegacySaltLen);
    const QByteArray iv = vault_crypto::randomBytes(vault_crypto::kIvLen);
    const int iterations = 20000;
    SecretBuffer legacyKey;
    QString error;
    QVERIFY2(vault_crypto::deriveKeyPbkdf2(password, salt, iterations, &legacyKey, &error),
             qPrintable(error));
    const QByteArray payload = QJsonDocument(QJsonObject{
        {QStringLiteral("profile:legacy:password"), QStringLiteral("legacy-secret")}})
                                   .toJson(QJsonDocument::Compact);
    const QByteArray aad = vault_crypto::legacyVaultAad(2, iterations, salt, iv);
    QByteArray cipher;
    QByteArray tag;
    QVERIFY2(vault_crypto::aeadEncryptAes256Gcm(legacyKey, iv, aad, payload, &cipher, &tag, &error),
             qPrintable(error));
    QJsonObject root{
        {QStringLiteral("version"), 2},
        {QStringLiteral("kdf"), QStringLiteral("pbkdf2-sha256")},
        {QStringLiteral("iterations"), iterations},
        {QStringLiteral("cipher"), QStringLiteral("aes-256-gcm")},
        {QStringLiteral("salt"), QString::fromLatin1(salt.toBase64())},
        {QStringLiteral("iv"), QString::fromLatin1(iv.toBase64())},
        {QStringLiteral("tag"), QString::fromLatin1(tag.toBase64())},
        {QStringLiteral("ciphertext"), QString::fromLatin1(cipher.toBase64())},
    };
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    file.close();

    CredentialVault vault(path);
    QVERIFY2(vault.unlock(password, &error), qPrintable(error));
    QCOMPARE(vault.formatVersion(), 2);
    QVERIFY(vault.needsUpgrade());
    QCOMPARE(vault.secret(QStringLiteral("profile:legacy:password")),
             QStringLiteral("legacy-secret"));

    QVERIFY(!vault.upgradeToV3(QStringLiteral("wrong-password"), &error));
    QVERIFY(vault.needsUpgrade());

    QVERIFY2(vault.upgradeToV3(password, &error), qPrintable(error));
    QCOMPARE(vault.formatVersion(), 3);
    QCOMPARE(vault.kdfName(), QStringLiteral("scrypt"));
    QVERIFY(!vault.needsUpgrade());

    const QString backupPath = path + QStringLiteral(".v2.bak");
    QVERIFY(QFile::exists(backupPath));
    const QFileDevice::Permissions backupPerms = QFile::permissions(backupPath);
    QVERIFY(backupPerms.testFlag(QFileDevice::ReadOwner));
    QVERIFY(backupPerms.testFlag(QFileDevice::WriteOwner));
    QVERIFY(!backupPerms.testFlag(QFileDevice::ReadGroup));
    QVERIFY(!backupPerms.testFlag(QFileDevice::ReadOther));

    vault.lock();
    CredentialVault reopened(path);
    QVERIFY2(reopened.unlock(password, &error), qPrintable(error));
    QCOMPARE(reopened.formatVersion(), 3);
    QCOMPARE(reopened.secret(QStringLiteral("profile:legacy:password")),
             QStringLiteral("legacy-secret"));
}

void TestCredentialVault::filePermissionsAndPlaintext()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = CredentialVault::vaultFilePath(dir.path());
    CredentialVault vault(path);
    QString error;
#ifdef Q_OS_UNIX
    const mode_t previousUmask = ::umask(0002);
#endif
    QVERIFY2(vault.create(QStringLiteral("master-pass-123"), &error), qPrintable(error));
    QVERIFY2(vault.setSecret(QStringLiteral("profile:p1"), QStringLiteral("PLAINTEXT_MARKER_9381"),
                             &error),
             qPrintable(error));
#ifdef Q_OS_UNIX
    ::umask(previousUmask);
#endif
    vault.lock();
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray raw = file.readAll();
    QVERIFY(!raw.contains("PLAINTEXT_MARKER_9381"));
    QVERIFY(!raw.contains("profile:p1"));
    QVERIFY(raw.contains("aes-256-gcm"));
    QVERIFY(raw.contains("scrypt"));
    QVERIFY(raw.contains("wrappedDek"));
    const QFileDevice::Permissions perms = QFile::permissions(path);
    QVERIFY(perms.testFlag(QFileDevice::ReadOwner));
    QVERIFY(perms.testFlag(QFileDevice::WriteOwner));
    QVERIFY(!perms.testFlag(QFileDevice::ReadGroup));
    QVERIFY(!perms.testFlag(QFileDevice::ReadOther));
}

void TestCredentialVault::whitespaceSecretsPreserved()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = CredentialVault::vaultFilePath(dir.path());
    CredentialVault vault(path);
    QString error;
    QVERIFY2(vault.create(QStringLiteral("master-pass-123"), &error), qPrintable(error));
    QVERIFY2(vault.setSecret(QStringLiteral("profile:p1:password"),
                             QStringLiteral("  pw  "), &error),
             qPrintable(error));
    vault.lock();
    CredentialVault reopened(path);
    QVERIFY2(reopened.unlock(QStringLiteral("master-pass-123"), &error), qPrintable(error));
    QCOMPARE(reopened.secret(QStringLiteral("profile:p1:password")), QStringLiteral("  pw  "));
    QVERIFY2(reopened.changeMasterPassword(QStringLiteral("master-pass-123"),
                                           QStringLiteral("new-master-pass"), &error),
             qPrintable(error));
    reopened.lock();
    CredentialVault changed(path);
    QVERIFY2(changed.unlock(QStringLiteral("new-master-pass"), &error), qPrintable(error));
    QCOMPARE(changed.secret(QStringLiteral("profile:p1:password")), QStringLiteral("  pw  "));
}

void TestCredentialVault::unlockBackoffAndPasswordStrength()
{
    QCOMPARE(vault_crypto::estimatePasswordStrength(QStringLiteral("short")), 0);
    QCOMPARE(vault_crypto::estimatePasswordStrength(QStringLiteral("abcdefgh")), 1);
    QCOMPARE(vault_crypto::estimatePasswordStrength(QStringLiteral("Abcd1234!")), 2);
    QCOMPARE(vault_crypto::estimatePasswordStrength(QStringLiteral("Abcd1234!xyz")), 3);
    QCOMPARE(vault_crypto::estimatePasswordStrength(QStringLiteral("Str0ng!Pass#2026Long")), 4);

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = CredentialVault::vaultFilePath(dir.path());
    CredentialVault vault(path);
    QString error;
    QVERIFY2(vault.create(QStringLiteral("correct-master-123"), &error), qPrintable(error));
    vault.lock();

    // First two wrong attempts (including error == nullptr) do not trigger cooldown.
    QVERIFY(!vault.unlock(QStringLiteral("wrong-pass-1"), nullptr));
    QCOMPARE(vault.failedUnlockAttempts(), 1);
    QCOMPARE(vault.unlockCooldownSecondsRemaining(), 0);
    QVERIFY(!vault.unlock(QStringLiteral("wrong-pass-2"), &error));
    QCOMPARE(vault.failedUnlockAttempts(), 2);
    QCOMPARE(vault.unlockCooldownSecondsRemaining(), 0);

    // Third wrong attempt activates a 2s cooldown.
    QVERIFY(!vault.unlock(QStringLiteral("wrong-pass-3"), &error));
    QCOMPARE(vault.failedUnlockAttempts(), 3);
    QVERIFY(vault.unlockCooldownSecondsRemaining() > 0);

    // Even the right password is rejected while on cooldown.
    error.clear();
    QVERIFY(!vault.unlock(QStringLiteral("correct-master-123"), &error));
    QVERIFY(error.contains(QStringLiteral("秒")));

    // Explicit reset clears the backoff and allows unlocking.
    vault.resetUnlockBackoff();
    QCOMPARE(vault.failedUnlockAttempts(), 0);
    QCOMPARE(vault.unlockCooldownSecondsRemaining(), 0);
    QVERIFY2(vault.unlock(QStringLiteral("correct-master-123"), &error), qPrintable(error));
}

void TestCredentialVault::exportAndImportEncryptedBackup()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString srcPath = dir.filePath(QStringLiteral("src-vault.json"));
    const QString backupPath = dir.filePath(QStringLiteral("export.zvault"));
    const QString dstPath = dir.filePath(QStringLiteral("dst-vault.json"));

    CredentialVault src(srcPath);
    QString error;
    QVERIFY2(src.create(QStringLiteral("src-master-pass"), &error), qPrintable(error));
    QVERIFY2(src.setSecret(QStringLiteral("profile:a:password"),
                           QStringLiteral("SECRET_ALPHA_771"), &error),
             qPrintable(error));
    QVERIFY2(src.setSecret(QStringLiteral("profile:b:password"),
                           QStringLiteral("SECRET_BETA_882"), &error),
             qPrintable(error));

    int exported = 0;
    // Wrong current password and short export password are rejected.
    QVERIFY(!src.exportEncrypted(QStringLiteral("wrong-current"),
                                 QStringLiteral("backup-pass-123"),
                                 backupPath, &exported, &error));
    QVERIFY(!src.exportEncrypted(QStringLiteral("src-master-pass"),
                                 QStringLiteral("short"),
                                 backupPath, &exported, &error));
    QVERIFY(!QFile::exists(backupPath));

    QVERIFY2(src.exportEncrypted(QStringLiteral("src-master-pass"),
                                 QStringLiteral("backup-pass-123"),
                                 backupPath, &exported, &error),
             qPrintable(error));
    QCOMPARE(exported, 2);

    QFile backupFile(backupPath);
    QVERIFY(backupFile.open(QIODevice::ReadOnly));
    const QByteArray backupRaw = backupFile.readAll();
    backupFile.close();
    QVERIFY(!backupRaw.contains("SECRET_ALPHA_771"));
    QVERIFY(!backupRaw.contains("profile:a:password"));
    QVERIFY(backupRaw.contains("scrypt"));
    QVERIFY(backupRaw.contains("zerminal-vault-backup"));
    const QFileDevice::Permissions perms = QFile::permissions(backupPath);
    QVERIFY(perms.testFlag(QFileDevice::ReadOwner));
    QVERIFY(perms.testFlag(QFileDevice::WriteOwner));
    QVERIFY(!perms.testFlag(QFileDevice::ReadGroup));
    QVERIFY(!perms.testFlag(QFileDevice::ReadOther));

    CredentialVault dst(dstPath);
    QVERIFY2(dst.create(QStringLiteral("dst-master-pass"), &error), qPrintable(error));
    QVERIFY2(dst.setSecret(QStringLiteral("profile:a:password"),
                           QStringLiteral("EXISTING_ALPHA"), &error),
             qPrintable(error));

    // Wrong export password leaves destination vault untouched.
    CredentialVault::ImportResult res;
    QVERIFY(!dst.importEncrypted(backupPath, QStringLiteral("wrong-backup-pw"),
                                 CredentialVault::ImportMergePolicy::SkipExisting,
                                 &res, &error));
    QCOMPARE(dst.keys().size(), 1);
    QCOMPARE(dst.secret(QStringLiteral("profile:a:password")),
             QStringLiteral("EXISTING_ALPHA"));

    // SkipExisting keeps existing value and adds missing key.
    QVERIFY2(dst.importEncrypted(backupPath, QStringLiteral("backup-pass-123"),
                                 CredentialVault::ImportMergePolicy::SkipExisting,
                                 &res, &error),
             qPrintable(error));
    QCOMPARE(res.added, 1);
    QCOMPARE(res.overwritten, 0);
    QCOMPARE(res.skipped, 1);
    QCOMPARE(dst.secret(QStringLiteral("profile:a:password")),
             QStringLiteral("EXISTING_ALPHA"));
    QCOMPARE(dst.secret(QStringLiteral("profile:b:password")),
             QStringLiteral("SECRET_BETA_882"));

    // OverwriteExisting updates existing key.
    QVERIFY2(dst.importEncrypted(backupPath, QStringLiteral("backup-pass-123"),
                                 CredentialVault::ImportMergePolicy::OverwriteExisting,
                                 &res, &error),
             qPrintable(error));
    QCOMPARE(res.added, 0);
    QCOMPARE(res.overwritten, 2);
    QCOMPARE(res.skipped, 0);
    QCOMPARE(dst.secret(QStringLiteral("profile:a:password")),
             QStringLiteral("SECRET_ALPHA_771"));

    // Tampered backup is rejected before mutating destination vault.
    QJsonObject tamperedObj = QJsonDocument::fromJson(backupRaw).object();
    tamperedObj.insert(QStringLiteral("vaultId"), QStringLiteral("tampered-id"));
    const QString tamperedPath = dir.filePath(QStringLiteral("tampered.zvault"));
    QFile tf(tamperedPath);
    QVERIFY(tf.open(QIODevice::WriteOnly));
    tf.write(QJsonDocument(tamperedObj).toJson());
    tf.close();
    QVERIFY(!dst.importEncrypted(tamperedPath, QStringLiteral("backup-pass-123"),
                                 CredentialVault::ImportMergePolicy::OverwriteExisting,
                                 &res, &error));
}

void TestCredentialVault::changeMasterPasswordWritesRollingBackup()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = CredentialVault::vaultFilePath(dir.path());
    CredentialVault vault(path);
    QString error;
    QVERIFY2(vault.create(QStringLiteral("master-pass-v1"), &error), qPrintable(error));
    QVERIFY2(vault.setSecret(QStringLiteral("profile:p1:password"),
                             QStringLiteral("secret-v1"), &error),
             qPrintable(error));

    QVERIFY2(vault.changeMasterPassword(QStringLiteral("master-pass-v1"),
                                        QStringLiteral("master-pass-v2"), &error),
             qPrintable(error));
    const QString bak0 = path + QStringLiteral(".bak");
    const QString bak1 = path + QStringLiteral(".bak.1");
    QVERIFY(QFile::exists(bak0));
    QVERIFY(!QFile::exists(bak1));

    QVERIFY2(vault.changeMasterPassword(QStringLiteral("master-pass-v2"),
                                        QStringLiteral("master-pass-v3"), &error),
             qPrintable(error));
    QVERIFY(QFile::exists(bak0));
    QVERIFY(QFile::exists(bak1));

    const QFileDevice::Permissions p0 = QFile::permissions(bak0);
    const QFileDevice::Permissions p1 = QFile::permissions(bak1);
    QVERIFY(!p0.testFlag(QFileDevice::ReadGroup) && !p0.testFlag(QFileDevice::ReadOther));
    QVERIFY(!p1.testFlag(QFileDevice::ReadGroup) && !p1.testFlag(QFileDevice::ReadOther));

    CredentialVault oldBackup(bak1);
    QVERIFY2(oldBackup.unlock(QStringLiteral("master-pass-v1"), &error), qPrintable(error));
    QCOMPARE(oldBackup.secret(QStringLiteral("profile:p1:password")),
             QStringLiteral("secret-v1"));
    CredentialVault prevBackup(bak0);
    QVERIFY2(prevBackup.unlock(QStringLiteral("master-pass-v2"), &error), qPrintable(error));
    QCOMPARE(prevBackup.secret(QStringLiteral("profile:p1:password")),
             QStringLiteral("secret-v1"));
}

void TestCredentialVault::identityVaultKeyRoundTrip()
{
    const QString pwKey = CredentialVaultKey::identity(
        QStringLiteral("id-corp"), CredentialVaultKey::Kind::Password);
    const QString ppKey = CredentialVaultKey::identity(
        QStringLiteral("id-corp"), CredentialVaultKey::Kind::Passphrase);
    QCOMPARE(pwKey, QStringLiteral("identity:id-corp:password"));
    QCOMPARE(ppKey, QStringLiteral("identity:id-corp:passphrase"));

    CredentialVaultKey::Parts parts;
    QVERIFY(CredentialVaultKey::parse(pwKey, &parts));
    QCOMPARE(parts.owner, CredentialVaultKey::Owner::Identity);
    QCOMPARE(parts.id, QStringLiteral("id-corp"));
    QCOMPARE(parts.kind, CredentialVaultKey::Kind::Password);

    QVERIFY(CredentialVaultKey::parse(ppKey, &parts));
    QCOMPARE(parts.owner, CredentialVaultKey::Owner::Identity);
    QCOMPARE(parts.id, QStringLiteral("id-corp"));
    QCOMPARE(parts.kind, CredentialVaultKey::Kind::Passphrase);
}

QTEST_GUILESS_MAIN(TestCredentialVault)
#include "test_credentialvault.moc"
