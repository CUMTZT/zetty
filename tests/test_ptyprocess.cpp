#include "core/PtyProcess.h"

#include <QElapsedTimer>
#include <QSignalSpy>
#include <QtTest>

#include <cerrno>
#include <csignal>

using namespace zerminal;

class TestPtyProcess : public QObject {
    Q_OBJECT

private slots:
    void runsCommandAndReportsExit();
    void reportsNonZeroExit();
    void initialPtySize();
    void interactiveRoundTrip();
    void stopTerminatesChild();
    void stopAndRestartWhileOldChildIgnoresHangup();
    void largeOutputBeforeExit();
    void foregroundJobDetection();
    void oversizedWritePreservesQueuedInput();
};

void TestPtyProcess::runsCommandAndReportsExit()
{
    LaunchSpec spec;
    spec.program = QStringLiteral("/bin/sh");
    spec.args = QStringList{QStringLiteral("-c"), QStringLiteral("printf 'hello pty\\n'")};
    spec.environment.insert(QStringLiteral("TERM"), QStringLiteral("xterm-256color"));

    PtyProcess pty;
    QSignalSpy dataSpy(&pty, &PtyProcess::dataReceived);
    QSignalSpy finishedSpy(&pty, &PtyProcess::finished);
    QString error;
    QVERIFY2(pty.start(spec, 80, 24, &error), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(finishedSpy.count() == 1, 5000);
    QByteArray output;
    for (const QList<QVariant> &args : dataSpy)
        output.append(args.at(0).toByteArray());
    QVERIFY2(output.contains("hello pty"), output.constData());
    QCOMPARE(finishedSpy.at(0).at(0).toInt(), 0);
    QCOMPARE(finishedSpy.at(0).at(1).toBool(), true);
    QVERIFY(finishedSpy.at(0).at(2).toString().contains(QStringLiteral("0")));
    QVERIFY(!pty.isRunning());
}

void TestPtyProcess::reportsNonZeroExit()
{
    LaunchSpec spec;
    spec.program = QStringLiteral("/bin/sh");
    spec.args = QStringList{QStringLiteral("-c"), QStringLiteral("exit 42")};
    PtyProcess pty;
    QSignalSpy finishedSpy(&pty, &PtyProcess::finished);
    QVERIFY(pty.start(spec, 80, 24));
    QTRY_VERIFY_WITH_TIMEOUT(finishedSpy.count() == 1, 5000);
    QCOMPARE(finishedSpy.at(0).at(0).toInt(), 42);
    QCOMPARE(finishedSpy.at(0).at(1).toBool(), true);
}

void TestPtyProcess::initialPtySize()
{
    LaunchSpec spec;
    spec.program = QStringLiteral("/bin/sh");
    spec.args = QStringList{QStringLiteral("-c"), QStringLiteral("stty size")};
    PtyProcess pty;
    QSignalSpy dataSpy(&pty, &PtyProcess::dataReceived);
    QSignalSpy finishedSpy(&pty, &PtyProcess::finished);
    QVERIFY(pty.start(spec, 91, 33));
    QTRY_VERIFY_WITH_TIMEOUT(finishedSpy.count() == 1, 5000);
    QByteArray output;
    for (const QList<QVariant> &args : dataSpy)
        output.append(args.at(0).toByteArray());
    QVERIFY2(output.contains("33 91"), output.constData());
}

void TestPtyProcess::interactiveRoundTrip()
{
    LaunchSpec spec;
    spec.program = QStringLiteral("/bin/cat");
    PtyProcess pty;
    QSignalSpy dataSpy(&pty, &PtyProcess::dataReceived);
    QVERIFY(pty.start(spec, 80, 24));
    // Let the child start, then send a line. The tty echoes it and cat prints it.
    QTest::qWait(150);
    pty.write(QByteArray("round-trip-token\n"));
    QTRY_VERIFY_WITH_TIMEOUT(dataSpy.count() >= 1, 3000);
    QByteArray output;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 1500 && output.count("round-trip-token") < 2) {
        QTest::qWait(30);
        output.clear();
        for (const QList<QVariant> &args : dataSpy)
            output.append(args.at(0).toByteArray());
    }
    QVERIFY2(output.count("round-trip-token") >= 2, output.constData());
    QVERIFY(pty.isRunning());
    pty.stop();
    QVERIFY(!pty.isRunning());
}

void TestPtyProcess::stopTerminatesChild()
{
    LaunchSpec spec;
    spec.program = QStringLiteral("/bin/sh");
    spec.args = QStringList{QStringLiteral("-c"), QStringLiteral("sleep 30")};
    PtyProcess pty;
    QSignalSpy finishedSpy(&pty, &PtyProcess::finished);
    QVERIFY(pty.start(spec, 80, 24));
    QTest::qWait(100);
    QVERIFY(pty.isRunning());
    pty.stop();
    QVERIFY(!pty.isRunning());
    QTest::qWait(200);
    // Intentional stop suppresses the finished signal.
    QCOMPARE(finishedSpy.count(), 0);
}

void TestPtyProcess::stopAndRestartWhileOldChildIgnoresHangup()
{
    LaunchSpec spec;
    spec.program = QStringLiteral("/bin/sh");
    spec.args = QStringList{QStringLiteral("-c"),
                            QStringLiteral("trap '' HUP; printf ready; exec sleep 10")};
    PtyProcess pty;
    QSignalSpy output(&pty, &PtyProcess::dataReceived);
    QSignalSpy finished(&pty, &PtyProcess::finished);
    QVERIFY(pty.start(spec, 80, 24));
    const pid_t oldPid = static_cast<pid_t>(pty.processId());
    QVERIFY(oldPid > 0);
    QTRY_VERIFY(!output.isEmpty());
    QElapsedTimer elapsed;
    elapsed.start();
    pty.stop();
    QVERIFY2(elapsed.elapsed() < 200, "stop blocked the GUI during the SIGHUP grace period");

    spec.program = QStringLiteral("/bin/cat");
    spec.args.clear();
    QVERIFY(pty.start(spec, 80, 24));
    QTRY_VERIFY_WITH_TIMEOUT(::kill(oldPid, 0) < 0 && errno == ESRCH, 3000);
    QVERIFY(pty.isRunning());
    QCOMPARE(finished.count(), 0);
    pty.stop();
}

void TestPtyProcess::largeOutputBeforeExit()
{
    LaunchSpec spec;
    spec.program = QStringLiteral("/bin/sh");
    spec.args = QStringList{QStringLiteral("-c"),
        QStringLiteral("dd if=/dev/zero bs=1024 count=128 2>/dev/null && printf tail")};
    PtyProcess pty;
    QByteArray output;
    int largest = 0;
    connect(&pty, &PtyProcess::dataReceived, this, [&](const QByteArray &chunk) {
        output.append(chunk);
        largest = qMax(largest, int(chunk.size()));
    });
    QSignalSpy finished(&pty, &PtyProcess::finished);
    QVERIFY(pty.start(spec, 80, 24));
    QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
    QCOMPARE(output, QByteArray(128 * 1024, '\0') + "tail");
    QVERIFY(largest <= 16384);
}

void TestPtyProcess::foregroundJobDetection()
{
    LaunchSpec spec;
    spec.program = QStringLiteral("/bin/sh");
    PtyProcess pty;
    QSignalSpy dataSpy(&pty, &PtyProcess::dataReceived);
    QVERIFY(pty.start(spec, 80, 24));
    QTRY_VERIFY_WITH_TIMEOUT(!dataSpy.isEmpty(), 3000);
    QVERIFY(!pty.hasForegroundJob());

    pty.write(QByteArrayLiteral("sleep 30\n"));
    QTRY_VERIFY_WITH_TIMEOUT(pty.hasForegroundJob(), 3000);

    pty.write(QByteArrayLiteral("\x03"));
    QTRY_VERIFY_WITH_TIMEOUT(!pty.hasForegroundJob(), 3000);
    pty.stop();
}

void TestPtyProcess::oversizedWritePreservesQueuedInput()
{
    LaunchSpec spec;
    spec.program = QStringLiteral("/bin/sh");
    spec.args = QStringList{
        QStringLiteral("-c"),
        // Canonical mode may discard an overlong line instead of blocking.
        QStringLiteral("stty raw -echo; printf 'ready\\n'; sleep 10")};
    PtyProcess pty;
    QSignalSpy dataSpy(&pty, &PtyProcess::dataReceived);
    QSignalSpy rejectedSpy(&pty, &PtyProcess::writeRejected);
    QVERIFY(pty.start(spec, 80, 24));

    auto output = [&dataSpy]() {
        QByteArray bytes;
        for (const QList<QVariant> &args : dataSpy)
            bytes.append(args.at(0).toByteArray());
        return bytes;
    };
    QTRY_VERIFY_WITH_TIMEOUT(output().contains("ready"), 3000);

    QVERIFY(pty.write(QByteArray(5 * 1024 * 1024, 'a')));
    QTest::qWait(50);
    const qint64 pending = pty.pendingWriteBytes();
    QCOMPARE(rejectedSpy.count(), 0);
    QVERIFY(pending > 0);

    const int rejectedSize =
        static_cast<int>(8 * 1024 * 1024 - pending + 1);
    QVERIFY(!pty.write(QByteArray(rejectedSize, 'b')));
    QCOMPARE(rejectedSpy.count(), 1);
    QCOMPARE(pty.pendingWriteBytes(), pending);
    pty.stop();
}

QTEST_GUILESS_MAIN(TestPtyProcess)
#include "test_ptyprocess.moc"
