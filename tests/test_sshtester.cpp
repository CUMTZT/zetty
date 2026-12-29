#include "core/Models.h"
#include "core/SshConnectionTester.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

using namespace zerminal;

class TestSshTester : public QObject {
    Q_OBJECT

private slots:
#ifdef Q_OS_UNIX
    void openSshSuccess();
    void openSshFailure();
    void openSshNeedsInteraction();
    void openSshJumpChainUsesBatchMode();
    void openSshMissingIdentityClassified();
    void openSshHostKeyClassified();
    void openSshHardFailuresAreNotInteractive();
    void openSshMultiHopDiagnostics();
#endif

    void builtinConnectionFailureFinishes();
#ifdef Q_OS_UNIX
    void unreferencedJumpHostUsesOpenSsh();
#endif

    void unreferencedKeyboardInteractiveJumpUsesBuiltin();
    void promptHandlerSupportsAsyncCallbacks();
};

class EnvironmentGuard {
public:
    ~EnvironmentGuard()
    {
        for (const QByteArray &name : names_)
            restore(name);
    }

    void set(const QByteArray &name, const QByteArray &value)
    {
        if (!names_.contains(name)) {
            names_.append(name);
            previous_.insert(name, qgetenv(name.constData()));
        }
        qputenv(name.constData(), value);
    }

    void prependPath(const QString &directory)
    {
        QByteArray path = qgetenv("PATH");
        QByteArray updated = QFile::encodeName(directory);
        if (!path.isEmpty())
            updated.append(':').append(path);
        set("PATH", updated);
    }

private:
    void restore(const QByteArray &name)
    {
        const QByteArray value = previous_.value(name);
        if (value.isEmpty())
            qunsetenv(name.constData());
        else
            qputenv(name.constData(), value);
    }

    QList<QByteArray> names_;
    QMap<QByteArray, QByteArray> previous_;
};

static QString writeFakeSsh(const QString &directory)
{
    const QString path = QDir(directory).filePath(QStringLiteral("ssh"));
    QFile program(path);
    if (!program.open(QIODevice::WriteOnly))
        return QString();
    program.write(R"(#!/bin/sh
if [ -n "$ZERMINAL_TEST_SSH_LOG" ]; then
    : > "$ZERMINAL_TEST_SSH_LOG"
    for arg in "$@"; do
        printf '%s\n' "$arg" >> "$ZERMINAL_TEST_SSH_LOG"
    done
fi
if [ -n "$ZERMINAL_TEST_SSH_CONFIG_COPY" ]; then
    previous=
    for arg in "$@"; do
        if [ "$previous" = "-F" ]; then
            cp "$arg" "$ZERMINAL_TEST_SSH_CONFIG_COPY"
        fi
        previous="$arg"
    done
fi
if [ -n "$ZERMINAL_TEST_SSH_COUNTER" ]; then
    count=0
    if [ -f "$ZERMINAL_TEST_SSH_COUNTER" ]; then
        count=$(cat "$ZERMINAL_TEST_SSH_COUNTER")
    fi
    count=$((count + 1))
    printf '%s\n' "$count" > "$ZERMINAL_TEST_SSH_COUNTER"
    if [ -n "$ZERMINAL_TEST_SSH_FAIL_AT" ] && [ "$count" = "$ZERMINAL_TEST_SSH_FAIL_AT" ]; then
        echo 'user@jump2.example: Permission denied (publickey).' >&2
        exit 255
    fi
fi
case "$ZERMINAL_TEST_SSH_MODE" in
    success) exit 0 ;;
    refused)
        echo 'ssh: connect to host host.example port 2222: Connection refused' >&2
        exit 255
        ;;
    auth)
        echo 'user@host.example: Permission denied (publickey,password).' >&2
        exit 255
        ;;
    hostkey)
        echo 'Host key verification failed.' >&2
        exit 255
        ;;
    hostkeychanged)
        echo 'WARNING: REMOTE HOST IDENTIFICATION HAS CHANGED!' >&2
        echo 'Host key verification failed.' >&2
        exit 255
        ;;
    publickeyonly)
        echo 'user@host.example: Permission denied (publickey).' >&2
        exit 255
        ;;
    algo)
        echo 'Unable to negotiate with host.example: no matching key exchange method found.' >&2
        exit 255
        ;;
    missingkey)
        echo 'Warning: Identity file /tmp/zerminal-missing-key not accessible: No such file or directory.' >&2
        echo 'user@host.example: Permission denied (publickey).' >&2
        exit 255
        ;;
    *)
        echo 'unexpected fake ssh mode' >&2
        exit 255
        ;;
esac
)");
    program.close();
    if (!program.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                | QFileDevice::ExeOwner)) {
        return QString();
    }
    return path;
}

static SshProfile testProfile()
{
    SshProfile profile;
    profile.id = QStringLiteral("test-profile");
    profile.name = QStringLiteral("测试主机");
    profile.host = QStringLiteral("host.example");
    profile.user = QStringLiteral("user");
    profile.port = 2222;
    profile.backend = SshBackend::OpenSsh;
    return profile;
}

static void prepareFakeSsh(EnvironmentGuard *env, const QTemporaryDir &dir)
{
    QVERIFY(!writeFakeSsh(dir.path()).isEmpty());
    env->set("ZERMINAL_TEST_SSH_MODE", "success");
    env->set("ZERMINAL_TEST_SSH_LOG", QFile::encodeName(dir.filePath("args.log")));
    env->set("ZERMINAL_TEST_SSH_CONFIG_COPY", QFile::encodeName(dir.filePath("ssh_config")));
    env->prependPath(dir.path());
}

static QList<QVariant> runTester(SshConnectionTester &tester, QSignalSpy &spy,
                                 const SshProfile &profile, const AppConfigData &config)
{
    tester.testProfile(profile, config);
    QElapsedTimer timer;
    timer.start();
    while (spy.count() < 1 && timer.elapsed() < 10000)
        QTest::qWait(10);
    if (spy.count() < 1)
        return {};
    return spy.takeFirst();
}

static QList<QVariant> waitForResult(QSignalSpy &spy)
{
    QElapsedTimer timer;
    timer.start();
    while (spy.count() < 1 && timer.elapsed() < 10000)
        QTest::qWait(10);
    if (spy.count() < 1)
        return {};
    return spy.takeFirst();
}

#ifdef Q_OS_UNIX
void TestSshTester::openSshSuccess()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    EnvironmentGuard env;
    prepareFakeSsh(&env, dir);
    AppConfigData config;
    SshConnectionTester tester;
    QSignalSpy spy(&tester, &SshConnectionTester::finished);
    const QList<QVariant> result = runTester(tester, spy, testProfile(), config);
    QVERIFY(!result.isEmpty());
    QVERIFY2(result.at(0).toBool(), qPrintable(result.at(2).toString()));
    QVERIFY(!result.at(1).toBool());
    QVERIFY(result.at(2).toString().contains(QStringLiteral("连接成功")));
    QVERIFY(result.at(2).toString().contains(QStringLiteral("OpenSSH")));
    QVERIFY(result.at(2).toString().contains(QStringLiteral("测试主机")));
    QCOMPARE(tester.diagnostics().size(), 1);
    QVERIFY(tester.diagnostics().at(0).isTarget);
    QCOMPARE(tester.diagnostics().at(0).state, SshConnectionState::Succeeded);
    QCOMPARE(tester.diagnostics().at(0).stage, SshConnectionStage::Ready);

    QFile log(dir.filePath(QStringLiteral("args.log")));
    QVERIFY(log.open(QIODevice::ReadOnly));
    const QByteArray args = log.readAll();
    QVERIFY(args.contains("BatchMode=yes"));
    QVERIFY(args.contains("user@host.example"));
    QVERIFY(args.contains("-p\n2222"));
    QVERIFY(args.trimmed().endsWith("true"));
}

void TestSshTester::openSshFailure()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    EnvironmentGuard env;
    prepareFakeSsh(&env, dir);
    env.set("ZERMINAL_TEST_SSH_MODE", "refused");
    AppConfigData config;
    SshConnectionTester tester;
    QSignalSpy spy(&tester, &SshConnectionTester::finished);
    const QList<QVariant> result = runTester(tester, spy, testProfile(), config);
    QVERIFY(!result.isEmpty());
    QVERIFY(!result.at(0).toBool());
    QVERIFY(!result.at(1).toBool());
    QVERIFY2(result.at(2).toString().contains(QStringLiteral("Connection refused")),
             qPrintable(result.at(2).toString()));
    QCOMPARE(tester.diagnostics().size(), 1);
    QCOMPARE(tester.diagnostics().at(0).stage, SshConnectionStage::Tcp);
}

void TestSshTester::openSshNeedsInteraction()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    EnvironmentGuard env;
    prepareFakeSsh(&env, dir);
    env.set("ZERMINAL_TEST_SSH_MODE", "auth");
    AppConfigData config;
    SshConnectionTester tester;
    QSignalSpy spy(&tester, &SshConnectionTester::finished);
    const QList<QVariant> result = runTester(tester, spy, testProfile(), config);
    QVERIFY(!result.isEmpty());
    QVERIFY(!result.at(0).toBool());
    QVERIFY2(result.at(1).toBool(), qPrintable(result.at(2).toString()));
    QVERIFY(result.at(2).toString().contains(QStringLiteral("非交互模式")));
    QCOMPARE(tester.diagnostics().size(), 1);
    QCOMPARE(tester.diagnostics().at(0).stage, SshConnectionStage::Authentication);
}

void TestSshTester::openSshJumpChainUsesBatchMode()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    EnvironmentGuard env;
    prepareFakeSsh(&env, dir);
    AppConfigData config;
    JumpHost jump;
    jump.id = QStringLiteral("jump-1");
    jump.name = QStringLiteral("堡垒机");
    jump.host = QStringLiteral("jump.example");
    jump.user = QStringLiteral("ops");
    jump.port = 2200;
    config.jumpHosts.append(jump);
    SshProfile profile = testProfile();
    profile.jumpHostIds = QStringList{jump.id};

    SshConnectionTester tester;
    QSignalSpy spy(&tester, &SshConnectionTester::finished);
    const QList<QVariant> result = runTester(tester, spy, profile, config);
    QVERIFY(!result.isEmpty());
    QVERIFY2(result.at(0).toBool(), qPrintable(result.at(2).toString()));

    QFile log(dir.filePath(QStringLiteral("args.log")));
    QVERIFY(log.open(QIODevice::ReadOnly));
    const QByteArray args = log.readAll();
    QVERIFY(args.contains("zerminal-jump-1"));

    QFile sshConfig(dir.filePath(QStringLiteral("ssh_config")));
    QVERIFY(sshConfig.open(QIODevice::ReadOnly));
    const QString text = QString::fromUtf8(sshConfig.readAll());
    QVERIFY(text.contains(QStringLiteral("Host zerminal-jump-1")));
    QVERIFY(text.contains(QStringLiteral("BatchMode yes")));
    QCOMPARE(tester.diagnostics().size(), 2);
    QCOMPARE(tester.diagnostics().at(0).state, SshConnectionState::Succeeded);
    QCOMPARE(tester.diagnostics().at(0).stage, SshConnectionStage::Tunnel);
    QCOMPARE(tester.diagnostics().at(1).state, SshConnectionState::Succeeded);
    QVERIFY(!tester.diagnostics().at(0).isTarget);
    QVERIFY(tester.diagnostics().at(1).isTarget);
}

void TestSshTester::openSshMissingIdentityClassified()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    EnvironmentGuard env;
    prepareFakeSsh(&env, dir);
    env.set("ZERMINAL_TEST_SSH_MODE", "missingkey");
    SshProfile profile = testProfile();
    profile.identityFile = QStringLiteral("/tmp/zerminal-missing-key");
    AppConfigData config;
    SshConnectionTester tester;
    QSignalSpy spy(&tester, &SshConnectionTester::finished);
    const QList<QVariant> result = runTester(tester, spy, profile, config);
    QVERIFY(!result.isEmpty());
    QVERIFY(!result.at(0).toBool());
    QVERIFY(!result.at(1).toBool());
    QCOMPARE(tester.diagnostics().size(), 1);
    QCOMPARE(tester.diagnostics().at(0).stage, SshConnectionStage::LocalConfig);
    QVERIFY(result.at(2).toString().contains(QStringLiteral("本地配置/密钥")));
}

void TestSshTester::openSshHostKeyClassified()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    EnvironmentGuard env;
    prepareFakeSsh(&env, dir);
    env.set("ZERMINAL_TEST_SSH_MODE", "hostkey");
    AppConfigData config;
    SshConnectionTester tester;
    QSignalSpy spy(&tester, &SshConnectionTester::finished);
    const QList<QVariant> result = runTester(tester, spy, testProfile(), config);
    QVERIFY(!result.isEmpty());
    QVERIFY(!result.at(0).toBool());
    QVERIFY(result.at(1).toBool());
    QCOMPARE(tester.diagnostics().size(), 1);
    QCOMPARE(tester.diagnostics().at(0).stage, SshConnectionStage::HostKey);
    QVERIFY(result.at(2).toString().contains(QStringLiteral("主机密钥校验")));
}

void TestSshTester::openSshHardFailuresAreNotInteractive()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    EnvironmentGuard env;
    prepareFakeSsh(&env, dir);

    const struct {
        const char *mode;
        SshConnectionStage stage;
        const char *stageText;
    } cases[] = {
        {"hostkeychanged", SshConnectionStage::HostKey, "主机密钥校验"},
        {"publickeyonly", SshConnectionStage::Authentication, "身份认证"},
        {"algo", SshConnectionStage::Handshake, "SSH 握手"},
    };
    for (const auto &testCase : cases) {
        env.set("ZERMINAL_TEST_SSH_MODE", testCase.mode);
        AppConfigData config;
        SshConnectionTester tester;
        QSignalSpy spy(&tester, &SshConnectionTester::finished);
        const QList<QVariant> result = runTester(tester, spy, testProfile(), config);
        QVERIFY(!result.isEmpty());
        QVERIFY2(!result.at(0).toBool(), qPrintable(result.at(2).toString()));
        QVERIFY2(!result.at(1).toBool(), qPrintable(result.at(2).toString()));
        QCOMPARE(tester.diagnostics().size(), 1);
        QCOMPARE(tester.diagnostics().at(0).stage, testCase.stage);
        QVERIFY2(!result.at(2).toString().contains(QStringLiteral("非交互模式")),
                 qPrintable(result.at(2).toString()));
        QVERIFY2(result.at(2).toString().contains(QString::fromUtf8(testCase.stageText)),
                 qPrintable(result.at(2).toString()));
    }
}

void TestSshTester::openSshMultiHopDiagnostics()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    EnvironmentGuard env;
    prepareFakeSsh(&env, dir);
    env.set("ZERMINAL_TEST_SSH_COUNTER", QFile::encodeName(dir.filePath("count.log")));
    env.set("ZERMINAL_TEST_SSH_FAIL_AT", "2");

    JumpHost first;
    first.id = QStringLiteral("jump-1");
    first.name = QStringLiteral("第一跳");
    first.host = QStringLiteral("jump1.example");
    first.user = QStringLiteral("ops");
    first.port = 2200;
    JumpHost second;
    second.id = QStringLiteral("jump-2");
    second.name = QStringLiteral("第二跳");
    second.host = QStringLiteral("jump2.example");
    second.user = QStringLiteral("ops");
    second.port = 2201;
    AppConfigData config;
    config.jumpHosts = {first, second};
    SshProfile profile = testProfile();
    profile.jumpHostIds = QStringList{first.id, second.id};

    SshConnectionTester tester;
    QSignalSpy spy(&tester, &SshConnectionTester::finished);
    const QList<QVariant> result = runTester(tester, spy, profile, config);
    QVERIFY(!result.isEmpty());
    QVERIFY(!result.at(0).toBool());
    QVERIFY(!result.at(1).toBool());
    QCOMPARE(tester.diagnostics().size(), 3);
    QCOMPARE(tester.diagnostics().at(0).state, SshConnectionState::Succeeded);
    QCOMPARE(tester.diagnostics().at(1).state, SshConnectionState::Failed);
    QCOMPARE(tester.diagnostics().at(1).stage, SshConnectionStage::Authentication);
    QCOMPARE(tester.diagnostics().at(2).state, SshConnectionState::Skipped);
    QVERIFY(result.at(2).toString().contains(QStringLiteral("到跳板机 2")));
    QVERIFY(result.at(2).toString().contains(QStringLiteral("身份认证")));
    QVERIFY(result.at(2).toString().contains(QStringLiteral("Permission denied")));
    QVERIFY(tester.diagnostics().at(1).detail.startsWith(
        QStringLiteral("到该跳的链路失败")));

    QFile countFile(dir.filePath("count.log"));
    QVERIFY(countFile.open(QIODevice::ReadOnly));
    QCOMPARE(countFile.readAll().trimmed(), QByteArray("2"));
}
#endif

void TestSshTester::builtinConnectionFailureFinishes()
{
    SshProfile profile;
    profile.id = QStringLiteral("builtin-failure");
    profile.name = QStringLiteral("内置连接");
    profile.host = QStringLiteral("127.0.0.1");
    profile.user = QStringLiteral("nobody");
    profile.port = 1;
    profile.backend = SshBackend::Builtin;
    AppConfigData config;
    config.ssh.connectTimeout = 2; // A filtered loopback port can time out instead of refusing.
    SshConnectionTester tester;
    QSignalSpy spy(&tester, &SshConnectionTester::finished);
    const QList<QVariant> result = runTester(tester, spy, profile, config);
    QVERIFY(!result.isEmpty());
    QVERIFY2(!result.at(0).toBool(), qPrintable(result.at(2).toString()));
    QVERIFY(result.at(2).toString().contains(QStringLiteral("内置连接")));
    QCOMPARE(tester.diagnostics().size(), 1);
    QVERIFY(tester.diagnostics().at(0).isTarget);
    QCOMPARE(tester.diagnostics().at(0).state, SshConnectionState::Failed);
    QCOMPARE(tester.diagnostics().at(0).stage, SshConnectionStage::Tcp);
    QVERIFY(result.at(2).toString().contains(QStringLiteral("建立 TCP 连接")));
}

#ifdef Q_OS_UNIX
void TestSshTester::unreferencedJumpHostUsesOpenSsh()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    EnvironmentGuard env;
    prepareFakeSsh(&env, dir);
    AppConfigData config;
    JumpHost jump;
    jump.id = QStringLiteral("jump-1");
    jump.name = QStringLiteral("堡垒机");
    jump.host = QStringLiteral("jump.example");
    jump.user = QStringLiteral("ops");
    jump.port = 2200;
    jump.authMethod = SshAuthMethod::Auto;
    config.jumpHosts.append(jump);

    SshConnectionTester tester;
    QSignalSpy spy(&tester, &SshConnectionTester::finished);
    tester.testJumpHost(jump, config);
    const QList<QVariant> result = waitForResult(spy);
    QVERIFY(!result.isEmpty());
    QVERIFY2(result.at(0).toBool(), qPrintable(result.at(2).toString()));
    QVERIFY(result.at(2).toString().contains(QStringLiteral("OpenSSH")));
    QVERIFY(result.at(2).toString().contains(QStringLiteral("堡垒机")));
    QVERIFY(result.at(2).toString().contains(QStringLiteral("未执行远端命令")));
    QCOMPARE(tester.diagnostics().size(), 1);
    QCOMPARE(tester.diagnostics().at(0).stage, SshConnectionStage::Ready);

    QFile log(dir.filePath(QStringLiteral("args.log")));
    QVERIFY(log.open(QIODevice::ReadOnly));
    const QByteArray args = log.readAll();
    QVERIFY(args.contains("-p\n2200"));
    QVERIFY(args.contains("-N"));
    QVERIFY(args.contains("ops@jump.example"));
}
#endif

void TestSshTester::unreferencedKeyboardInteractiveJumpUsesBuiltin()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    EnvironmentGuard env;
    prepareFakeSsh(&env, dir);
    AppConfigData config;
    config.ssh.connectTimeout = 2; // A filtered loopback port can time out instead of refusing.
    JumpHost jump;
    jump.id = QStringLiteral("jump-otp");
    jump.name = QStringLiteral("OTP 堡垒机");
    jump.host = QStringLiteral("127.0.0.1");
    jump.user = QStringLiteral("ops");
    jump.port = 1;
    jump.authMethod = SshAuthMethod::KeyboardInteractive;
    config.jumpHosts.append(jump);

    SshConnectionTester tester;
    QSignalSpy spy(&tester, &SshConnectionTester::finished);
    tester.testJumpHost(jump, config);
    const QList<QVariant> result = waitForResult(spy);
    QVERIFY(!result.isEmpty());
    QVERIFY(!result.at(0).toBool());
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("args.log"))));
    QCOMPARE(tester.diagnostics().size(), 1);
    QCOMPARE(tester.diagnostics().at(0).stage, SshConnectionStage::Tcp);
}

void TestSshTester::promptHandlerSupportsAsyncCallbacks()
{
    SshPromptRequest request;
    request.type = SshPromptRequest::Type::Password;
    request.host = QStringLiteral("host.example");
    request.user = QStringLiteral("user");

    int syncCalls = 0;
    SshPromptResponse syncResult;
    SshPromptHandler syncHandler = [&syncCalls](const SshPromptRequest &) {
        ++syncCalls;
        SshPromptResponse response;
        response.accepted = true;
        response.secret = QStringLiteral("sync-secret");
        return response;
    };
    syncHandler(request, [&syncResult](SshPromptResponse response) {
        syncResult = response;
    });
    QCOMPARE(syncCalls, 1);
    QVERIFY(syncResult.accepted);
    QCOMPARE(syncResult.secret, QStringLiteral("sync-secret"));

    SshPromptResponseCallback pending;
    SshPromptHandler asyncHandler = [&pending](const SshPromptRequest &,
                                               SshPromptResponseCallback callback) {
        pending = std::move(callback);
    };
    int asyncCalls = 0;
    SshPromptResponse asyncResult;
    asyncHandler(request, [&asyncCalls, &asyncResult](SshPromptResponse response) {
        ++asyncCalls;
        asyncResult = response;
    });
    QCOMPARE(asyncCalls, 0);
    QVERIFY(pending);
    SshPromptResponse reply;
    reply.accepted = true;
    reply.secret = QStringLiteral("async-secret");
    pending(reply);
    pending(reply);
    QCOMPARE(asyncCalls, 1);
    QCOMPARE(asyncResult.secret, QStringLiteral("async-secret"));

    int invoked = 0;
    SshPromptResponse cancelledResult;
    cancelledResult.accepted = true;
    SshPromptHandler cancellable = [&invoked](const SshPromptRequest &,
                                              SshPromptResponseCallback callback,
                                              SshPromptCancelledCallback isCancelled) {
        ++invoked;
        if (callback)
            callback(SshPromptResponse());
        if (isCancelled)
            (void)isCancelled();
    };
    cancellable(request, [&cancelledResult](SshPromptResponse response) {
        cancelledResult = response;
    }, []() { return true; });
    QCOMPARE(invoked, 0);
    QVERIFY(!cancelledResult.accepted);
}

QTEST_GUILESS_MAIN(TestSshTester)
#include "test_sshtester.moc"
