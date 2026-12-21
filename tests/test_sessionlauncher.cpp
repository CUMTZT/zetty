#include "core/ConfigStore.h"
#include "core/SessionLauncher.h"
#include "core/SftpClient.h"

#include <QDir>
#include <QStandardPaths>
#include <QtTest>

using namespace zerminal;

class TestSessionLauncher : public QObject {
    Q_OBJECT

private slots:
    void localSessionUsesConfiguredShell();
    void missingProfileIsRejected();
    void builtinRequiresUsername();
    void builtinPlanCarriesJumpHosts();
    void remoteDirectoryStartsInteractiveShell();
    void sftpSpecUsesLaunchSnapshot();
    void opensshControlPathsAreUnique();
};

void TestSessionLauncher::localSessionUsesConfiguredShell()
{
    AppConfigData config;
    config.terminal.shell = QStringLiteral("/bin/sh");
    config.terminal.workingDirectory = QDir::tempPath();
    ConfigStore::normalize(&config);

    const LaunchResult result =
        SessionLauncher::create(SessionRequest::local(), config, QStringLiteral("0.1.0"));
    QVERIFY2(result.ok, qPrintable(result.error));
    QCOMPARE(result.spec.backend, LaunchBackend::Process);
    QVERIFY(result.spec.isLocal);
    QCOMPARE(result.spec.program, QStringLiteral("/bin/sh"));
    QCOMPARE(result.spec.workingDirectory, QDir::tempPath());
    QVERIFY(result.spec.environment.contains(QStringLiteral("TERM")));
}

void TestSessionLauncher::missingProfileIsRejected()
{
    AppConfigData config;
    ConfigStore::normalize(&config);
    const LaunchResult result = SessionLauncher::create(
        SessionRequest::ssh(QStringLiteral("does-not-exist")), config, QStringLiteral("0.1.0"));
    QVERIFY(!result.ok);
    QVERIFY(result.error.contains(QStringLiteral("找不到")));
}

void TestSessionLauncher::builtinRequiresUsername()
{
    AppConfigData config;
    SshProfile profile;
    profile.id = QStringLiteral("builtin");
    profile.name = QStringLiteral("Builtin");
    profile.host = QStringLiteral("127.0.0.1");
    profile.user = QString();
    profile.port = 22;
    profile.backend = QStringLiteral("builtin");
    profile.authMethod = QStringLiteral("password");
    config.profiles.append(profile);
    ConfigStore::normalize(&config);

    const LaunchResult result = SessionLauncher::create(
        SessionRequest::ssh(profile.id), config, QStringLiteral("0.1.0"));
    QVERIFY(!result.ok);
    QVERIFY(result.error.contains(QStringLiteral("用户名为空")));
}

void TestSessionLauncher::builtinPlanCarriesJumpHosts()
{
    AppConfigData config;
    JumpHost jump;
    jump.id = QStringLiteral("jump");
    jump.name = QStringLiteral("Bastion");
    jump.host = QStringLiteral("bastion.example.com");
    jump.user = QStringLiteral("ops");
    jump.port = 2200;
    jump.identityFile = QStringLiteral("/tmp/jump-key");
    jump.authMethod = QStringLiteral("publickey");
    config.jumpHosts.append(jump);

    SshProfile profile;
    profile.id = QStringLiteral("target");
    profile.name = QStringLiteral("Target");
    profile.host = QStringLiteral("target.example.com");
    profile.user = QStringLiteral("alice");
    profile.port = 2222;
    profile.identityFile = QStringLiteral("/tmp/target-key");
    profile.backend = QStringLiteral("builtin");
    profile.authMethod = QStringLiteral("publickey");
    profile.jumpHostIds = QStringList{jump.id};
    config.profiles.append(profile);
    ConfigStore::normalize(&config);

    const LaunchResult result = SessionLauncher::create(
        SessionRequest::ssh(profile.id), config, QStringLiteral("0.1.0"));
    QVERIFY2(result.ok, qPrintable(result.error));
    QCOMPARE(result.spec.backend, LaunchBackend::BuiltinSsh);
    QVERIFY(!result.spec.isLocal);
    QCOMPARE(result.spec.displayName, profile.name);
    QCOMPARE(result.spec.builtinSsh.target.user, QStringLiteral("alice"));
    QCOMPARE(result.spec.builtinSsh.target.host, QStringLiteral("target.example.com"));
    QCOMPARE(result.spec.builtinSsh.target.port, 2222);
    QCOMPARE(result.spec.builtinSsh.jumps.size(), 1);
    QCOMPARE(result.spec.builtinSsh.jumps.first().name, QStringLiteral("Bastion"));
    QCOMPARE(result.spec.builtinSsh.jumps.first().port, 2200);
    QCOMPARE(result.spec.jumpHostNames, QStringList{QStringLiteral("Bastion")});
    QVERIFY(result.spec.builtinSsh.requestPty);
    QVERIFY(result.spec.hasSshSnapshot);
    QCOMPARE(result.spec.sshProfile.host, QStringLiteral("target.example.com"));
    QCOMPARE(result.spec.sshJumpHosts.size(), 1);
    QCOMPARE(result.spec.sshJumpHosts.first().host, QStringLiteral("bastion.example.com"));
}

void TestSessionLauncher::remoteDirectoryStartsInteractiveShell()
{
    AppConfigData config;
    SshProfile profile;
    profile.id = QStringLiteral("remote-dir");
    profile.name = QStringLiteral("Remote Dir");
    profile.host = QStringLiteral("example.com");
    profile.user = QStringLiteral("alice");
    profile.backend = QStringLiteral("builtin");
    profile.authMethod = QStringLiteral("auto");
    profile.remoteCommand = QStringLiteral("echo original");
    config.profiles.append(profile);
    ConfigStore::normalize(&config);

    SessionRequest request = SessionRequest::ssh(profile.id);
    request.remoteDirectory = QStringLiteral("/srv/it's data");
    const LaunchResult result = SessionLauncher::create(
        request, config, QStringLiteral("0.1.0"));
    QVERIFY2(result.ok, qPrintable(result.error));
    QCOMPARE(result.spec.initialInput,
             QStringLiteral("cd '/srv/it'\\''s data'\n"));
    QVERIFY(result.spec.sshProfile.remoteCommand.isEmpty());

    const LaunchResult normal = SessionLauncher::create(
        SessionRequest::ssh(profile.id), config, QStringLiteral("0.1.0"));
    QVERIFY2(normal.ok, qPrintable(normal.error));
    QVERIFY(normal.spec.initialInput.isEmpty());
    QCOMPARE(normal.spec.sshProfile.remoteCommand, QStringLiteral("echo original"));

    for (const QString &directory : {QStringLiteral("relative/path"),
                                     QStringLiteral("/srv/data\nrm -rf /"),
                                     QStringLiteral("/srv/data\r")}) {
        SessionRequest invalid = request;
        invalid.remoteDirectory = directory;
        const LaunchResult rejected = SessionLauncher::create(
            invalid, config, QStringLiteral("0.1.0"));
        QVERIFY(!rejected.ok);
        QVERIFY(rejected.error.contains(QStringLiteral("远端启动目录无效")));
    }

    if (QStandardPaths::findExecutable(QStringLiteral("ssh")).isEmpty())
        return;
    config.profiles[0].backend = QStringLiteral("openssh");
    const LaunchResult openssh = SessionLauncher::create(
        request, config, QStringLiteral("0.1.0"));
    QVERIFY2(openssh.ok, qPrintable(openssh.error));
    QCOMPARE(openssh.spec.initialInput,
             QStringLiteral("cd '/srv/it'\\''s data'\n"));
    QVERIFY(!openssh.spec.args.contains(QStringLiteral("echo original")));
    QVERIFY(openssh.spec.sshProfile.remoteCommand.isEmpty());
}

void TestSessionLauncher::sftpSpecUsesLaunchSnapshot()
{
    AppConfigData config;
    JumpHost jump;
    jump.id = QStringLiteral("jump");
    jump.name = QStringLiteral("Bastion");
    jump.host = QStringLiteral("bastion.example.com");
    jump.user = QStringLiteral("ops");
    config.jumpHosts.append(jump);
    SshProfile profile;
    profile.id = QStringLiteral("target");
    profile.name = QStringLiteral("Target");
    profile.host = QStringLiteral("target.example.com");
    profile.user = QStringLiteral("alice");
    profile.backend = QStringLiteral("builtin");
    profile.authMethod = QStringLiteral("auto");
    profile.jumpHostIds = QStringList{jump.id};
    config.profiles.append(profile);
    ConfigStore::normalize(&config);

    const LaunchResult result = SessionLauncher::create(
        SessionRequest::ssh(profile.id), config, QStringLiteral("0.1.0"));
    QVERIFY2(result.ok, qPrintable(result.error));

    config.profiles[0].host = QStringLiteral("changed.example.com");
    config.jumpHosts[0].host = QStringLiteral("changed-jump.example.com");

    const SftpLaunchSpec sftp = sftpLaunchSpecForSession(result.spec, QStringLiteral("/tmp"));
    QCOMPARE(sftp.profile.host, QStringLiteral("target.example.com"));
    QCOMPARE(sftp.jumpHosts.size(), 1);
    QCOMPARE(sftp.jumpHosts.first().host, QStringLiteral("bastion.example.com"));
    QCOMPARE(sftp.initialDirectory, QStringLiteral("/tmp"));
    QVERIFY(!sftp.useSystemSftp);
    QCOMPARE(sftp.builtinPlan.target.host, QStringLiteral("target.example.com"));

    LaunchSpec openssh;
    openssh.hasSshSnapshot = true;
    openssh.backend = LaunchBackend::Process;
    openssh.sshProfile = profile;
    openssh.sshJumpHosts = QVector<JumpHost>{jump};
    openssh.sshControlPath = QStringLiteral("/tmp/zerminal-session-a.sock");
    const SftpLaunchSpec fromSnapshot =
        sftpLaunchSpecForSession(openssh, QStringLiteral("/srv"));
    QVERIFY(fromSnapshot.useSystemSftp);
    QCOMPARE(fromSnapshot.profile.host, QStringLiteral("target.example.com"));
    QCOMPARE(fromSnapshot.jumpHosts.first().host, QStringLiteral("bastion.example.com"));
    QCOMPARE(fromSnapshot.controlPath, openssh.sshControlPath);
}

void TestSessionLauncher::opensshControlPathsAreUnique()
{
    if (QStandardPaths::findExecutable(QStringLiteral("ssh")).isEmpty())
        QSKIP("未找到 ssh 命令");

    AppConfigData config;
    SshProfile profile;
    profile.id = QStringLiteral("openssh");
    profile.name = QStringLiteral("OpenSSH");
    profile.host = QStringLiteral("localhost");
    profile.user = QStringLiteral("user");
    profile.backend = QStringLiteral("openssh");
    profile.authMethod = QStringLiteral("auto");
    config.profiles.append(profile);
    ConfigStore::normalize(&config);

    const LaunchResult first = SessionLauncher::create(
        SessionRequest::ssh(profile.id), config, QStringLiteral("0.1.0"));
    const LaunchResult second = SessionLauncher::create(
        SessionRequest::ssh(profile.id), config, QStringLiteral("0.1.0"));
    QVERIFY2(first.ok, qPrintable(first.error));
    QVERIFY2(second.ok, qPrintable(second.error));
    QVERIFY(!first.spec.sshControlPath.isEmpty());
    QVERIFY(!second.spec.sshControlPath.isEmpty());
    QVERIFY(first.spec.sshControlPath != second.spec.sshControlPath);
    QCOMPARE(sftpLaunchSpecForSession(first.spec).controlPath,
             first.spec.sshControlPath);
}

QTEST_GUILESS_MAIN(TestSessionLauncher)
#include "test_sessionlauncher.moc"
