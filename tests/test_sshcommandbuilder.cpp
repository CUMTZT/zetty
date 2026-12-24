#include "core/SshCommandBuilder.h"
#include "core/ConfigStore.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

using namespace zerminal;

class TestSshCommandBuilder : public QObject {
    Q_OBJECT

private slots:
    void splitArguments();
    void splitArgumentsErrors();
    void plainCommand();
    void plainCommandWithOptions();
    void explicitProbeAndControlOptions();
    void remoteCommandAppended();
    void pathsWithSpaces();
    void jumpChainGeneratesConfig();
    void colonAndTildeIdentityAreQuoted();
    void includeInheritedConfig();
    void rejectsInvalidValues();
    void sshCanParseGeneratedConfig();
    void jumpAliasProbeUsesGeneratedConfig();
    void effectiveControlSharingPrecedence();
};

void TestSshCommandBuilder::splitArguments()
{
    bool ok = false;
    QString error;
    QStringList args = SshCommandBuilder::splitArguments(
        QStringLiteral("-A -o \"StrictHostKeyChecking accept-new\" 'two words' plain\\ arg \"\""),
        &ok, &error);
    QVERIFY2(ok, qPrintable(error));
    QCOMPARE(args, QStringList({QStringLiteral("-A"), QStringLiteral("-o"),
                                QStringLiteral("StrictHostKeyChecking accept-new"),
                                QStringLiteral("two words"), QStringLiteral("plain arg"),
                                QString()}));
    QVERIFY(SshCommandBuilder::splitArguments(QStringLiteral("   "), &ok, &error).isEmpty());
    QVERIFY(ok);
}

void TestSshCommandBuilder::splitArgumentsErrors()
{
    bool ok = true;
    QString error;
    QVERIFY(SshCommandBuilder::splitArguments(QStringLiteral("-o \"unterminated"), &ok, &error).isEmpty());
    QVERIFY(!ok);
    QVERIFY(!error.isEmpty());
    QVERIFY(SshCommandBuilder::splitArguments(QStringLiteral("foo\\"), &ok, &error).isEmpty());
    QVERIFY(!ok);
}

void TestSshCommandBuilder::plainCommand()
{
    SshProfile p;
    p.name = QStringLiteral("prod");
    p.host = QStringLiteral("example.com");
    p.user = QStringLiteral("root");
    SshSettings settings;
    const SshBuildResult r = SshCommandBuilder::build(p, {}, settings, QStringLiteral("ssh"));
    QVERIFY2(r.ok, qPrintable(r.error));
    QVERIFY(!r.usesConfigFile);
    QVERIFY(!r.hasJumpHosts);
    QCOMPARE(r.args.last(), QStringLiteral("root@example.com"));
    QVERIFY(!r.args.contains(QStringLiteral("-J")));
    QVERIFY(!r.args.contains(QStringLiteral("-p")));
    QVERIFY(r.args.contains(QStringLiteral("ConnectTimeout=10")));
    QVERIFY(r.args.contains(QStringLiteral("ServerAliveInterval=30")));
    QCOMPARE(r.target, QStringLiteral("root@example.com:22"));
}

void TestSshCommandBuilder::plainCommandWithOptions()
{
    SshProfile p;
    p.host = QStringLiteral("10.0.0.8");
    p.user = QStringLiteral("alice");
    p.port = 2222;
    p.identityFile = QStringLiteral("~/keys/prod key");
    p.extraArgs = QStringLiteral("-A -o 'StrictHostKeyChecking accept-new'");
    SshSettings settings;
    settings.keepAlive = false;
    const SshBuildResult r = SshCommandBuilder::build(p, {}, settings);
    QVERIFY2(r.ok, qPrintable(r.error));
    const int portIndex = r.args.indexOf(QStringLiteral("-p"));
    QVERIFY(portIndex >= 0);
    QCOMPARE(r.args.at(portIndex + 1), QStringLiteral("2222"));
    QVERIFY(r.args.contains(QDir::homePath() + QStringLiteral("/keys/prod key")));
    QVERIFY(r.args.contains(QStringLiteral("IdentitiesOnly=yes")));
    QVERIFY(r.args.contains(QStringLiteral("-A")));
    QVERIFY(r.args.contains(QStringLiteral("StrictHostKeyChecking accept-new")));
    QVERIFY(!r.args.contains(QStringLiteral("ServerAliveInterval=30")));
    QCOMPARE(r.args.last(), QStringLiteral("alice@10.0.0.8"));

    // User omitted -> OpenSSH may pick it from ~/.ssh/config.
    p.user.clear();
    p.extraArgs.clear();
    const SshBuildResult r2 = SshCommandBuilder::build(p, {}, settings);
    QCOMPARE(r2.args.last(), QStringLiteral("10.0.0.8"));
}

void TestSshCommandBuilder::explicitProbeAndControlOptions()
{
    SshProfile profile;
    profile.host = QStringLiteral("example.com");
    profile.user = QStringLiteral("root");
    profile.extraArgs = QStringLiteral("-A --");

    SshBuildOptions options;
    options.controlPath = QStringLiteral("/tmp/zerminal-test-control.sock");
    options.controlPersist = QStringLiteral("no");
    options.batchMode = true;
    options.noSession = true;
    const SshBuildResult result = SshCommandBuilder::build(
        profile, {}, SshSettings(), QStringLiteral("ssh"), options);
    QVERIFY2(result.ok, qPrintable(result.error));
    QVERIFY(result.args.contains(QStringLiteral("-N")));
    QVERIFY(result.args.contains(QStringLiteral("BatchMode=yes")));
    QVERIFY(result.args.contains(QStringLiteral("ControlPersist=no")));
    QVERIFY(!result.args.contains(QStringLiteral("ControlPersist=15")));
    const int separator = result.args.indexOf(QStringLiteral("--"));
    QVERIFY(separator > 0);
    QCOMPARE(separator + 1, result.args.size() - 1);
    QCOMPARE(result.args.last(), QStringLiteral("root@example.com"));
    QVERIFY(result.args.indexOf(QStringLiteral("-N")) < separator);

    JumpHost jump;
    jump.id = QStringLiteral("jump");
    jump.name = QStringLiteral("jump");
    jump.host = QStringLiteral("jump.example.com");
    jump.user = QStringLiteral("ops");
    profile.extraArgs.clear();
    profile.jumpHostIds = QStringList{jump.id};
    options.inheritOpenSshConfig = false;
    const SshBuildResult withJump = SshCommandBuilder::build(
        profile, {jump}, SshSettings(), QStringLiteral("ssh"), options);
    QVERIFY2(withJump.ok, qPrintable(withJump.error));
    QVERIFY(withJump.configText.contains(QStringLiteral("BatchMode yes")));
    QVERIFY(withJump.args.contains(QStringLiteral("BatchMode=yes")));
    QVERIFY(withJump.args.contains(QStringLiteral("-N")));

    profile.jumpHostIds.clear();
    SshBuildOptions badPersist = options;
    badPersist.controlPersist = QStringLiteral("15 30");
    QVERIFY(!SshCommandBuilder::build(profile, {}, SshSettings(),
                                      QStringLiteral("ssh"), badPersist).ok);
    SshBuildOptions badSftp = options;
    badSftp.sftp = true;
    badSftp.noSession = true;
    QVERIFY(!SshCommandBuilder::build(profile, {}, SshSettings(),
                                      QStringLiteral("sftp"), badSftp).ok);
}

void TestSshCommandBuilder::remoteCommandAppended()
{
    SshProfile p;
    p.name = QStringLiteral("prod");
    p.host = QStringLiteral("example.com");
    p.user = QStringLiteral("root");
    p.remoteCommand = QStringLiteral("uname -a");
    SshSettings settings;

    const SshBuildResult plain = SshCommandBuilder::build(p, {}, settings);
    QVERIFY2(plain.ok, qPrintable(plain.error));
    QCOMPARE(plain.args.at(plain.args.size() - 2), QStringLiteral("root@example.com"));
    QCOMPARE(plain.args.last(), QStringLiteral("uname -a"));

    SshBuildOptions sftpOptions;
    sftpOptions.sftp = true;
    const SshBuildResult sftp =
        SshCommandBuilder::build(p, {}, settings, QStringLiteral("sftp"), sftpOptions);
    QVERIFY2(sftp.ok, qPrintable(sftp.error));
    QVERIFY(!sftp.args.contains(QStringLiteral("uname -a")));
    QCOMPARE(sftp.args.last(), QStringLiteral("root@example.com"));

    JumpHost jump;
    jump.id = QStringLiteral("jump");
    jump.name = QStringLiteral("jump");
    jump.host = QStringLiteral("jump.example.com");
    jump.user = QStringLiteral("ops");
    p.jumpHostIds = QStringList{jump.id};
    const SshBuildResult withJump = SshCommandBuilder::build(p, {jump}, settings);
    QVERIFY2(withJump.ok, qPrintable(withJump.error));
    QCOMPARE(withJump.args.at(withJump.args.size() - 2), QStringLiteral("root@example.com"));
    QCOMPARE(withJump.args.last(), QStringLiteral("uname -a"));

    p.jumpHostIds.clear();
    p.remoteCommand = QStringLiteral("echo hi\necho bad");
    QVERIFY(!SshCommandBuilder::build(p, {}, settings).ok);
}

void TestSshCommandBuilder::pathsWithSpaces()
{
    const QString ssh = QStandardPaths::findExecutable(QStringLiteral("ssh"));
    if (ssh.isEmpty())
        QSKIP("ssh is not installed");

    SshProfile profile;
    profile.host = QStringLiteral("localhost");
    SshBuildOptions options;
    options.controlPath = QStringLiteral("/tmp/Application Support/zerminal.sock");
    options.knownHostsPath = QStringLiteral("/tmp/Application Support/known hosts");
    const auto result = SshCommandBuilder::build(profile, {}, SshSettings(), ssh, options);
    QVERIFY2(result.ok, qPrintable(result.error));

    // -G parses the generated argv without making a connection.
    QProcess proc;
    proc.start(ssh, QStringList{QStringLiteral("-G"), QStringLiteral("-F"),
                                QStringLiteral("/dev/null")} + result.args);
    QVERIFY(proc.waitForFinished(5000));
    QVERIFY2(proc.exitCode() == 0, proc.readAllStandardError().constData());
    const QByteArray output = proc.readAllStandardOutput();
    QVERIFY(output.contains("controlpath " + options.controlPath.toUtf8() + "\n"));
    QVERIFY(output.contains("controlpersist 15\n"));
    QVERIFY(output.contains("userknownhostsfile " + options.knownHostsPath.toUtf8() + "\n"));
}

void TestSshCommandBuilder::jumpChainGeneratesConfig()
{
    JumpHost j1;
    j1.id = QStringLiteral("j1");
    j1.name = QStringLiteral("edge");
    j1.host = QStringLiteral("edge.example.com");
    j1.user = QStringLiteral("ops");
    j1.port = 2200;
    j1.identityFile = QStringLiteral("/keys/edge");
    JumpHost j2;
    j2.id = QStringLiteral("j2");
    j2.name = QStringLiteral("core");
    j2.host = QStringLiteral("10.1.0.5");
    j2.user = QStringLiteral("jump2");
    j2.port = 22;

    SshProfile p;
    p.name = QStringLiteral("db");
    p.host = QStringLiteral("db.internal");
    p.user = QStringLiteral("postgres");
    p.port = 5432;
    p.identityFile = QStringLiteral("~/.ssh/id_ed25519");
    p.jumpHostIds = QStringList{j1.id, j2.id};
    p.extraArgs = QStringLiteral("-A");
    SshSettings settings;

    SshBuildOptions options;
    options.inheritOpenSshConfig = false;
    const SshBuildResult r = SshCommandBuilder::build(p, {j1, j2}, settings,
                                                      QStringLiteral("ssh"), options);
    QVERIFY2(r.ok, qPrintable(r.error));
    QVERIFY(r.usesConfigFile);
    QVERIFY(r.hasJumpHosts);
    const int jIndex = r.args.indexOf(QStringLiteral("-J"));
    QVERIFY(jIndex >= 0);
    QCOMPARE(r.args.at(jIndex + 1), QStringLiteral("zerminal-jump-1,zerminal-jump-2"));
    QCOMPARE(r.args.last(), QStringLiteral("postgres@db.internal"));
    QVERIFY(r.args.contains(QStringLiteral("5432")));
    QVERIFY(r.args.contains(QStringLiteral("-A")));
    QVERIFY(!r.args.contains(QStringLiteral("-F"))); // caller prepends -F when materializing

    const QString cfg = r.configText;
    const int host1 = cfg.indexOf(QStringLiteral("Host zerminal-jump-1"));
    const int host2 = cfg.indexOf(QStringLiteral("Host zerminal-jump-2"));
    QVERIFY(host1 >= 0);
    QVERIFY(host2 > host1);
    QVERIFY(cfg.contains(QStringLiteral("HostName \"edge.example.com\"")));
    QVERIFY(cfg.contains(QStringLiteral("Port 2200")));
    QVERIFY(cfg.contains(QStringLiteral("User \"ops\"")));
    QVERIFY(cfg.contains(QStringLiteral("IdentityFile \"/keys/edge\"")));
    QVERIFY(cfg.contains(QStringLiteral("HostName \"10.1.0.5\"")));
    QVERIFY(cfg.contains(QStringLiteral("ProxyJump none")));
    QVERIFY(cfg.contains(QStringLiteral("ProxyCommand none")));
    QVERIFY(cfg.contains(QStringLiteral("ConnectTimeout 10")));
    QVERIFY(cfg.contains(QStringLiteral("ServerAliveInterval 30")));
    QVERIFY(!cfg.contains(QStringLiteral("postgres@db.internal")));
    QVERIFY(!cfg.contains(QStringLiteral("Include")));
}

void TestSshCommandBuilder::colonAndTildeIdentityAreQuoted()
{
    JumpHost j;
    j.name = QStringLiteral("jump");
    j.host = QStringLiteral("jump.example.com");
    j.identityFile = QStringLiteral("~/keys/it's a \"key\"");
    SshProfile p;
    p.host = QStringLiteral("target");
    p.jumpHostIds = QStringList{j.id};
    SshBuildOptions options;
    options.inheritOpenSshConfig = false;
    const SshBuildResult r = SshCommandBuilder::build(p, {j}, SshSettings(),
                                                      QStringLiteral("ssh"), options);
    QVERIFY2(r.ok, qPrintable(r.error));
    const QString expected = QStringLiteral("IdentityFile \"%1/keys/it's a \\\"key\\\"\"")
                                 .arg(QDir::homePath());
    QVERIFY2(r.configText.contains(expected), qPrintable(r.configText));
}

void TestSshCommandBuilder::includeInheritedConfig()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString userCfg = dir.filePath(QStringLiteral("ssh_config"));
    QFile f(userCfg);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("Host *\n    ServerAliveInterval 15\n");
    f.close();

    JumpHost j;
    j.name = QStringLiteral("jump");
    j.host = QStringLiteral("jump.example.com");
    SshProfile p;
    p.host = QStringLiteral("target.example.com");
    p.jumpHostIds = QStringList{j.id};
    SshBuildOptions options;
    options.inheritOpenSshConfig = true;
    options.systemConfigPath = dir.filePath(QStringLiteral("does-not-exist"));
    options.userConfigPath = userCfg;
    const SshBuildResult r = SshCommandBuilder::build(p, {j}, SshSettings(),
                                                      QStringLiteral("ssh"), options);
    QVERIFY2(r.ok, qPrintable(r.error));
    QVERIFY(r.configText.contains(QStringLiteral("Include \"%1\"").arg(userCfg)));
    const int jumpPos = r.configText.indexOf(QStringLiteral("Host zerminal-jump-1"));
    const int includePos = r.configText.indexOf(QStringLiteral("Include "));
    QVERIFY(jumpPos >= 0);
    QVERIFY(includePos > jumpPos);
}

void TestSshCommandBuilder::rejectsInvalidValues()
{
    SshProfile p;
    p.host = QStringLiteral("-oProxyCommand=evil");
    QVERIFY(!SshCommandBuilder::build(p, {}, SshSettings()).ok);
    p.host = QStringLiteral("bad host");
    QVERIFY(!SshCommandBuilder::build(p, {}, SshSettings()).ok);
    p.host = QStringLiteral("ok.example.com");
    p.user = QStringLiteral("bad user");
    QVERIFY(!SshCommandBuilder::build(p, {}, SshSettings()).ok);
    p.user.clear();
    p.port = 0;
    QVERIFY(!SshCommandBuilder::build(p, {}, SshSettings()).ok);
    p.port = 22;
    p.extraArgs = QStringLiteral("-o \"unterminated");
    QVERIFY(!SshCommandBuilder::build(p, {}, SshSettings()).ok);
    p.extraArgs.clear();
    p.jumpHostIds = QStringList{QStringLiteral("missing")};
    const SshBuildResult r = SshCommandBuilder::build(p, {}, SshSettings());
    QVERIFY(!r.ok);
    QVERIFY(!r.error.isEmpty());
}

void TestSshCommandBuilder::sshCanParseGeneratedConfig()
{
    const QString ssh = QStandardPaths::findExecutable(QStringLiteral("ssh"));
    if (ssh.isEmpty())
        QSKIP("ssh is not installed");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    JumpHost j1;
    j1.id = QStringLiteral("j1");
    j1.name = QStringLiteral("edge");
    j1.host = QStringLiteral("edge.example.com");
    j1.user = QStringLiteral("ops");
    j1.port = 2200;
    j1.identityFile = dir.filePath(QStringLiteral("edge key"));
    JumpHost j2;
    j2.id = QStringLiteral("j2");
    j2.name = QStringLiteral("core");
    j2.host = QStringLiteral("10.1.0.5");
    j2.user = QStringLiteral("jump2");

    SshProfile p;
    p.host = QStringLiteral("db.internal");
    p.user = QStringLiteral("postgres");
    p.port = 5432;
    p.jumpHostIds = QStringList{j1.id, j2.id};
    SshBuildOptions options;
    options.inheritOpenSshConfig = false;
    const SshBuildResult r = SshCommandBuilder::build(p, {j1, j2}, SshSettings(),
                                                      ssh, options);
    QVERIFY2(r.ok, qPrintable(r.error));
    const QString cfgPath = dir.filePath(QStringLiteral("ssh_config"));
    QFile cfg(cfgPath);
    QVERIFY(cfg.open(QIODevice::WriteOnly));
    cfg.write(r.configText.toUtf8());
    cfg.close();

    auto runSshG = [&](const QStringList &extra) {
        QProcess proc;
        proc.start(ssh, QStringList{QStringLiteral("-G"), QStringLiteral("-F"), cfgPath}
                                 + extra);
        if (!proc.waitForFinished(5000))
            return QByteArray();
        return proc.readAllStandardOutput();
    };
    const QByteArray aliasOutput = runSshG({QStringLiteral("zerminal-jump-1")});
    QVERIFY2(aliasOutput.contains("hostname edge.example.com"), aliasOutput.constData());
    QVERIFY(aliasOutput.contains("\nport 2200\n"));
    QVERIFY(aliasOutput.contains("user ops\n"));
    QVERIFY(aliasOutput.contains("identityfile " + dir.filePath(QStringLiteral("edge key")).toUtf8()));

    const QByteArray targetOutput = runSshG({QStringLiteral("-J"),
                                             QStringLiteral("zerminal-jump-1,zerminal-jump-2"),
                                             QStringLiteral("zerminal-target")});
    QVERIFY(targetOutput.contains("proxyjump zerminal-jump-1,zerminal-jump-2"));
    QVERIFY(targetOutput.contains("user "));
    QVERIFY(targetOutput.contains("\nport "));
}

void TestSshCommandBuilder::jumpAliasProbeUsesGeneratedConfig()
{
    JumpHost j1;
    j1.id = QStringLiteral("j1");
    j1.name = QStringLiteral("edge");
    j1.host = QStringLiteral("edge.example.com");
    j1.user = QStringLiteral("ops");
    j1.port = 2200;
    JumpHost j2;
    j2.id = QStringLiteral("j2");
    j2.name = QStringLiteral("core");
    j2.host = QStringLiteral("10.1.0.5");
    j2.user = QStringLiteral("jump2");
    j2.port = 2201;

    SshProfile p;
    p.host = QStringLiteral("db.internal");
    p.user = QStringLiteral("postgres");
    p.port = 5432;
    p.jumpHostIds = QStringList{j1.id, j2.id};
    SshBuildOptions options;
    options.inheritOpenSshConfig = false;

    const SshBuildResult first = SshCommandBuilder::buildJumpAliasProbe(
        p, {j1, j2}, 0, SshSettings(), QStringLiteral("ssh"), options);
    QVERIFY2(first.ok, qPrintable(first.error));
    QVERIFY(!first.args.contains(QStringLiteral("-J")));
    QCOMPARE(first.args.last(), QStringLiteral("zerminal-jump-1"));
    QVERIFY(first.configText.contains(QStringLiteral("Host zerminal-jump-1")));
    QVERIFY(first.configText.contains(QStringLiteral("Host zerminal-jump-2")));
    QVERIFY(!first.args.contains(QStringLiteral("-p")));
    QVERIFY(!first.args.contains(QStringLiteral("-i")));

    const SshBuildResult second = SshCommandBuilder::buildJumpAliasProbe(
        p, {j1, j2}, 1, SshSettings(), QStringLiteral("ssh"), options);
    QVERIFY2(second.ok, qPrintable(second.error));
    const int jumpOption = second.args.indexOf(QStringLiteral("-J"));
    QVERIFY(jumpOption >= 0);
    QVERIFY(jumpOption + 1 < second.args.size());
    QCOMPARE(second.args.at(jumpOption + 1), QStringLiteral("zerminal-jump-1"));
    QCOMPARE(second.args.last(), QStringLiteral("zerminal-jump-2"));
    QVERIFY(second.configText.contains(QStringLiteral("HostName \"10.1.0.5\"")));
    QVERIFY(second.configText.contains(QStringLiteral("Port 2201")));
    QVERIFY(second.configText.contains(QStringLiteral("User \"jump2\"")));

    QVERIFY(!SshCommandBuilder::buildJumpAliasProbe(
                p, {j1, j2}, 2, SshSettings(), QStringLiteral("ssh"), options).ok);
    QVERIFY(!SshCommandBuilder::buildJumpAliasProbe(
                p, {}, 0, SshSettings(), QStringLiteral("ssh"), options).ok);
}

void TestSshCommandBuilder::effectiveControlSharingPrecedence()
{
    SshProfile p;
    p.host = QStringLiteral("target.example.com");
    SshBuildOptions options;
    options.inheritOpenSshConfig = false;
    options.controlPath = QStringLiteral("/tmp/zerminal-test-control.sock");

    const SshBuildResult normal = SshCommandBuilder::build(
        p, {}, SshSettings(), QStringLiteral("ssh"), options);
    QVERIFY2(normal.ok, qPrintable(normal.error));
    const SshControlSharingInfo normalInfo =
        SshCommandBuilder::effectiveControlSharing(normal.args);
    QCOMPARE(normalInfo.state, SshControlSharing::Expected);
    QCOMPARE(normalInfo.controlPath, options.controlPath);

    p.extraArgs = QStringLiteral("-o ControlMaster=no");
    const SshBuildResult masterOff = SshCommandBuilder::build(
        p, {}, SshSettings(), QStringLiteral("ssh"), options);
    QVERIFY2(masterOff.ok, qPrintable(masterOff.error));
    QCOMPARE(SshCommandBuilder::effectiveControlSharing(masterOff.args).state,
             SshControlSharing::Disabled);

    p.extraArgs = QStringLiteral("-o ControlPath=none");
    const SshBuildResult pathOff = SshCommandBuilder::build(
        p, {}, SshSettings(), QStringLiteral("ssh"), options);
    QVERIFY2(pathOff.ok, qPrintable(pathOff.error));
    QCOMPARE(SshCommandBuilder::effectiveControlSharing(pathOff.args).state,
             SshControlSharing::Unknown);

    p.extraArgs = QStringLiteral("-S none");
    const SshBuildResult shortPathOff = SshCommandBuilder::build(
        p, {}, SshSettings(), QStringLiteral("ssh"), options);
    QVERIFY2(shortPathOff.ok, qPrintable(shortPathOff.error));
    QCOMPARE(SshCommandBuilder::effectiveControlSharing(shortPathOff.args).state,
             SshControlSharing::Unknown);

    p.extraArgs = QStringLiteral("-o ControlPath=~/.zerminal-control-%r");
    const SshBuildResult templated = SshCommandBuilder::build(
        p, {}, SshSettings(), QStringLiteral("ssh"), options);
    QVERIFY2(templated.ok, qPrintable(templated.error));
    QCOMPARE(SshCommandBuilder::effectiveControlSharing(templated.args).state,
             SshControlSharing::Unknown);

    // A trailing "--" must stay after generated options and immediately before
    // the destination, while tokens after "--" are rejected as ambiguous.
    p.extraArgs = QStringLiteral("-A --");
    const SshBuildResult separated = SshCommandBuilder::build(
        p, {}, SshSettings(), QStringLiteral("ssh"), options);
    QVERIFY2(separated.ok, qPrintable(separated.error));
    const int separator = separated.args.indexOf(QStringLiteral("--"));
    QVERIFY(separator > 0);
    QCOMPARE(separator + 1, separated.args.size() - 1);
    QCOMPARE(separated.args.last(), QStringLiteral("target.example.com"));
    bool sawControlPathBeforeSeparator = false;
    for (int i = 0; i < separator; ++i) {
        if (separated.args.at(i).contains(QStringLiteral("ControlPath="))) {
            sawControlPathBeforeSeparator = true;
            break;
        }
    }
    QVERIFY(sawControlPathBeforeSeparator);
    p.extraArgs = QStringLiteral("-- -A");
    QVERIFY(!SshCommandBuilder::build(p, {}, SshSettings(), QStringLiteral("ssh"), options).ok);
    p.extraArgs = QStringLiteral("-o --");
    const SshBuildResult optionValue = SshCommandBuilder::build(
        p, {}, SshSettings(), QStringLiteral("ssh"), options);
    QVERIFY2(optionValue.ok, qPrintable(optionValue.error));
    QCOMPARE(optionValue.args.last(), QStringLiteral("target.example.com"));

    // sftp uses a different option table: -p is a flag while -P/-s take
    // values; a value of "--" must not be mistaken for the separator.
    SshBuildOptions sftpOptions;
    sftpOptions.sftp = true;
    sftpOptions.inheritOpenSshConfig = false;
    p.extraArgs = QStringLiteral("-p --");
    const SshBuildResult sftpFlag = SshCommandBuilder::build(
        p, {}, SshSettings(), QStringLiteral("sftp"), sftpOptions);
    QVERIFY2(sftpFlag.ok, qPrintable(sftpFlag.error));
    const int sftpSep = sftpFlag.args.indexOf(QStringLiteral("--"));
    QVERIFY(sftpSep > 0);
    QCOMPARE(sftpSep + 1, sftpFlag.args.size() - 1);
    QCOMPARE(sftpFlag.args.last(), QStringLiteral("target.example.com"));
    p.extraArgs = QStringLiteral("-p -- -v");
    QVERIFY(!SshCommandBuilder::build(p, {}, SshSettings(), QStringLiteral("sftp"),
                                      sftpOptions).ok);
    p.extraArgs = QStringLiteral("-P --");
    const SshBuildResult sftpPortValue = SshCommandBuilder::build(
        p, {}, SshSettings(), QStringLiteral("sftp"), sftpOptions);
    QVERIFY2(sftpPortValue.ok, qPrintable(sftpPortValue.error));
    QCOMPARE(sftpPortValue.args.last(), QStringLiteral("target.example.com"));
    p.extraArgs = QStringLiteral("-s -- -v");
    const SshBuildResult sftpSubsystemValue = SshCommandBuilder::build(
        p, {}, SshSettings(), QStringLiteral("sftp"), sftpOptions);
    QVERIFY2(sftpSubsystemValue.ok, qPrintable(sftpSubsystemValue.error));
    QCOMPARE(sftpSubsystemValue.args.last(), QStringLiteral("target.example.com"));
}

QTEST_GUILESS_MAIN(TestSshCommandBuilder)
#include "test_sshcommandbuilder.moc"
