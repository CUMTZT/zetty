#include "core/SshCommandBuilder.h"
#include "core/SshConfigImport.h"
#include "core/SshConfigResolver.h"
#include "core/SshQuickConnect.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>

using namespace zerminal;

class TestSshConfigImport : public QObject {
    Q_OBJECT

private slots:
    void discoversAliasesFromConfigAndIncludes();
    void missingConfigFails();
    void quickConnectCommandForms();
    void quickConnectUrlForms();
    void quickConnectOptionsAndErrors();
    void resolvesEffectiveSshConfiguration();
    void resolverReportsErrors();
};

static QStringList aliasNames(const SshConfigImportResult &result)
{
    QStringList names;
    for (const SshConfigAliasInfo &alias : result.aliases)
        names.append(alias.alias);
    return names;
}

void TestSshConfigImport::discoversAliasesFromConfigAndIncludes()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("conf.d")));
    const QString mainPath = dir.filePath(QStringLiteral("ssh_config"));
    const QString onePath = dir.filePath(QStringLiteral("conf.d/one.conf"));
    const QString twoPath = dir.filePath(QStringLiteral("conf.d/two.conf"));
    {
        QFile file(mainPath);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(QStringLiteral(
                       "# global defaults\n"
                       "Host alpha\n"
                       "    HostName alpha.example.com\n"
                       "    User alice\n"
                       "Host beta gamma\n"
                       "    HostName beta.example.com\n"
                       "Host *.example.com\n"
                       "    User wildcard\n"
                       "Host !excluded\n"
                       "    User nope\n"
                       "Host bad*name\n"
                       "    HostName ignored\n"
                       "Host=delta\n"
                       "    HostName delta.example.com\n"
                       "Include %1/conf.d/*.conf\n")
                       .arg(dir.path())
                       .toUtf8());
    }
    {
        QFile file(onePath);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("Host included\n    HostName included.example.com\n");
    }
    {
        QFile file(twoPath);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("Host alpha\n    HostName duplicate.example.com\n"
                   "Host second\n    HostName second.example.com\n");
    }

    const SshConfigImportResult result = discoverSshConfigAliases(mainPath);
    QVERIFY2(result.ok, qPrintable(result.error));
    QCOMPARE(aliasNames(result),
             QStringList({QStringLiteral("alpha"), QStringLiteral("beta"),
                          QStringLiteral("gamma"), QStringLiteral("delta"),
                          QStringLiteral("included"), QStringLiteral("second")}));
    QCOMPARE(result.files.size(), 3);
    for (const SshConfigAliasInfo &alias : result.aliases) {
        if (alias.alias == QLatin1String("included")) {
            QVERIFY(alias.sourceFile.endsWith(QStringLiteral("conf.d/one.conf")));
        }
        if (alias.alias == QLatin1String("alpha")) {
            QCOMPARE(alias.sourceFile, QFileInfo(mainPath).canonicalFilePath());
        }
    }
}

void TestSshConfigImport::missingConfigFails()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const SshConfigImportResult result =
        discoverSshConfigAliases(dir.filePath(QStringLiteral("missing")));
    QVERIFY(!result.ok);
    QVERIFY(result.error.contains(QStringLiteral("找不到")));
}

void TestSshConfigImport::quickConnectCommandForms()
{
#ifdef Q_OS_WIN
    const auto win = parseSshQuickConnect(
        QStringLiteral(R"(C:\Windows\System32\OpenSSH\ssh.exe -i "D:\my keys\id_rsa" user@host)"));
    QVERIFY2(win.ok, qPrintable(win.error));
    QCOMPARE(win.profile.identityFile, QStringLiteral("D:\\my keys\\id_rsa"));
    QCOMPARE(win.profile.host, QStringLiteral("host"));
#endif
    const SshQuickConnectResult shortForm =
        parseSshQuickConnect(QStringLiteral("ssh deploy@example.com"));
    QVERIFY2(shortForm.ok, qPrintable(shortForm.error));
    QCOMPARE(shortForm.profile.host, QStringLiteral("example.com"));
    QCOMPARE(shortForm.profile.user, QStringLiteral("deploy"));
    QCOMPARE(shortForm.profile.port, 22);
    QCOMPARE(shortForm.profile.name, QStringLiteral("deploy@example.com"));
    QCOMPARE(shortForm.profile.backend, SshBackend::OpenSsh);

    const SshQuickConnectResult portForm =
        parseSshQuickConnect(QStringLiteral("ssh -p 2222 deploy@example.com"));
    QVERIFY2(portForm.ok, qPrintable(portForm.error));
    QCOMPARE(portForm.profile.port, 2222);
    QCOMPARE(portForm.profile.host, QStringLiteral("example.com"));

    const SshQuickConnectResult optionsForm = parseSshQuickConnect(
        QStringLiteral("ssh -l alice -i ~/.ssh/id_prod host.example.com"));
    QVERIFY2(optionsForm.ok, qPrintable(optionsForm.error));
    QCOMPARE(optionsForm.profile.user, QStringLiteral("alice"));
    QCOMPARE(optionsForm.profile.identityFile, QStringLiteral("~/.ssh/id_prod"));
    QCOMPARE(optionsForm.profile.host, QStringLiteral("host.example.com"));

    const SshQuickConnectResult optionWins = parseSshQuickConnect(
        QStringLiteral("ssh -l alice bob@host.example.com"));
    QVERIFY2(optionWins.ok, qPrintable(optionWins.error));
    QCOMPARE(optionWins.profile.user, QStringLiteral("alice"));
    QCOMPARE(optionWins.profile.host, QStringLiteral("host.example.com"));

    const SshQuickConnectResult commandForm = parseSshQuickConnect(
        QStringLiteral("ssh deploy@example.com uname -a"));
    QVERIFY2(commandForm.ok, qPrintable(commandForm.error));
    QCOMPARE(commandForm.profile.remoteCommand, QStringLiteral("uname -a"));

    const SshQuickConnectResult quotedCommand = parseSshQuickConnect(
        QStringLiteral("ssh deploy@example.com \"uname -a\""));
    QVERIFY2(quotedCommand.ok, qPrintable(quotedCommand.error));
    QCOMPARE(quotedCommand.profile.remoteCommand, QStringLiteral("uname -a"));

    const SshQuickConnectResult bare = parseSshQuickConnect(QStringLiteral("prod"));
    QVERIFY2(bare.ok, qPrintable(bare.error));
    QCOMPARE(bare.profile.host, QStringLiteral("prod"));
    QVERIFY(bare.profile.user.isEmpty());
    QCOMPARE(bare.profile.port, 22);
    QCOMPARE(bare.profile.name, QStringLiteral("prod"));
}

void TestSshConfigImport::quickConnectUrlForms()
{
    const SshQuickConnectResult explicitPort =
        parseSshQuickConnect(QStringLiteral("ssh://deploy@example.com:2200"));
    QVERIFY2(explicitPort.ok, qPrintable(explicitPort.error));
    QCOMPARE(explicitPort.profile.host, QStringLiteral("example.com"));
    QCOMPARE(explicitPort.profile.user, QStringLiteral("deploy"));
    QCOMPARE(explicitPort.profile.port, 2200);
    QVERIFY(explicitPort.profile.extraArgs.isEmpty());

    const SshQuickConnectResult hostOnly =
        parseSshQuickConnect(QStringLiteral("ssh://example.com"));
    QVERIFY2(hostOnly.ok, qPrintable(hostOnly.error));
    QCOMPARE(hostOnly.profile.host, QStringLiteral("example.com"));
    QVERIFY(hostOnly.profile.user.isEmpty());
    QCOMPARE(hostOnly.profile.port, 22);
}

void TestSshConfigImport::quickConnectOptionsAndErrors()
{
    const SshQuickConnectResult options = parseSshQuickConnect(
        QStringLiteral("ssh -A -o \"ForwardAgent yes\" user@example.com"));
    QVERIFY2(options.ok, qPrintable(options.error));
    bool ok = false;
    QString error;
    const QStringList extraArgs =
        SshCommandBuilder::splitArguments(options.profile.extraArgs, &ok, &error);
    QVERIFY2(ok, qPrintable(error));
    QVERIFY(extraArgs.contains(QStringLiteral("-A")));
    QVERIFY(extraArgs.contains(QStringLiteral("ForwardAgent yes")));
    QVERIFY(extraArgs.contains(QStringLiteral("-o")));

    const QStringList invalid = {
        QString(),
        QStringLiteral("ssh -N user@host"),
        QStringLiteral("ssh -P 2222 user@host"),
        QStringLiteral("ssh -p 99999 user@host"),
        QStringLiteral("ssh -o"),
        QStringLiteral("ssh \"unterminated"),
        QStringLiteral("ssh host1 \"unterminated"),
        QStringLiteral("ssh://user:secret@example.com"),
        QStringLiteral("ssh://example.com/path"),
    };
    for (const QString &input : invalid) {
        const SshQuickConnectResult result = parseSshQuickConnect(input);
        QVERIFY2(!result.ok, qPrintable(input));
        QVERIFY2(!result.error.isEmpty(), qPrintable(input));
    }
}

void TestSshConfigImport::resolvesEffectiveSshConfiguration()
{
#ifdef Q_OS_WIN
    QSKIP("Requires a /bin/sh fixture");
#endif
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = dir.filePath(QStringLiteral("fake-ssh"));
    {
        QFile file(program);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(R"SCRIPT(#!/bin/sh
if [ "$1" != "-G" ] || [ "$2" != "db-alias" ]; then
    echo 'unexpected ssh -G invocation' >&2
    exit 2
fi
cat <<'OUT'
hostname db.internal
user postgres
port 5432
identityfile ~/.ssh/db
identityfile ~/.ssh/db
identityfile /tmp/db-extra
proxyjump jump.example.com
proxycommand none
batchmode no
passwordauthentication yes
kbdinteractiveauthentication yes
preferredauthentications publickey,keyboard-interactive
userknownhostsfile /tmp/known_hosts
OUT
)SCRIPT");
        file.close();
        QVERIFY(file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                    | QFileDevice::ExeOwner));
    }

    const SshResolvedConfig resolved =
        resolveSshConfigHost(QStringLiteral("db-alias"), program);
    QVERIFY2(resolved.ok, qPrintable(resolved.error));
    QCOMPARE(resolved.host, QStringLiteral("db-alias"));
    QCOMPARE(resolved.hostName, QStringLiteral("db.internal"));
    QCOMPARE(resolved.user, QStringLiteral("postgres"));
    QCOMPARE(resolved.port, 5432);
    QCOMPARE(resolved.identityFiles,
             QStringList({QStringLiteral("~/.ssh/db"), QStringLiteral("/tmp/db-extra")}));
    QCOMPARE(resolved.proxyJump, QStringLiteral("jump.example.com"));
    QVERIFY(resolved.proxyCommand.isEmpty());
    QCOMPARE(resolved.interactiveAuthMethods, QStringList{QStringLiteral("keyboard-interactive")});
    QCOMPARE(resolved.userKnownHostsFiles, QStringLiteral("/tmp/known_hosts"));
}

void TestSshConfigImport::resolverReportsErrors()
{
    const SshResolvedConfig badHost =
        resolveSshConfigHost(QStringLiteral("-bad"), QStringLiteral("/bin/false"));
    QVERIFY(!badHost.ok);
    QVERIFY(!badHost.error.isEmpty());

    const SshResolvedConfig missing =
        resolveSshConfigHost(QStringLiteral("example.com"), QStringLiteral("/nonexistent/ssh"));
    QVERIFY(!missing.ok);
    QVERIFY(!missing.error.isEmpty());
}

QTEST_GUILESS_MAIN(TestSshConfigImport)
#include "test_sshconfigimport.moc"
