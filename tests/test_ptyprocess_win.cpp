#include "core/PtyProcess.h"
#include "core/SessionLauncher.h"
#include "core/Wsl.h"
#include "TestShell.h"

#include <QFile>
#include <QtTest>
#include <windows.h>

using namespace zerminal;

class TestConPty : public QObject {
    Q_OBJECT
private slots:
    void consoleSizeAndUnicodeArguments();
    void interactiveShellAndForegroundJob();
    void wslConsoleDoesNotReportForegroundJob();
    void restartWithPendingInput();
    void outputDrainedBeforeExit();
    void wslLaunchPlan();
    void wslPromptPathResolution();
    void interactiveWsl();
};

// Run the test executable itself inside ConPTY. This exercises actual console
// APIs without depending on localized shell output or a user's startup scripts.
static int probe(const QStringList &args)
{
    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    auto print = [out](const QString &str) {
        DWORD count;
        WriteConsoleW(out, str.utf16(), static_cast<DWORD>(str.size()), &count, nullptr);
    };
    if (args.at(1) == QLatin1String("--output")) {
        for (int i = 0; i < 5000; ++i)
            print(QStringLiteral("record-%1 abcdefghijklmnopqrstuvwxyz\r\n").arg(i));
        print(QStringLiteral("end-of-output"));
        return 42;
    }
    if (args.mid(2) != QStringList{QStringLiteral("中文 \"参数\""), QString(), QStringLiteral("x y\\")}
        || qEnvironmentVariable("ZERMINAL_PROBE") != QDir::currentPath())
        return 2;
    for (;;) {
        CONSOLE_SCREEN_BUFFER_INFO info{};
        if (!GetConsoleScreenBufferInfo(out, &info))
            return 3;
        print(QStringLiteral("宽高%1x%2\r\n").arg(info.dwSize.X).arg(info.dwSize.Y));
        if (info.dwSize.X == 99 && info.dwSize.Y == 31)
            return 0;
        Sleep(50);
    }
}

void TestConPty::consoleSizeAndUnicodeArguments()
{
    QTemporaryDir dir(QDir::tempPath() + QStringLiteral("/终端 测试-XXXXXX"));
    QVERIFY(dir.isValid());
    LaunchSpec spec;
    spec.program = QCoreApplication::applicationFilePath();
    spec.workingDirectory = dir.path();
    spec.environment.insert(QStringLiteral("ZERMINAL_PROBE"), dir.path());
    spec.args = QStringList{QStringLiteral("--size"), QStringLiteral("中文 \"参数\""),
                            QString(), QStringLiteral("x y\\")};
    PtyProcess pty;
    QByteArray output;
    connect(&pty, &PtyProcess::dataReceived, this, [&](const QByteArray &data) { output += data; });
    QSignalSpy finished(&pty, &PtyProcess::finished);
    QString error;
    QVERIFY2(pty.start(spec, 91, 33, &error), qPrintable(error));
    QTRY_VERIFY(output.contains("宽高91x33"));
    pty.resize(99, 31);
    QTRY_COMPARE(finished.count(), 1);
    QVERIFY(output.contains("宽高99x31"));
    QCOMPARE(finished.first().first().toInt(), 0);
}

void TestConPty::interactiveShellAndForegroundJob()
{
    LaunchSpec spec;
    spec.program = testShell();
    spec.args = QStringList{QStringLiteral("/d"), QStringLiteral("/q")};
    spec.environment.insert(QStringLiteral("ZERMINAL_PROBE"), QStringLiteral("round-trip"));
    PtyProcess pty;
    QByteArray output;
    connect(&pty, &PtyProcess::dataReceived, this, [&](const QByteArray &data) { output += data; });
    QSignalSpy finished(&pty, &PtyProcess::finished);
    QVERIFY(pty.start(spec, 100, 30));
    QSignalSpy capacityChanged(&pty, &PtyProcess::writeBufferChanged);
    const qint64 initialCapacity = pty.writeCapacity();
    QVERIFY(initialCapacity > 0);
    QVERIFY(pty.write("echo %ZERMINAL_PROBE%\r"));
    QTRY_VERIFY(!capacityChanged.isEmpty());
    QTRY_COMPARE(pty.writeCapacity(), initialCapacity);
    QTRY_VERIFY(output.contains("round-trip"));
    QVERIFY(!pty.hasForegroundJob());
    pty.write("cmd /d\r");
    QTRY_VERIFY(pty.hasForegroundJob());
    pty.write("exit\r");
    QTRY_VERIFY(!pty.hasForegroundJob());
    pty.write("exit 7\r");
    QTRY_COMPARE(finished.count(), 1);
    QCOMPARE(finished.first().first().toInt(), 7);
    QVERIFY(!pty.isRunning());
}

void TestConPty::wslConsoleDoesNotReportForegroundJob()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    LaunchSpec spec;
    spec.program = testShell();
    spec.args = QStringList{QStringLiteral("/d"), QStringLiteral("/q")};
    spec.workingDirectory = dir.path();
    // The Windows job still sees a native child process here; a WSL launch
    // must ignore it because the Linux foreground job is not observable.
    spec.request = SessionRequest::local(QStringLiteral("Debian"));
    PtyProcess pty;
    QVERIFY(pty.start(spec, 100, 30));
    const QString marker = dir.filePath(QStringLiteral("child.marker"));
    QVERIFY(pty.write("cmd /d /c \"echo x>child.marker & ping -n 30 127.0.0.1 >nul\"\r"));
    QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(marker), 5000);
    QTest::qWait(100);
    QVERIFY(!pty.hasForegroundJob());
    pty.stop();
}

void TestConPty::restartWithPendingInput()
{
    LaunchSpec spec;
    spec.program = testShell();
    PtyProcess pty;
    QSignalSpy rejected(&pty, &PtyProcess::writeRejected);
    QSignalSpy finished(&pty, &PtyProcess::finished);
    QVERIFY(pty.start(spec, 80, 24));
    const HANDLE old = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pty.processId()));
    QVERIFY(old);
    QVERIFY(pty.write(QByteArray(5 * 1024 * 1024, 'a')));
    QVERIFY(!pty.write(QByteArray(9 * 1024 * 1024, 'b')));
    QCOMPARE(rejected.count(), 1);
    QVERIFY(pty.pendingWriteBytes() > 0);
    QElapsedTimer timer;
    timer.start();
    pty.stop();
    QVERIFY(timer.elapsed() < 200);
    QVERIFY(pty.start(spec, 80, 24));
    QTRY_COMPARE(WaitForSingleObject(old, 0), DWORD(WAIT_OBJECT_0));
    CloseHandle(old);
    QCOMPARE(finished.count(), 0);
    QCOMPARE(pty.pendingWriteBytes(), 0);
    pty.stop();
    spec.program = QStringLiteral("zerminal-not-a-real-program.exe");
    QString error;
    QVERIFY(!pty.start(spec, 80, 24, &error));
    QVERIFY(!error.isEmpty());
}

void TestConPty::outputDrainedBeforeExit()
{
    LaunchSpec spec;
    spec.program = QCoreApplication::applicationFilePath();
    spec.args = QStringList{QStringLiteral("--output")};
    PtyProcess pty;
    QByteArray output;
    connect(&pty, &PtyProcess::dataReceived, this, [&](const QByteArray &data) {
        QVERIFY(data.size() <= 16384);
        output += data;
    });
    QSignalSpy finished(&pty, &PtyProcess::finished);
    QVERIFY(pty.start(spec, 80, 24));
    QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 10000);
    QCOMPARE(finished.first().first().toInt(), 42);
    QVERIFY(output.contains("end-of-output"));
}

void TestConPty::wslLaunchPlan()
{
    AppConfigData config;
    config.terminal.shell = QStringLiteral("not-a-shell.exe");
    config.terminal.workingDirectory = QStringLiteral("Z:/missing");
    QVERIFY(!SessionLauncher::create(SessionRequest::local(QStringLiteral("--exec")), config, {}).ok);
    const auto names = Wsl::distributions();
    if (names.isEmpty())
        return;
    const auto request = SessionRequest::local(names.first());
    QVERIFY(request != SessionRequest::local());
    auto launch = SessionLauncher::create(request, config, {});
    QVERIFY2(launch.ok, qPrintable(launch.error));
    QVERIFY(launch.spec.isLocal);
    QCOMPARE(launch.spec.request.wslDistribution, names.first());
    QCOMPARE(launch.spec.args, (QStringList{QStringLiteral("--distribution"), names.first(),
                                            QStringLiteral("--cd"), QStringLiteral("~")}));
    config.terminal.wslWorkingDirectory = QStringLiteral("/home/my project");
    launch = SessionLauncher::create(request, config, {});
    QVERIFY(launch.ok);
    QCOMPARE(launch.spec.args.last(), config.terminal.wslWorkingDirectory);
    config.terminal.wslWorkingDirectory = QStringLiteral("C:/bad");
    QVERIFY(!SessionLauncher::create(request, config, {}).ok);
    QCOMPARE(Wsl::explorerPath(names.first(), QStringLiteral("/var/log")),
             QStringLiteral("//wsl.localhost/") + names.first() + QStringLiteral("/var/log"));
}

void TestConPty::wslPromptPathResolution()
{
    QCOMPARE(Wsl::resolvePromptPath(QStringLiteral("root"), QStringLiteral("~/zhangteng")),
             QStringLiteral("/root/zhangteng"));
    QCOMPARE(Wsl::resolvePromptPath(QStringLiteral("alice"), QStringLiteral("~")),
             QStringLiteral("/home/alice"));
    QCOMPARE(Wsl::resolvePromptPath(QStringLiteral("alice"), QStringLiteral("~/work")),
             QStringLiteral("/home/alice/work"));
    QCOMPARE(Wsl::resolvePromptPath(QStringLiteral("alice"), QStringLiteral("/var/log")),
             QStringLiteral("/var/log"));
    QVERIFY(Wsl::resolvePromptPath(QString(), QStringLiteral("~")).isEmpty());
    QVERIFY(Wsl::resolvePromptPath(QStringLiteral("../x"), QStringLiteral("~/work")).isEmpty());
}

void TestConPty::interactiveWsl()
{
    const auto name = qEnvironmentVariable("ZERMINAL_TEST_WSL");
    if (name.isEmpty())
        QSKIP("Set ZERMINAL_TEST_WSL to an installed distribution for the interactive test");
    AppConfigData config;
    config.terminal.wslWorkingDirectory = QStringLiteral("/tmp");
    const auto launch = SessionLauncher::create(SessionRequest::local(name), config, QStringLiteral("test"));
    QVERIFY2(launch.ok, qPrintable(launch.error));
    PtyProcess pty;
    QByteArray output;
    connect(&pty, &PtyProcess::dataReceived, this, [&](const QByteArray &data) { output += data; });
    QSignalSpy finished(&pty, &PtyProcess::finished);
    QString error;
    QVERIFY2(pty.start(launch.spec, 110, 28, &error), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(!output.isEmpty(), 12000);
    QTest::qWait(300);
    QVERIFY(!pty.hasForegroundJob());
    QVERIFY(pty.write(" printf 'WSL-OK:%s:%s:%s\\n' \"$WSL_DISTRO_NAME\" \"$PWD\" \"$ZERMINAL\"; exit 0\r"));
    QTRY_VERIFY_WITH_TIMEOUT(!finished.isEmpty(), 12000);
    QCOMPARE(finished.first().first().toInt(), 0);
    QVERIFY2(output.contains("WSL-OK:" + name.toUtf8() + ":/tmp:1"), output.constData());
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() > 1 && (args.at(1) == "--size" || args.at(1) == "--output"))
        return probe(args);
    TestConPty tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "test_ptyprocess_win.moc"
