#include "core/CredentialVault.h"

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
    void masterPasswordChange();
    void masterPasswordRules();
    void filePermissionsAndPlaintext();
    void whitespaceSecretsPreserved();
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
    QVERIFY(vault.keys().isEmpty());

    QVERIFY2(vault.setSecret(QStringLiteral("profile:abc"), QStringLiteral("s3cret!\""), &error),
             qPrintable(error));
    QVERIFY2(vault.setSecret(QStringLiteral("jump:xyz"), QStringLiteral("跳板口令"), &error),
             qPrintable(error));
    QVERIFY(vault.contains(QStringLiteral("profile:abc")));
    QCOMPARE(vault.secret(QStringLiteral("profile:abc")), QStringLiteral("s3cret!\""));
    QCOMPARE(vault.secret(QStringLiteral("jump:xyz")), QStringLiteral("跳板口令"));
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
    QVERIFY(vault.keys().isEmpty());

    QVERIFY(!vault.setSecret(QStringLiteral("x"), QStringLiteral("y"), &error));
    QVERIFY(!error.isEmpty());

    QVERIFY2(vault.unlock(QStringLiteral("correct horse battery"), &error), qPrintable(error));
    QCOMPARE(vault.secret(QStringLiteral("jump:xyz")), QStringLiteral("跳板口令"));
    QVERIFY(!vault.contains(QStringLiteral("profile:abc")));
    QVERIFY2(vault.removeSecret(QStringLiteral("jump:xyz"), &error), qPrintable(error));
    QVERIFY(vault.keys().isEmpty());
    // Removing a missing key is a no-op.
    QVERIFY2(vault.removeSecret(QStringLiteral("missing"), &error), qPrintable(error));

    // A second process-ish load sees the persisted state.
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
    QJsonObject root = original;
    QByteArray cipher = QByteArray::fromBase64(root.value(QStringLiteral("ciphertext")).toString().toLatin1());
    QVERIFY(!cipher.isEmpty());
    cipher[0] = static_cast<char>(cipher[0] ^ 0x01);
    root.insert(QStringLiteral("ciphertext"), QString::fromLatin1(cipher.toBase64()));
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(QJsonDocument(root).toJson());
    file.close();

    // Even with the right password, a modified ciphertext must fail the GCM tag.
    QVERIFY(!other.unlock(QStringLiteral("master-pass-123"), &error));
    QVERIFY(!other.isUnlocked());

    // A v2 vault binds its version metadata through the GCM AAD; downgrading
    // the persisted version to the legacy v1 format must not authenticate.
    QVERIFY(original.value(QStringLiteral("version")).toInt() >= 2);
    QJsonObject downgraded = original;
    downgraded.insert(QStringLiteral("version"), 1);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(QJsonDocument(downgraded).toJson());
    file.close();
    QVERIFY(!other.unlock(QStringLiteral("master-pass-123"), &error));
    QVERIFY(!other.isUnlocked());
}

void TestCredentialVault::masterPasswordChange()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = CredentialVault::vaultFilePath(dir.path());
    CredentialVault vault(path);
    QString error;
    QVERIFY2(vault.create(QStringLiteral("old-master-pass"), &error), qPrintable(error));
    QVERIFY2(vault.setSecret(QStringLiteral("jump:j1"), QStringLiteral("jump-pass"), &error),
             qPrintable(error));
    QVERIFY2(vault.setSecret(QStringLiteral("profile:p1-key"), QStringLiteral("key-passphrase"),
                             &error),
             qPrintable(error));
    QVERIFY2(vault.changeMasterPassword(QStringLiteral("new-master-pass"), &error),
             qPrintable(error));
    QVERIFY(vault.isUnlocked());
    QCOMPARE(vault.secret(QStringLiteral("profile:p1-key")), QStringLiteral("key-passphrase"));
    vault.lock();

    CredentialVault reopened(path);
    QVERIFY(!reopened.unlock(QStringLiteral("old-master-pass"), &error));
    QVERIFY2(reopened.unlock(QStringLiteral("new-master-pass"), &error), qPrintable(error));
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
    QVERIFY(!vault.changeMasterPassword(QStringLiteral("tiny"), &error));
    QVERIFY(vault.isUnlocked());
    QVERIFY(!vault.create(QStringLiteral("another-long-master"), &error));
    QVERIFY(error.contains(QStringLiteral("已存在")));

    vault.lock();
    QVERIFY(!vault.changeMasterPassword(QStringLiteral("another-long-master"), &error));
    QVERIFY(error.contains(QStringLiteral("解锁")));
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
    QVERIFY(raw.contains("pbkdf2-sha256"));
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
    QVERIFY2(reopened.changeMasterPassword(QStringLiteral("new-master-pass"), &error),
             qPrintable(error));
    reopened.lock();
    CredentialVault changed(path);
    QVERIFY2(changed.unlock(QStringLiteral("new-master-pass"), &error), qPrintable(error));
    QCOMPARE(changed.secret(QStringLiteral("profile:p1:password")), QStringLiteral("  pw  "));
}

QTEST_GUILESS_MAIN(TestCredentialVault)
#include "test_credentialvault.moc"
