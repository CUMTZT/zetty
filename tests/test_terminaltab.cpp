#include "TestShell.h"
#include "core/Models.h"
#include "ui/Pane.h"
#include "ui/TerminalFont.h"
#include "ui/TerminalFontSet.h"
#include "ui/TerminalPalette.h"
#include "ui/TerminalRenderer.h"
#include "ui/TerminalSearchBar.h"
#include "ui/TerminalView.h"
#include "ui/TerminalViewInternal.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollBar>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QTimer>
#include <QWheelEvent>
#include <QtTest>

using namespace zerminal;

class TestTerminalTab : public QObject {
    Q_OBJECT

private slots:
    void tabReachesShell();
    void rightClickOpensMenuAndPastes();
    void contextMenuOpensSftpForRemoteSessions();
    void contextMenuOpensLocalDirectoryInFileManager();
    void promptDirectoryFallback();
    void largePasteIsRejected();
#ifdef Q_OS_UNIX
    void queuedPasteDrainsAfterBackpressure();
#endif
    void selectionCopiesViaContextMenuByDefault();
    void selectionSurvivesWheelScroll();
    void selectionSurvivesStreamingOutput();
    void selectionClearsOnAlternateScreen();
    void searchBarSignals();
    void paneOpensSearchBar();
    void searchFindsOutputAndNavigates();
    void searchLargeScrollbackScansInBackground();
    void hoverAndClickActivatesUrl();
    void osc8HyperlinkClick();
    void osc52ClipboardRequiresSetting();
    void rendererCacheInvalidatesRowsAndOverlays();
    void cjkFontMetrics();
    void terminalFontSetConfiguration();
    void terminalPaletteResolution();
};

static QString screenText(TerminalView &view)
{
    view.selectAll();
    view.copySelection();
    return QApplication::clipboard()->text();
}

static void stopTestSession(TerminalView &view)
{
    view.stopSession();
#ifdef Q_OS_WIN
    // ConPTY shutdown runs off the UI thread. Wait before deleting the
    // temporary directory that may still be the shell's working directory.
    QVERIFY(QThreadPool::globalInstance()->waitForDone(5000));
#endif
}

static void configureInteractiveShell(LaunchSpec &spec)
{
#ifdef Q_OS_WIN
    spec.program = testShell();
    spec.args = QStringList{QStringLiteral("/d")};
#else
    spec.program = QStringLiteral("/bin/bash");
    spec.args = QStringList{QStringLiteral("--noprofile"), QStringLiteral("--norc"),
                            QStringLiteral("-i")};
#endif
}

#ifdef Q_OS_WIN
static void configureProbe(LaunchSpec &spec, const QString &script, const QString &dir = {})
{
    spec.program = QStandardPaths::findExecutable(QStringLiteral("powershell.exe"));
    spec.args = QStringList{QStringLiteral("-NoProfile"), QStringLiteral("-NonInteractive"),
                            QStringLiteral("-Command"), script + QStringLiteral("; Start-Sleep 30")};
    spec.workingDirectory = dir;
}
#endif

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
    configureInteractiveShell(spec);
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
    QTRY_VERIFY2(screenText(view).contains(fileName), qPrintable(screenText(view)));
    stopTestSession(view);
}

void TestTerminalTab::rightClickOpensMenuAndPastes()
{
    LaunchSpec spec;
    configureInteractiveShell(spec);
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
    bool triggered = false;
    QTimer popupTimer;
    popupTimer.setInterval(10);
    int attempts = 0;
    QObject::connect(&popupTimer, &QTimer::timeout, &view, [&]() {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu) {
            if (++attempts > 200)
                popupTimer.stop();
            return;
        }
        popupTimer.stop();
        for (QAction *action : menu->actions()) {
            if (action->text() == QStringLiteral("粘贴")) {
                if (action->isEnabled()) {
                    triggered = true;
                    menu->setActiveAction(action);
                    QTest::keyClick(menu, Qt::Key_Return);
                    return;
                }
                break;
            }
        }
        menu->close();
    });
    popupTimer.start();

    const QPoint local(80, 80);
    QContextMenuEvent event(QContextMenuEvent::Mouse, local, view.mapToGlobal(local));
    QApplication::sendEvent(&view, &event);
    popupTimer.stop();
    QVERIFY(triggered);
    QTRY_VERIFY(screenText(view).contains(pasted));
    stopTestSession(view);
}

void TestTerminalTab::largePasteIsRejected()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString ready = dir.filePath(QStringLiteral("ready"));
    const QString received = dir.filePath(QStringLiteral("received"));
    LaunchSpec spec;
#ifdef Q_OS_WIN
    configureProbe(spec, QStringLiteral(
        "$f=[IO.File]::Create('received'); "
        "New-Item ready -ItemType File | Out-Null; "
        "$f.WriteByte([Console]::ReadKey($true).KeyChar); "
        "$f.Flush()"), dir.path());
#else
    const QString script = QStringLiteral(
        "stty -echo; printf ready > '%1'; head -c 10 > '%2'; sleep 30")
        .arg(ready, received);

    spec.program = QStringLiteral("/bin/sh");
    spec.args = QStringList{QStringLiteral("-c"), script};
#endif
    spec.displayName = QStringLiteral("paste probe");
    spec.isLocal = true;

    TerminalView view;
    view.resize(800, 400);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QVERIFY(view.startSession(spec));
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(ready), 10000);
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(received), 10000);

    QSignalSpy rejected(&view, &TerminalView::inputRejected);
    QApplication::clipboard()->setText(QString(4 * 1024 * 1024 + 1, QLatin1Char('a')));
    view.pasteClipboard();
    QTRY_COMPARE_WITH_TIMEOUT(rejected.count(), 1, 5000);
    QVERIFY(rejected.first().at(0).toString().contains(QStringLiteral("4 MiB")));
    QTest::qWait(100);
    QCOMPARE(QFileInfo(received).size(), qint64(0));

    QApplication::clipboard()->clear();
    stopTestSession(view);
}

#ifdef Q_OS_UNIX
void TestTerminalTab::queuedPasteDrainsAfterBackpressure()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString ready = dir.filePath(QStringLiteral("ready"));
    const QString received = dir.filePath(QStringLiteral("received"));
    const qint64 expected = 4 * 4 * 1024 * 1024;
    const QString script = QStringLiteral(
        "stty raw -echo; printf ready > '%1'; sleep 5; head -c %3 > '%2'; sleep 10")
        .arg(ready, received).arg(expected);

    LaunchSpec spec;
    spec.program = QStringLiteral("/bin/sh");
    spec.args = QStringList{QStringLiteral("-c"), script};
    spec.displayName = QStringLiteral("input queue probe");
    spec.isLocal = true;

    TerminalView view;
    view.resize(800, 400);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QVERIFY(view.startSession(spec));
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(ready), 10000);

    QSignalSpy rejected(&view, &TerminalView::inputRejected);
    QApplication::clipboard()->setText(QString(4 * 1024 * 1024, QLatin1Char('a')));
    for (int i = 0; i < 5; ++i)
        view.pasteClipboard();
    QCOMPARE(rejected.count(), 1);
    QVERIFY(rejected.first().at(0).toString().contains(QStringLiteral("积压较多")));

    // Keep the event dispatcher running while the PTY repeatedly becomes
    // writable. QTest's polling sleeps can stall QSocketNotifier on WSL.
    QEventLoop drain;
    QTimer checkSize;
    connect(&checkSize, &QTimer::timeout, &drain, [&] {
        if (QFileInfo(received).size() == expected)
            drain.quit();
    });
    checkSize.start(50);
    QTimer::singleShot(20000, &drain, &QEventLoop::quit);
    drain.exec();
    QCOMPARE(QFileInfo(received).size(), expected);
    QFile file(received);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray data = file.readAll();
    QCOMPARE(static_cast<qint64>(data.size()), expected);
    QCOMPARE(data.count('a'), static_cast<int>(expected));

    QApplication::clipboard()->clear();
    view.stopSession();
}
#endif

void TestTerminalTab::selectionCopiesViaContextMenuByDefault()
{
    LaunchSpec spec;
#ifdef Q_OS_WIN
    configureProbe(spec, QStringLiteral(
        "[Console]::WriteLine('copyprobe')"));
#else
    spec.program = QStringLiteral("/bin/sh");
    spec.args = QStringList{QStringLiteral("-c"),
                            QStringLiteral("printf 'copyprobe\\n'; read line")};
#endif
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
    QTest::qWait(50);
    QVERIFY(!QApplication::clipboard()->text().contains(QStringLiteral("copyprobe")));

    // Re-select and copy through the right-click context menu.
    QTest::mouseDClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(25, 25));
    QTest::qWait(50);
    bool copied = false;
    QTimer popupTimer;
    popupTimer.setInterval(10);
    int attempts = 0;
    QObject::connect(&popupTimer, &QTimer::timeout, &view, [&]() {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu) {
            if (++attempts > 200)
                popupTimer.stop();
            return;
        }
        popupTimer.stop();
        for (QAction *action : menu->actions()) {
            if (action->text() == QStringLiteral("复制")) {
                if (action->isEnabled()) {
                    copied = true;
                    menu->setActiveAction(action);
                    QTest::keyClick(menu, Qt::Key_Return);
                    return;
                }
                break;
            }
        }
        menu->close();
    });
    popupTimer.start();
    const QPoint local(25, 25);
    QContextMenuEvent event(QContextMenuEvent::Mouse, local, view.mapToGlobal(local));
    QApplication::sendEvent(&view, &event);
    popupTimer.stop();
    QVERIFY(copied);
    QTRY_VERIFY(QApplication::clipboard()->text().contains(QStringLiteral("copyprobe")));
    stopTestSession(view);
}

void TestTerminalTab::selectionSurvivesWheelScroll()
{
    LaunchSpec spec;
#ifdef Q_OS_WIN
    configureProbe(spec, QStringLiteral(
        "1..200 | ForEach-Object { [Console]::WriteLine('row'+$_) }"));
#else
    spec.program = QStringLiteral("/bin/sh");
    spec.args = QStringList{
        QStringLiteral("-c"),
        QStringLiteral("i=0; while [ $i -lt 200 ]; do i=$((i+1)); "
                       "printf '%03d\\n' $i; done; sleep 30")};
#endif
    spec.displayName = QStringLiteral("scroll probe");
    spec.isLocal = true;

    TerminalView view;
    view.resize(800, 400);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QVERIFY(view.startSession(spec));
    QTRY_VERIFY_WITH_TIMEOUT(screenText(view).contains(QStringLiteral("200")), 10000);
    QTest::qWait(50);

    const QString selected = screenText(view);
    QVERIFY(!selected.trimmed().isEmpty());
    QScrollBar *bar = view.findChild<QScrollBar *>();
    QVERIFY(bar);
    const int scrollValue = bar->value();
    QVERIFY(scrollValue > 0);

    const QPointF local(view.width() / 2.0, view.height() / 2.0);
    QWheelEvent wheel(local, QPointF(view.mapToGlobal(local.toPoint())), QPoint(),
                      QPoint(0, 120), Qt::NoButton, Qt::NoModifier,
                      Qt::ScrollUpdate, false);
    QApplication::sendEvent(&view, &wheel);
    QTRY_VERIFY(bar->value() < scrollValue);

    QApplication::clipboard()->clear();
    view.copySelection();
    QCOMPARE(QApplication::clipboard()->text(), selected);
    stopTestSession(view);
}

void TestTerminalTab::selectionSurvivesStreamingOutput()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString ready = dir.filePath(QStringLiteral("ready"));
    const QString trigger = dir.filePath(QStringLiteral("trigger"));
    const QString done = dir.filePath(QStringLiteral("done"));
    // QString::arg also interprets printf's %02d as a positional placeholder.
    LaunchSpec spec;
#ifdef Q_OS_WIN
    configureProbe(spec, QStringLiteral(
        "1..40 | ForEach-Object { [Console]::WriteLine('row'+$_) }; "
        "Start-Sleep -Milliseconds 200; "
        "New-Item ready -ItemType File | Out-Null; "
        "while (!(Test-Path trigger)) {Start-Sleep -Milliseconds 20}; "
        "41..43 | ForEach-Object { [Console]::WriteLine('row'+$_) }; "
        "Start-Sleep -Milliseconds 200; "
        "New-Item done -ItemType File | Out-Null"), dir.path());
#else
    const QString script = QStringLiteral(
        "i=1; while [ $i -le 40 ]; do printf 'row%d\\n' $i; i=$((i+1)); done; "
        "sleep 0.2; printf ready > '%1'; "
        "while [ ! -f '%2' ]; do sleep 0.02; done; "
        "i=41; while [ $i -le 43 ]; do printf 'row%d\\n' $i; i=$((i+1)); done; "
        "sleep 0.2; printf done > '%3'; sleep 30")
        .arg(ready, trigger, done);

    spec.program = QStringLiteral("/bin/sh");
    spec.args = QStringList{QStringLiteral("-c"), script};
#endif
    spec.displayName = QStringLiteral("stream probe");
    spec.isLocal = true;

    TerminalView view;
    view.resize(800, 400);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    TerminalSettings settings;
    settings.scrollbackLines = 10;
    view.applyTerminalSettings(settings);
    QVERIFY(view.startSession(spec));
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(ready), 10000);

    QScrollBar *bar = view.findChild<QScrollBar *>();
    QVERIFY(bar);
    QTRY_COMPARE_WITH_TIMEOUT(bar->maximum(), 10, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(bar->value(), 10, 5000);
    QTest::qWait(100);
    bar->setValue(bar->maximum() - 3);
    QCOMPARE(bar->value(), 7);
    QTest::qWait(50);

    QApplication::clipboard()->clear();
    QTest::mouseDClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(25, 25));
    view.copySelection();
    const QString selected = QApplication::clipboard()->text();
    QVERIFY(selected.startsWith(QStringLiteral("row")));

    QFile triggerFile(trigger);
    QVERIFY(triggerFile.open(QIODevice::WriteOnly));
    triggerFile.write("go");
    triggerFile.close();

    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(done), 10000);
    QTRY_COMPARE_WITH_TIMEOUT(bar->value(), 4, 5000);
    QApplication::clipboard()->clear();
    view.copySelection();
    QCOMPARE(QApplication::clipboard()->text(), selected);
    // QTest's double-click helper can leave its simulated LeftButton state
    // pressed; deliver one complete click so later tests start with no buttons.
    QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(25, 25));
    stopTestSession(view);
}

void TestTerminalTab::selectionClearsOnAlternateScreen()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString ready = dir.filePath(QStringLiteral("ready"));
    const QString trigger = dir.filePath(QStringLiteral("trigger"));
    const QString altReady = dir.filePath(QStringLiteral("alt-ready"));
    LaunchSpec spec;
#ifdef Q_OS_WIN
    configureProbe(spec, QStringLiteral(
        "1..40 | ForEach-Object { [Console]::WriteLine('row'+$_) }; "
        "Start-Sleep -Milliseconds 200; "
        "New-Item ready -ItemType File | Out-Null; "
        "while (!(Test-Path trigger)) {Start-Sleep -Milliseconds 20}; "
        "[Console]::Write([char]27+'[?1049h'); "
        "Start-Sleep -Milliseconds 200; "
        "New-Item alt-ready -ItemType File | Out-Null"), dir.path());
#else
    const QString script = QStringLiteral(
        "i=1; while [ $i -le 40 ]; do printf 'row%d\\n' $i; i=$((i+1)); done; "
        "sleep 0.2; printf ready > '%1'; "
        "while [ ! -f '%2' ]; do sleep 0.02; done; "
        "printf '\\033[?1049h'; sleep 0.2; printf alt > '%3'; sleep 30")
        .arg(ready, trigger, altReady);

    spec.program = QStringLiteral("/bin/sh");
    spec.args = QStringList{QStringLiteral("-c"), script};
#endif
    spec.displayName = QStringLiteral("alternate screen probe");
    spec.isLocal = true;

    TerminalView view;
    view.resize(800, 400);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    TerminalSettings settings;
    settings.scrollbackLines = 10;
    view.applyTerminalSettings(settings);
    QVERIFY(view.startSession(spec));
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(ready), 10000);

    QScrollBar *bar = view.findChild<QScrollBar *>();
    QVERIFY(bar);
    QTRY_COMPARE_WITH_TIMEOUT(bar->maximum(), 10, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(bar->value(), 10, 5000);
    QTest::qWait(100);

    QApplication::clipboard()->clear();
    QTest::mouseDClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(25, 25));
    view.copySelection();
    QVERIFY(QApplication::clipboard()->text().startsWith(QStringLiteral("row")));

    QFile triggerFile(trigger);
    QVERIFY(triggerFile.open(QIODevice::WriteOnly));
    triggerFile.write("go");
    triggerFile.close();
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(altReady), 10000);
    QTRY_VERIFY_WITH_TIMEOUT(!bar->isVisible(), 5000);

    QApplication::clipboard()->clear();
    view.copySelection();
    QVERIFY(QApplication::clipboard()->text().isEmpty());
    QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(25, 25));
    stopTestSession(view);
}

void TestTerminalTab::searchBarSignals()
{
    TerminalSearchBar bar;
    bar.show();
    QVERIFY(QTest::qWaitForWindowExposed(&bar));
    auto *edit = bar.findChild<QLineEdit *>(QStringLiteral("terminalSearchEdit"));
    auto *status = bar.findChild<QLabel *>(QStringLiteral("terminalSearchStatus"));
    auto *caseCheck =
        bar.findChild<QCheckBox *>(QStringLiteral("terminalSearchCaseCheck"));
    auto *regexCheck =
        bar.findChild<QCheckBox *>(QStringLiteral("terminalSearchRegexCheck"));
    QVERIFY(edit && status && caseCheck && regexCheck);
    QSignalSpy changed(&bar, &TerminalSearchBar::searchTextChanged);
    QSignalSpy next(&bar, &TerminalSearchBar::findNextRequested);
    QSignalSpy previous(&bar, &TerminalSearchBar::findPreviousRequested);
    QSignalSpy closed(&bar, &TerminalSearchBar::closeRequested);

    edit->setText(QStringLiteral("abc"));
    QCOMPARE(changed.count(), 1);
    caseCheck->setChecked(true);
    QVERIFY(changed.count() >= 2);
    regexCheck->setChecked(true);
    QVERIFY(changed.count() >= 3);
    QVERIFY(bar.regexMode());
    QTest::keyClick(edit, Qt::Key_Return);
    QCOMPARE(next.count(), 1);
    QTest::keyClick(edit, Qt::Key_Return, Qt::ShiftModifier);
    QCOMPARE(previous.count(), 1);
    QTest::keyClick(edit, Qt::Key_Escape);
    QCOMPARE(closed.count(), 1);

    bar.setSearchStatus(2, 5);
    QCOMPARE(status->text(), QStringLiteral("2/5"));
    bar.setSearchError(QStringLiteral("bad pattern"));
    QCOMPARE(status->text(), QStringLiteral("正则错误"));
    QVERIFY(status->toolTip().contains(QStringLiteral("bad pattern")));
    bar.setSearchError(QString());
    QCOMPARE(status->text(), QStringLiteral("2/5"));
    bar.setSearchStatus(0, 0);
    QCOMPARE(status->text(), QStringLiteral("0/0"));
    bar.close();
}

void TestTerminalTab::paneOpensSearchBar()
{
    Pane pane(SessionRequest::local());
    pane.resize(640, 400);
    pane.show();
    QVERIFY(QTest::qWaitForWindowExposed(&pane));
    pane.openSearch();
    auto *bar = pane.findChild<TerminalSearchBar *>();
    auto *edit = bar ? bar->findChild<QLineEdit *>(QStringLiteral("terminalSearchEdit"))
                     : nullptr;
    QVERIFY(bar && edit);
    QVERIFY(bar->isVisible());
    QTest::keyClick(edit, Qt::Key_Escape);
    QTRY_VERIFY(!bar->isVisible());
    pane.close();
}

void TestTerminalTab::searchFindsOutputAndNavigates()
{
    LaunchSpec spec;
    configureInteractiveShell(spec);
    spec.displayName = QStringLiteral("search probe");
    spec.isLocal = true;

    TerminalView view;
    view.resize(900, 500);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QVERIFY(view.startSession(spec));
    QTRY_VERIFY(!screenText(view).trimmed().isEmpty());
    view.setFocus();
#ifdef Q_OS_WIN
    QTest::keyClicks(&view, QStringLiteral("echo SEARCH_TO^KEN_MARKER SEARCH_TO^KEN_MARKER"));
#else
    QTest::keyClicks(
        &view,
        QStringLiteral("echo SEARCH_$(echo TOKEN)_MARKER SEARCH_$(echo TOKEN)_MARKER"));
#endif
    QTest::keyClick(&view, Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(
        screenText(view).count(QStringLiteral("SEARCH_TOKEN_MARKER")) >= 2, 10000);

    view.setSearchText(QStringLiteral("SEARCH_TOKEN_MARKER"), false);
    const int count = view.searchMatchCount();
    QVERIFY(count >= 2);
    const int initial = view.currentSearchMatchIndex();
    QVERIFY(initial >= 0);
    view.findNextMatch();
    QCOMPARE(view.currentSearchMatchIndex(), (initial + 1) % count);
    view.findPreviousMatch();
    QCOMPARE(view.currentSearchMatchIndex(), initial);

    const int beforeRefresh = view.searchMatchCount();
#ifdef Q_OS_WIN
    QTest::keyClicks(&view, QStringLiteral("echo SEARCH_TO^KEN_MARKER SEARCH_TO^KEN_MARKER"));
#else
    QTest::keyClicks(
        &view,
        QStringLiteral("echo SEARCH_$(echo TOKEN)_MARKER SEARCH_$(echo TOKEN)_MARKER"));
#endif
    QTest::keyClick(&view, Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(view.searchMatchCount() >= beforeRefresh + 2, 10000);

    QSignalSpy searchErrors(&view, &TerminalView::searchErrorChanged);
    view.setSearchText(QStringLiteral("SEARCH_[A-Z]+_MARKER"), false, true);
    QVERIFY(view.searchMatchCount() >= 2);
    view.setSearchText(QStringLiteral("["), false, true);
    QCOMPARE(view.searchMatchCount(), 0);
    QVERIFY(!searchErrors.isEmpty());
    QVERIFY(!searchErrors.last().at(0).toString().isEmpty());

    view.setSearchText(QStringLiteral("search_token_marker"), true);
    QCOMPARE(view.searchMatchCount(), 0);
    view.setSearchText(QStringLiteral("SEARCH_TOKEN_MARKER"), false);
    QVERIFY(view.searchMatchCount() >= 2);
    view.clearSearch();
    QCOMPARE(view.searchMatchCount(), 0);
    QCOMPARE(view.currentSearchMatchIndex(), -1);
    stopTestSession(view);
}

void TestTerminalTab::searchLargeScrollbackScansInBackground()
{
    TerminalView view;
    view.resize(760, 420);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    auto *emulator = view.findChild<TerminalEmulator *>();
    QVERIFY(emulator);
    QByteArray output;
    for (int i = 0; i < 400; ++i)
        output.append("row " + QByteArray::number(i) + " SEARCH_ASYNC_MARKER\r\n");
    emulator->feed(output);

    view.setSearchText(QStringLiteral("SEARCH_ASYNC_MARKER"), false);
    QTRY_VERIFY_WITH_TIMEOUT(view.searchMatchCount() >= 400, 10000);
    QVERIFY(view.currentSearchMatchIndex() >= 0);
    const int initial = view.currentSearchMatchIndex();
    view.findNextMatch();
    QVERIFY(view.currentSearchMatchIndex() != initial || view.searchMatchCount() == 1);

    view.setSearchText(QStringLiteral("row 399 SEARCH_ASYNC_MARKER"), false);
    QTRY_COMPARE_WITH_TIMEOUT(view.searchMatchCount(), 1, 10000);
    view.clearSearch();
    QCOMPARE(view.searchMatchCount(), 0);
}

void TestTerminalTab::hoverAndClickActivatesUrl()
{
    TerminalView view;
    view.resize(600, 300);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    auto *emulator = view.findChild<TerminalEmulator *>();
    QVERIFY(emulator);
    emulator->feed("www.baidu.com");
    QTest::qWait(20);

    QSignalSpy activated(&view, &TerminalView::urlActivated);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(20, 20), Qt::LeftButton,
                      Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&view, &press);
    QMouseEvent drag(QEvent::MouseMove, QPointF(120, 20), Qt::NoButton,
                     Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&view, &drag);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(120, 20), Qt::LeftButton,
                        Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&view, &release);
    QTest::qWait(20);
    QCOMPARE(activated.count(), 0);

    QTest::mouseMove(&view, QPoint(20, 20));
    QTRY_COMPARE(view.cursor().shape(), Qt::PointingHandCursor);
    QTest::mouseMove(&view, QPoint(200, 200));
    QTRY_COMPARE(view.cursor().shape(), Qt::IBeamCursor);

    QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(20, 20));
    QTRY_COMPARE(activated.count(), 1);
    QCOMPARE(activated.first().at(0).toUrl(), QUrl(QStringLiteral("http://www.baidu.com")));

    QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(200, 200));
    QCOMPARE(activated.count(), 1);
}

void TestTerminalTab::osc8HyperlinkClick()
{
    TerminalView view;
    view.resize(600, 300);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    auto *emulator = view.findChild<TerminalEmulator *>();
    QVERIFY(emulator);
    emulator->feed("\x1b]8;;https://example.com/osc8\x07" "docs\x1b]8;;\x07");
    QTest::qWait(20);

    QSignalSpy activated(&view, &TerminalView::urlActivated);
    QTest::mouseMove(&view, QPoint(20, 20));
    QTRY_COMPARE(view.cursor().shape(), Qt::PointingHandCursor);
    QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, QPoint(20, 20));
    QTRY_COMPARE(activated.count(), 1);
    QCOMPARE(activated.first().at(0).toUrl(),
             QUrl(QStringLiteral("https://example.com/osc8")));

    QTest::mouseMove(&view, QPoint(200, 200));
    QTRY_COMPARE(view.cursor().shape(), Qt::IBeamCursor);
}

void TestTerminalTab::osc52ClipboardRequiresSetting()
{
    TerminalView view;
    auto *emulator = view.findChild<TerminalEmulator *>();
    QVERIFY(emulator);
    QClipboard *clipboard = QApplication::clipboard();
    QVERIFY(clipboard);
    clipboard->setText(QStringLiteral("original"));

    const QByteArray encoded = QByteArrayLiteral("remote-clipboard");
    const QByteArray base64 = encoded.toBase64();
    emulator->feed(QByteArrayLiteral("\x1b]52;c;") + base64 + '\x07');
    QCOMPARE(clipboard->text(), QStringLiteral("original"));

    TerminalSettings settings;
    settings.allowOsc52Clipboard = true;
    view.applyTerminalSettings(settings);
    emulator->feed(QByteArrayLiteral("\x1b]52;c;") + base64 + '\x07');
    QCOMPARE(clipboard->text(), QStringLiteral("remote-clipboard"));

    // Queries never expose clipboard contents back to the terminal.
    clipboard->setText(QStringLiteral("secret"));
    emulator->feed(QByteArrayLiteral("\x1b]52;c;?\x07"));
    QCOMPARE(clipboard->text(), QStringLiteral("secret"));

    settings.allowOsc52Clipboard = false;
    view.applyTerminalSettings(settings);
    emulator->feed(QByteArrayLiteral("\x1b]52;c;") + base64 + '\x07');
    QCOMPARE(clipboard->text(), QStringLiteral("secret"));
}

void TestTerminalTab::rendererCacheInvalidatesRowsAndOverlays()
{
    Theme theme;
    theme.light = false;
    theme.terminalBg = QColor(18, 20, 24);
    theme.terminalFg = QColor(232, 236, 240);
    theme.selection = QColor(70, 110, 200);
    theme.accent = QColor(90, 160, 250);
    for (int i = 0; i < 16; ++i)
        theme.terminalPalette[static_cast<size_t>(i)] =
            QColor(20 + i * 12, 40 + (i % 5) * 30, 60 + (i % 7) * 20);

    TerminalFontSet fonts;
    fonts.configure(QStringLiteral("JetBrains Mono"), 12, 1.25);
    TerminalEmulator emu;
    emu.resize(12, 3);
    emu.feed("\x1b[41m   \x1b[0mHi");

    auto render = [&](TerminalRenderCache *cache,
                      const TerminalSelection *selection) {
        QImage image(240, 110, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        TerminalRenderState state;
        state.theme = &theme;
        state.fonts = &fonts;
        state.pooledGlyphs = &emu.glyphPool().pooledGlyphs();
        state.columns = 12;
        state.rows = 3;
        state.selection = selection;
        state.lineForViewportRow =
            [&emu](int row) -> const Row * { return &emu.screenRow(row); };
        state.globalRowForViewportRow = [](int row) { return row; };
        state.viewportRowForGlobalRow = [](int row) { return row; };
        state.cache = cache;
        state.devicePixelRatio = 1.0;
        TerminalRenderer::paint(painter, image.rect(), image.width(), image.height(),
                                state);
        painter.end();
        return image;
    };

    const int sampleX = static_cast<int>(
        terminal_view::kPadLeft + fonts.cellWidth() / 2.0);
    const int sampleY = static_cast<int>(
        terminal_view::kPadTop + fonts.cellHeight() / 2.0);
    TerminalRenderCache cache;
    const QImage uncachedFirst = render(nullptr, nullptr);
    const QImage first = render(&cache, nullptr);
    QCOMPARE(first, uncachedFirst);
    QCOMPARE(first.pixelColor(sampleX, sampleY), theme.terminalPalette[1]);
    const QImage second = render(&cache, nullptr);
    QCOMPARE(second, uncachedFirst);
    QCOMPARE(second.pixelColor(sampleX, sampleY), theme.terminalPalette[1]);

    // Row content changes must replace the cached row bitmap.
    emu.feed("\r\x1b[42m \x1b[0m");
    const QImage updated = render(&cache, nullptr);
    QCOMPARE(updated, render(nullptr, nullptr));
    QCOMPARE(updated.pixelColor(sampleX, sampleY), theme.terminalPalette[2]);

    // Selection overlays are rendered live on top of cached rows.
    TerminalSelection selection;
    selection.setActiveRange(QPoint(0, 0), QPoint(0, 0));
    const QImage cachedSelection = render(&cache, &selection);
    const QImage uncachedSelection = render(nullptr, &selection);
    QCOMPARE(cachedSelection, uncachedSelection);
    QCOMPARE(cachedSelection.pixelColor(sampleX, sampleY),
             uncachedSelection.pixelColor(sampleX, sampleY));
    QVERIFY(cachedSelection.pixelColor(sampleX, sampleY)
            != theme.terminalPalette[2]);

    // Theme palette and background changes invalidate cached colors.
    theme.terminalBg = QColor(238, 238, 240);
    theme.terminalPalette[2] = QColor(30, 190, 70);
    const QImage themed = render(&cache, nullptr);
    QCOMPARE(themed, render(nullptr, nullptr));
    QCOMPARE(themed.pixelColor(sampleX, sampleY), theme.terminalPalette[2]);
    const int emptyX = static_cast<int>(
        terminal_view::kPadLeft + fonts.cellWidth() * 10.0);
    QCOMPARE(themed.pixelColor(emptyX, sampleY), theme.terminalBg);
}

void TestTerminalTab::cjkFontMetrics()
{
    QVERIFY(isCjkGlyph(QStringLiteral("中")));
    QVERIFY(isCjkGlyph(QStringLiteral("あ")));
    QVERIFY(isCjkGlyph(QStringLiteral("한")));
    QVERIFY(isCjkGlyph(QStringLiteral("，")));
    QVERIFY(!isCjkGlyph(QStringLiteral("A")));
    QVERIFY(!isCjkGlyph(QStringLiteral("😀")));
    QVERIFY(!isCjkGlyph(QString()));

    QFont base = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    base.setPixelSize(14);
    base.setStyleStrategy(terminalFontStyleStrategy());
    const int fallback = cjkFallbackPixelSize(base, 14);
    QVERIFY(fallback >= 6);
    QVERIFY(fallback <= 14);
    const qreal inkHeight =
        QFontMetricsF(base).tightBoundingRect(QStringLiteral("中")).height();
    if (inkHeight > 14.0)
        QVERIFY(fallback < 14);
    else
        QCOMPARE(fallback, 14);
}

void TestTerminalTab::terminalFontSetConfiguration()
{
    TerminalFontSet fonts;
    fonts.configure(QStringLiteral("JetBrains Mono"), 14, 1.25);
    QCOMPARE(fonts.baseFont().pixelSize(), 14);
    QVERIFY(fonts.cellWidth() > 1.0);
    QVERIFY(fonts.cellHeight() >= fonts.lineHeight());
    QVERIFY(fonts.baseMetrics().height() > 0.0);

    CellAttributes styled;
    styled.bold = true;
    styled.italic = true;
    QVERIFY(fonts.font(false, styled).bold());
    QVERIFY(fonts.font(false, styled).italic());
    QVERIFY(fonts.metrics(false, styled).horizontalAdvance(QStringLiteral("M")) > 0.0);
    QVERIFY(fonts.font(true, styled).pixelSize() <= fonts.baseFont().pixelSize());

    fonts.configure(QString(), 4, 9.0);
    QCOMPARE(fonts.baseFont().pixelSize(), 8);
    QVERIFY(fonts.cellWidth() > 1.0);
    QVERIFY(fonts.cellHeight() >= fonts.lineHeight());
}

void TestTerminalTab::terminalPaletteResolution()
{
    Theme theme;
    theme.terminalBg = QColor(1, 2, 3);
    theme.terminalFg = QColor(240, 241, 242);
    for (int i = 0; i < 16; ++i)
        theme.terminalPalette[static_cast<size_t>(i)] = QColor(i * 10, i * 5, 100 + i);

    QCOMPARE(terminal_palette::indexedColor(0, theme).rgb(),
             theme.terminalPalette[0].rgb());
    QCOMPARE(terminal_palette::indexedColor(16, theme).rgb(), QColor(0, 0, 0).rgb());
    QCOMPARE(terminal_palette::indexedColor(17, theme).rgb(), QColor(0, 0, 95).rgb());
    QCOMPARE(terminal_palette::indexedColor(232, theme).rgb(), QColor(8, 8, 8).rgb());
    QCOMPARE(terminal_palette::indexedColor(255, theme).rgb(),
             QColor(238, 238, 238).rgb());
    QCOMPARE(terminal_palette::indexedColor(-5, theme).rgb(),
             theme.terminalPalette[0].rgb());
    QCOMPARE(terminal_palette::indexedColor(999, theme).rgb(),
             QColor(238, 238, 238).rgb());

    Cell cell;
    QCOMPARE(terminal_palette::effectiveForeground(cell, theme).rgb(),
             theme.terminalFg.rgb());
    QCOMPARE(terminal_palette::effectiveBackground(cell, theme).rgb(),
             theme.terminalBg.rgb());

    cell.fg = TermColor::rgb(10, 20, 30);
    cell.bg = TermColor::indexed(1);
    QCOMPARE(terminal_palette::effectiveForeground(cell, theme).rgb(),
             QColor(10, 20, 30).rgb());
    QCOMPARE(terminal_palette::effectiveBackground(cell, theme).rgb(),
             theme.terminalPalette[1].rgb());

    cell.fg = TermColor::indexed(1);
    cell.bg = TermColor::rgb(100, 101, 102);
    cell.attrs.reverse = true;
    QCOMPARE(terminal_palette::effectiveForeground(cell, theme).rgb(),
             QColor(100, 101, 102).rgb());
    QCOMPARE(terminal_palette::effectiveBackground(cell, theme).rgb(),
             theme.terminalPalette[1].rgb());

    cell.attrs.reverse = false;
    cell.attrs.bold = true;
    QCOMPARE(terminal_palette::effectiveForeground(cell, theme).rgb(),
             theme.terminalPalette[9].rgb());

    cell.bg = TermColor::defaultColor();
    cell.fg = TermColor::defaultColor();
    cell.attrs = CellAttributes{};
    cell.attrs.dim = true;
    const QColor dimmed = terminal_palette::effectiveForeground(cell, theme);
    QVERIFY(dimmed.redF() < theme.terminalFg.redF());
    QVERIFY(dimmed.redF() > theme.terminalBg.redF());
}

void TestTerminalTab::contextMenuOpensSftpForRemoteSessions()
{
    auto openMenuAndCheck = [](TerminalView *view, bool clickIfEnabled,
                               bool *sawAction, bool *actionEnabled) {
        *sawAction = false;
        *actionEnabled = false;
        QTimer popupTimer;
        popupTimer.setInterval(10);
        int attempts = 0;
        QObject::connect(&popupTimer, &QTimer::timeout, view, [&]() {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu) {
                if (++attempts > 200)
                    popupTimer.stop();
                return;
            }
            popupTimer.stop();
            for (QAction *action : menu->actions()) {
                if (action->text() == QStringLiteral("在 SFTP 中打开")) {
                    *sawAction = true;
                    *actionEnabled = action->isEnabled();
                    if (clickIfEnabled && action->isEnabled()) {
                        menu->setActiveAction(action);
                        QTest::keyClick(menu, Qt::Key_Return);
                        return;
                    }
                    break;
                }
            }
            menu->close();
        });
        popupTimer.start();
        const QPoint local(40, 40);
        QContextMenuEvent event(QContextMenuEvent::Mouse, local,
                                view->mapToGlobal(local));
        QApplication::sendEvent(view, &event);
        popupTimer.stop();
    };

    bool sawAction = false;
    bool actionEnabled = false;

    TerminalView localView;
    localView.resize(600, 300);
    localView.show();
    QVERIFY(QTest::qWaitForWindowExposed(&localView));
    LaunchSpec localSpec;
    localSpec.isLocal = true;
    localSpec.request = SessionRequest::local();
    localView.showDisconnected(localSpec, QStringLiteral("disconnected"));
    openMenuAndCheck(&localView, false, &sawAction, &actionEnabled);
    QVERIFY(!sawAction);

    Pane remotePane(SessionRequest::ssh(QStringLiteral("p1")));
    remotePane.resize(600, 300);
    remotePane.show();
    QVERIFY(QTest::qWaitForWindowExposed(&remotePane));
    LaunchSpec noSnapshotSpec;
    noSnapshotSpec.isLocal = false;
    noSnapshotSpec.hasSshSnapshot = false;
    noSnapshotSpec.displayName = QStringLiteral("remote");
    noSnapshotSpec.request = SessionRequest::ssh(QStringLiteral("p1"));
    remotePane.showDisconnected(noSnapshotSpec, QStringLiteral("disconnected"));
    openMenuAndCheck(remotePane.view(), false, &sawAction, &actionEnabled);
    QVERIFY(sawAction);
    QVERIFY(!actionEnabled);

    LaunchSpec remoteSpec = noSnapshotSpec;
    remoteSpec.hasSshSnapshot = true;
    remotePane.showDisconnected(remoteSpec, QStringLiteral("disconnected"));
    QSignalSpy paneSftp(&remotePane, &Pane::sftpRequested);
    openMenuAndCheck(remotePane.view(), true, &sawAction, &actionEnabled);
    QVERIFY(sawAction);
    QVERIFY(actionEnabled);
    QCOMPARE(paneSftp.count(), 1);
}

void TestTerminalTab::contextMenuOpensLocalDirectoryInFileManager()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString expected = QDir::cleanPath(dir.path());

    LaunchSpec spec;
    spec.isLocal = true;
    spec.request = SessionRequest::local();
#ifdef Q_OS_WIN
    spec.program = testShell();
    spec.args = QStringList{QStringLiteral("/d")};
#else
    spec.program = QStringLiteral("/bin/sh");
    spec.args = QStringList{QStringLiteral("-c"), QStringLiteral("sleep 5")};
#endif
    spec.workingDirectory = expected;
    spec.displayName = QStringLiteral("local directory probe");

    TerminalView view;
    view.resize(600, 300);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QVERIFY(view.startSession(spec));
    QTRY_COMPARE(view.localWorkingDirectory(), expected);

    QSignalSpy requested(&view, &TerminalView::openLocalDirectoryRequested);
    bool sawAction = false;
    bool actionEnabled = false;
    bool clicked = false;
    QTimer popupTimer;
    popupTimer.setInterval(10);
    int attempts = 0;
    QObject::connect(&popupTimer, &QTimer::timeout, &view, [&]() {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu) {
            if (++attempts > 200)
                popupTimer.stop();
            return;
        }
        popupTimer.stop();
        for (QAction *action : menu->actions()) {
            if (action->text() == QStringLiteral("在文件管理器中打开")) {
                sawAction = true;
                actionEnabled = action->isEnabled();
                if (actionEnabled) {
                    clicked = true;
                    menu->setActiveAction(action);
                    QTest::keyClick(menu, Qt::Key_Return);
                    return;
                }
                break;
            }
        }
        menu->close();
    });
    popupTimer.start();
    const QPoint local(80, 80);
    QContextMenuEvent event(QContextMenuEvent::Mouse, local,
                            view.mapToGlobal(local));
    QApplication::sendEvent(&view, &event);
    popupTimer.stop();

    QVERIFY(sawAction);
    QVERIFY(actionEnabled);
    QVERIFY(clicked);
    QCOMPARE(requested.count(), 1);
    QCOMPARE(requested.takeFirst().at(0).toString(), expected);
    view.stopSession();
}

void TestTerminalTab::promptDirectoryFallback()
{
    auto startPromptView = [](TerminalView &view, const QByteArray &output) {
        LaunchSpec spec;
#ifdef Q_OS_WIN
        spec.program = testShellFixture();
        spec.args = QStringList{QStringLiteral("--prompt"), QString::fromLatin1(output.toBase64())};
#else
        spec.program = QStringLiteral("/bin/sh");
        spec.args = QStringList{QStringLiteral("-c"), QStringLiteral("printf '%s' \"$1\"; sleep 5"),
                                QStringLiteral("sh"), QString::fromUtf8(output)};
#endif
        spec.displayName = QStringLiteral("prompt probe");
        spec.isLocal = true;

        view.resize(800, 300);
        view.show();
        if (!QTest::qWaitForWindowExposed(&view))
            return false;
        return view.startSession(spec);
    };

    {
        TerminalView view;
        QVERIFY(startPromptView(
            view, "root@iZ2zehe345vk6riserk6ybZ:/root/go/pkg# "));
        QTRY_COMPARE(view.promptDirectory(), QStringLiteral("/root/go/pkg"));
        view.stopSession();
    }
    {
        TerminalView view;
        QVERIFY(startPromptView(
            view, "\033[01;32m[root@centos ~/my dir]\033[00m# ls"));
        QTRY_COMPARE(view.promptDirectory(), QStringLiteral("~/my dir"));
        view.stopSession();
    }
    {
        TerminalView view;
        QVERIFY(startPromptView(view, "(venv) user@host:/opt/app$ "));
        QTRY_COMPARE(view.promptDirectory(), QStringLiteral("/opt/app"));
        view.stopSession();
    }
    {
        TerminalView view;
        QVERIFY(startPromptView(view, "user@host:/etc/nginx\n$ "));
        QTRY_COMPARE(view.promptDirectory(), QStringLiteral("/etc/nginx"));
        view.stopSession();
    }
    {
        TerminalView view;
        QVERIFY(startPromptView(view, "\033[?1049hroot@host:/var/log# "));
        QTRY_VERIFY(view.isAlternateScreen());
        QTRY_VERIFY(screenText(view).contains(QStringLiteral("/var/log#")));
        QCOMPARE(view.promptDirectory(), QString());
        view.stopSession();
    }
    {
        TerminalView view;
        QVERIFY(startPromptView(
            view, "error: scp user@host:/var/log failed\n"));
        QTRY_VERIFY(screenText(view).contains(QStringLiteral("failed")));
        QCOMPARE(view.promptDirectory(), QString());
        view.stopSession();
    }
}

QTEST_MAIN(TestTerminalTab)
#include "test_terminaltab.moc"
