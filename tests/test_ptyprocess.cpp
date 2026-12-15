#include "core/PtyProcess.h"

#include <QElapsedTimer>
#include <QSignalSpy>
#include <QtTest>

using namespace zerminal;

class TestPtyProcess : public QObject {
    Q_OBJECT

private slots:
    void runsCommandAndReportsExit();
    void reportsNonZeroExit();
    void initialPtySize();
    void interactiveRoundTrip();
    void stopTerminatesChild();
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

QTEST_GUILESS_MAIN(TestPtyProcess)
#include "test_ptyprocess.moc"
