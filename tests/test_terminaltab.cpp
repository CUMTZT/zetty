#include "core/Models.h"
#include "ui/TerminalView.h"

#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

using namespace zerminal;

class TestTerminalTab : public QObject {
    Q_OBJECT

private slots:
    void tabReachesShell();
    void rightClickPastesClipboard();
    void copyOnSelectByDefault();
};

static QString screenText(TerminalView &view)
{
    view.selectAll();
    view.copySelection();
    return QApplication::clipboard()->text();
}

void TestTerminalTab::tabReachesShell()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString fileName = QStringLiteral("zerminal-tab-probe.txt");
    QFile file(QDir(dir.path()).filePath(fileName));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("probe");
    file.close();

    LaunchSpec spec;
    spec.program = QStringLiteral("/bin/bash");
    spec.args = QStringList{QStringLiteral("--noprofile"), QStringLiteral("--norc"),
                            QStringLiteral("-i")};
    spec.workingDirectory = dir.path();
    spec.displayName = QStringLiteral("bash");
    spec.isLocal = true;

    TerminalView view;
    view.resize(800, 400);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QVERIFY(view.startSession(spec));
    QTRY_VERIFY(!screenText(view).trimmed().isEmpty());

    view.setFocus();
    QTest::keyClicks(&view, QStringLiteral("cat zerminal-tab-pro"));
    QTest::keyClick(&view, Qt::Key_Tab);
    QTRY_VERIFY(screenText(view).contains(fileName));
    view.stopSession();
}

void TestTerminalTab::rightClickPastesClipboard()
{
    LaunchSpec spec;
    spec.program = QStringLiteral("/bin/bash");
    spec.args = QStringList{QStringLiteral("--noprofile"), QStringLiteral("--norc"),
                            QStringLiteral("-i")};
    spec.displayName = QStringLiteral("bash");
    spec.isLocal = true;

    TerminalView view;
    view.resize(800, 400);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QVERIFY(view.startSession(spec));
    QTRY_VERIFY(!screenText(view).trimmed().isEmpty());
    view.setFocus();

    const QString pasted = QStringLiteral("echo rightclick-ok");
    QApplication::clipboard()->setText(pasted);
    QTimer guard;
    guard.setSingleShot(true);
    QObject::connect(&guard, &QTimer::timeout, []() {
        if (QWidget *popup = QApplication::activePopupWidget())
            popup->close();
    });
    guard.start(1500);

    const QPoint local(80, 80);
    QContextMenuEvent event(QContextMenuEvent::Mouse, local, view.mapToGlobal(local));
    QApplication::sendEvent(&view, &event);
    guard.stop();
    QVERIFY(event.isAccepted());
    QTRY_VERIFY(screenText(view).contains(pasted));
    view.stopSession();
}

void TestTerminalTab::copyOnSelectByDefault()
{
    LaunchSpec spec;
    spec.program = QStringLiteral("/bin/sh");
    spec.args = QStringList{QStringLiteral("-c"),
                            QStringLiteral("printf 'copyprobe\\n'; read line")};
    spec.displayName = QStringLiteral("copy probe");
    spec.isLocal = true;

    TerminalView view;
    view.resize(800, 400);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QVERIFY(view.startSession(spec));
    QTRY_VERIFY(screenText(view).contains(QStringLiteral("copyprobe")));

    QApplication::clipboard()->clear();
    QTest::mouseDClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(25, 25));
    QTest::qWait(50);
    QVERIFY(!QApplication::clipboard()->text().contains(QStringLiteral("copyprobe")));

    QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(25, 25));
    QTRY_VERIFY(QApplication::clipboard()->text().contains(QStringLiteral("copyprobe")));
    view.stopSession();
}

QTEST_MAIN(TestTerminalTab)
#include "test_terminaltab.moc"
