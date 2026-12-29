#include "TestShell.h"
#include "core/TerminalEmulator.h"
#include "ui/IconButton.h"
#include "ui/MainWindow.h"
#include "ui/TitleBar.h"
#include "ui/ZTabBar.h"

#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QDialog>
#include <QImage>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QPalette>
#include <QSignalSpy>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

using namespace zerminal;

class TestTabMenu : public QObject {
    Q_OBJECT

private slots:
    void contextMenuRequestsTab();
    void menuClosesTabRanges();
    void tabWidthsAreUniform();
    void tabDragRequestsMove();
    void tabDragAutoScrolls();
    void tabDragReflowMovesNeighbors();
    void mainWindowReordersTabs();
    void backgroundBellMarksTab();
    void renameTabFromMenu();
    void renameTabShortcut();
    void restoresCustomTabTitle();
    void duplicateTabCopiesLayout();
    void reopenLastClosedTab();
};

static IconButton *tabAddButton(MainWindow &window)
{
    auto *titleBar = window.findChild<TitleBar *>();
    if (!titleBar)
        return nullptr;
    for (IconButton *button : titleBar->findChildren<IconButton *>()) {
        if (button->iconType() == IconType::Plus)
            return button;
    }
    return nullptr;
}

static IconButton *paneButton(Pane *pane, IconType type)
{
    if (!pane)
        return nullptr;
    for (IconButton *button : pane->findChildren<IconButton *>()) {
        if (button->iconType() == type)
            return button;
    }
    return nullptr;
}

static bool triggerTabMenuAction(ZTabBar *bar, int index, const QString &label)
{
    bool triggered = false;
    QTimer guard;
    guard.setSingleShot(true);
    QObject::connect(&guard, &QTimer::timeout, []() {
        if (QWidget *popup = QApplication::activePopupWidget())
            popup->close();
    });
    guard.start(500);

    QTimer::singleShot(0, [label, &triggered]() {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu)
            return;
        for (QAction *action : menu->actions()) {
            if (action->text() != label)
                continue;
            if (action->isEnabled()) {
                triggered = true;
                menu->close();
                action->trigger();
            } else {
                menu->close();
            }
            return;
        }
        menu->close();
    });

    bar->tabContextMenuRequested(index, QPoint(120, 80));
    guard.stop();
    return triggered;
}

void TestTabMenu::contextMenuRequestsTab()
{
    ZTabBar bar;
    bar.resize(600, 38);
    TabInfo info;
    info.title = QStringLiteral("tab");
    QVector<TabInfo> tabs;
    for (int i = 0; i < 3; ++i)
        tabs.append(info);
    bar.setTabs(tabs, 0);

    QSignalSpy spy(&bar, &ZTabBar::tabContextMenuRequested);
    const QPoint pos(140, 19);
    QContextMenuEvent event(QContextMenuEvent::Mouse, pos, bar.mapToGlobal(pos));
    QApplication::sendEvent(&bar, &event);

    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.takeFirst().at(0).toInt(), 1);
    QVERIFY(event.isAccepted());
}

void TestTabMenu::menuClosesTabRanges()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = testShell();
    MainWindow window(dir.path(), config, {}, false);
    window.show();

    auto *bar = window.findChild<ZTabBar *>();
    IconButton *plus = tabAddButton(window);
    QVERIFY(bar);
    QVERIFY(plus);

    for (int i = 0; i < 4; ++i)
        plus->click();
    QTRY_COMPARE(bar->count(), 4);

    QVERIFY(triggerTabMenuAction(bar, 1, QStringLiteral("关闭标签页")));
    QTRY_COMPARE(bar->count(), 3);
    plus->click();
    QTRY_COMPARE(bar->count(), 4);

    QVERIFY(triggerTabMenuAction(bar, 1, QStringLiteral("关闭右侧标签页")));
    QTRY_COMPARE(bar->count(), 2);
    plus->click();
    plus->click();
    QTRY_COMPARE(bar->count(), 4);

    QVERIFY(triggerTabMenuAction(bar, 2, QStringLiteral("关闭左侧标签页")));
    QTRY_COMPARE(bar->count(), 2);
    plus->click();
    plus->click();
    QTRY_COMPARE(bar->count(), 4);

    QVERIFY(triggerTabMenuAction(bar, 2, QStringLiteral("关闭其他标签页")));
    QTRY_COMPARE(bar->count(), 1);
    window.close();
}

void TestTabMenu::tabWidthsAreUniform()
{
    ZTabBar bar;
    bar.resize(800, 38);
    TabInfo shortTab;
    shortTab.title = QStringLiteral("a");
    TabInfo longTab;
    longTab.title = QString(32, QLatin1Char('W'));
    QVector<TabInfo> tabs = {shortTab, longTab};
    bar.setTabs(tabs, 0);
    bar.show();
    QVERIFY(QTest::qWaitForWindowExposed(&bar));
    QCOMPARE(bar.height(), 36);

    QSignalSpy spy(&bar, &ZTabBar::tabSelected);
    const QPoint pos(150, 19);
    QTest::mouseClick(&bar, Qt::LeftButton, Qt::NoModifier, pos);
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.takeFirst().at(0).toInt(), 0);
}

void TestTabMenu::tabDragRequestsMove()
{
    ZTabBar bar;
    bar.resize(800, 38);
    QVector<TabInfo> tabs;
    for (int i = 0; i < 3; ++i) {
        TabInfo info;
        info.title = QStringLiteral("tab-%1").arg(i);
        tabs.append(info);
    }
    bar.setTabs(tabs, 0);
    bar.show();
    QVERIFY(QTest::qWaitForWindowExposed(&bar));

    QSignalSpy spy(&bar, &ZTabBar::tabMoveRequested);
    const QPoint press(66, 19);
    const QPoint movePos(700, 19);
    QTest::mousePress(&bar, Qt::LeftButton, Qt::NoModifier, press);
    QMouseEvent moveEvent(QEvent::MouseMove, QPointF(movePos),
                          QPointF(bar.mapToGlobal(movePos)), Qt::NoButton,
                          Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&bar, &moveEvent);
    auto *ghost = bar.findChild<QWidget *>(QStringLiteral("tabDragGhost"));
    QVERIFY(ghost);
    QVERIFY(ghost->isVisible());
    const QPoint ghostBefore = ghost->pos();
    const QPoint secondMove(500, 19);
    QMouseEvent secondMoveEvent(QEvent::MouseMove, QPointF(secondMove),
                                QPointF(bar.mapToGlobal(secondMove)),
                                Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&bar, &secondMoveEvent);
    QVERIFY(ghost->pos() != ghostBefore);
    QTest::mouseRelease(&bar, Qt::LeftButton, Qt::NoModifier, secondMove);
    QTRY_VERIFY(!bar.findChild<QWidget *>(QStringLiteral("tabDragGhost")));

    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toInt(), 0);
    QCOMPARE(spy.at(0).at(1).toInt(), 2);
    bar.close();
}

void TestTabMenu::tabDragAutoScrolls()
{
    ZTabBar bar;
    bar.resize(320, 38);
    QVector<TabInfo> tabs;
    for (int i = 0; i < 8; ++i) {
        TabInfo info;
        info.title = QStringLiteral("tab-%1").arg(i);
        tabs.append(info);
    }
    bar.setTabs(tabs, 0);
    bar.show();
    QVERIFY(QTest::qWaitForWindowExposed(&bar));

    QSignalSpy spy(&bar, &ZTabBar::tabMoveRequested);
    QTest::mousePress(&bar, Qt::LeftButton, Qt::NoModifier, QPoint(66, 19));
    const QPoint edge(318, 19);
    QMouseEvent moveEvent(QEvent::MouseMove, QPointF(edge),
                          QPointF(bar.mapToGlobal(edge)), Qt::NoButton,
                          Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&bar, &moveEvent);
    QTest::qWait(600);
    QTest::mouseRelease(&bar, Qt::LeftButton, Qt::NoModifier, edge);

    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toInt(), 0);
    QVERIFY(spy.at(0).at(1).toInt() >= 2);
    bar.close();
}

void TestTabMenu::tabDragReflowMovesNeighbors()
{
    ZTabBar bar;
    bar.resize(800, 38);
    QVector<TabInfo> tabs;
    for (int i = 0; i < 3; ++i) {
        TabInfo info;
        info.title = QStringLiteral("a");
        tabs.append(info);
    }
    bar.setTabs(tabs, 2);
    QPalette palette = bar.palette();
    palette.setColor(QPalette::Window, QColor(255, 0, 255));
    bar.setPalette(palette);
    bar.setAutoFillBackground(true);
    bar.show();
    QVERIFY(QTest::qWaitForWindowExposed(&bar));

    const QImage before = bar.grab().toImage();
    const QColor activeColor = before.pixelColor(380, 33);

    QTest::mousePress(&bar, Qt::LeftButton, Qt::NoModifier, QPoint(66, 19));
    const QPoint movePos(500, 19);
    QMouseEvent moveEvent(QEvent::MouseMove, QPointF(movePos),
                          QPointF(bar.mapToGlobal(movePos)), Qt::NoButton,
                          Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&bar, &moveEvent);
    QTest::qWait(260);

    const QImage during = bar.grab().toImage();
    QCOMPARE(during.pixelColor(232, 33), activeColor);
    QVERIFY(during.pixelColor(380, 33) != activeColor);

    QTest::mouseRelease(&bar, Qt::LeftButton, Qt::NoModifier, movePos);
    bar.close();
}

void TestTabMenu::mainWindowReordersTabs()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = testShell();
    MainWindow window(dir.path(), config, {}, false);
    window.show();

    auto *bar = window.findChild<ZTabBar *>();
    auto *stack = window.findChild<QStackedWidget *>();
    IconButton *plus = tabAddButton(window);
    QVERIFY(bar);
    QVERIFY(stack);
    QVERIFY(plus);
    for (int i = 0; i < 3; ++i)
        plus->click();
    QTRY_COMPARE(bar->count(), 3);

    for (int i = 0; i < 3; ++i) {
        bar->tabSelected(i);
        auto *tab = qobject_cast<TabPage *>(stack->currentWidget());
        QVERIFY(tab);
        TerminalView *view = tab->activePane()->view();
        QTRY_COMPARE(view->state(), TerminalView::State::Running);
        auto *emulator = view->findChild<TerminalEmulator *>();
        QVERIFY(emulator);
        emulator->feed(QByteArrayLiteral("\x1b]0;Tab") + QByteArray::number(i + 1)
                       + QByteArrayLiteral("\x07"));
        QTRY_COMPARE(bar->tabInfo(i).title, QStringLiteral("Tab%1").arg(i + 1));
    }

    bar->tabMoveRequested(0, 2);
    QCOMPARE(bar->tabInfo(0).title, QStringLiteral("Tab2"));
    QCOMPARE(bar->tabInfo(1).title, QStringLiteral("Tab3"));
    QCOMPARE(bar->tabInfo(2).title, QStringLiteral("Tab1"));
    QCOMPARE(bar->currentIndex(), 1);
    auto *currentTab = qobject_cast<TabPage *>(stack->currentWidget());
    QVERIFY(currentTab);
    QCOMPARE(currentTab->tabTitle(), QStringLiteral("Tab3"));
    window.close();
}

void TestTabMenu::backgroundBellMarksTab()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = testShell();
    MainWindow window(dir.path(), config, {}, false);
    window.show();

    auto *bar = window.findChild<ZTabBar *>();
    auto *stack = window.findChild<QStackedWidget *>();
    IconButton *plus = tabAddButton(window);
    QVERIFY(bar);
    QVERIFY(stack);
    QVERIFY(plus);
    plus->click();
    plus->click();
    QTRY_COMPARE(bar->count(), 2);

    bar->tabSelected(0);
    QTRY_COMPARE(bar->currentIndex(), 0);
    auto *background = qobject_cast<TabPage *>(stack->currentWidget());
    QVERIFY(background);
    bar->tabSelected(1);
    QTRY_COMPARE(bar->currentIndex(), 1);

    TerminalView *view = background->activePane()->view();
    QVERIFY(view);
    auto *emulator = view->findChild<TerminalEmulator *>();
    QVERIFY(emulator);
    emulator->feed(QByteArrayLiteral("\a"));
    QTRY_VERIFY(bar->tabInfo(0).attention);
    QVERIFY(!bar->tabInfo(1).attention);

    bar->tabSelected(0);
    QTRY_COMPARE(bar->currentIndex(), 0);
    QTRY_VERIFY(!bar->tabInfo(0).attention);

    emulator->feed(QByteArrayLiteral("\a"));
    QTest::qWait(50);
    QVERIFY(!bar->tabInfo(0).attention);
    window.close();
}

void TestTabMenu::renameTabFromMenu()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = testShell();
    MainWindow window(dir.path(), config, {}, false);
    window.show();

    auto *bar = window.findChild<ZTabBar *>();
    auto *stack = window.findChild<QStackedWidget *>();
    IconButton *plus = tabAddButton(window);
    QVERIFY(bar);
    QVERIFY(stack);
    QVERIFY(plus);
    plus->click();
    QTRY_COMPARE(bar->count(), 1);

    QString requestedTitle = QStringLiteral("自定义标签");
    bool handled = false;
    QTimer poll;
    poll.setInterval(20);
    QObject::connect(&poll, &QTimer::timeout, [&]() {
        if (handled)
            return;
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog)
            return;
        auto *edit = dialog->findChild<QLineEdit *>(QStringLiteral("tabRenameEdit"));
        if (!edit)
            return;
        handled = true;
        edit->setText(requestedTitle);
        QTest::keyClick(edit, Qt::Key_Return);
    });
    poll.start();
    QVERIFY(triggerTabMenuAction(bar, 0, QStringLiteral("重命名标签页")));
    poll.stop();
    QVERIFY(handled);
    QTRY_COMPARE(bar->tabInfo(0).title, QStringLiteral("自定义标签"));

    auto *tab = qobject_cast<TabPage *>(stack->currentWidget());
    QVERIFY(tab);
    auto *emulator = tab->activePane()->view()->findChild<TerminalEmulator *>();
    QVERIFY(emulator);
#ifdef Q_OS_WIN
    // Let cmd.exe publish its initial OSC title before simulating a rename.
    QTRY_VERIFY(!emulator->title().isEmpty());
#endif
    emulator->feed(QByteArrayLiteral("\x1b]0;Terminal title\x07"));
    QTest::qWait(50);
    QCOMPARE(bar->tabInfo(0).title, QStringLiteral("自定义标签"));

    requestedTitle.clear();
    handled = false;
    poll.start();
    QVERIFY(triggerTabMenuAction(bar, 0, QStringLiteral("重命名标签页")));
    poll.stop();
    QVERIFY(handled);
    QTRY_COMPARE(bar->tabInfo(0).title, QStringLiteral("Terminal title"));
    window.close();
}

void TestTabMenu::renameTabShortcut()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = testShell();
    MainWindow window(dir.path(), config, {}, false);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    window.activateWindow();

    auto *bar = window.findChild<ZTabBar *>();
    IconButton *plus = tabAddButton(window);
    QVERIFY(bar);
    QVERIFY(plus);
    plus->click();
    QTRY_COMPARE(bar->count(), 1);

    bool handled = false;
    QTimer poll;
    poll.setInterval(20);
    QObject::connect(&poll, &QTimer::timeout, [&]() {
        if (handled)
            return;
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog)
            return;
        auto *edit = dialog->findChild<QLineEdit *>(QStringLiteral("tabRenameEdit"));
        if (!edit)
            return;
        handled = true;
        edit->setText(QStringLiteral("快捷重命名"));
        QTest::keyClick(edit, Qt::Key_Return);
    });
    poll.start();
    QTest::keyClick(&window, Qt::Key_R, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_VERIFY_WITH_TIMEOUT(handled, 5000);
    poll.stop();
    QTRY_COMPARE(bar->tabInfo(0).title, QStringLiteral("快捷重命名"));
    window.close();
}

void TestTabMenu::restoresCustomTabTitle()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = testShell();
    config.session.restoreOnStartup = true;
    SessionNodeState pane;
    pane.request = SessionRequest::local();
    SessionTabState tab;
    tab.root = pane;
    tab.customTitle = QStringLiteral("恢复的标题");
    config.savedSession.tabs = {tab};

    MainWindow window(dir.path(), config, {}, true);
    window.show();
    auto *bar = window.findChild<ZTabBar *>();
    QVERIFY(bar);
    QTRY_COMPARE(bar->count(), 1);
    QCOMPARE(bar->tabInfo(0).title, QStringLiteral("恢复的标题"));
    window.close();
}

void TestTabMenu::duplicateTabCopiesLayout()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = testShell();
    MainWindow window(dir.path(), config, {}, false);
    window.show();

    auto *bar = window.findChild<ZTabBar *>();
    auto *stack = window.findChild<QStackedWidget *>();
    IconButton *plus = tabAddButton(window);
    QVERIFY(bar);
    QVERIFY(stack);
    QVERIFY(plus);
    plus->click();
    plus->click();
    QTRY_COMPARE(bar->count(), 2);

    bar->tabSelected(0);
    QTRY_COMPARE(bar->currentIndex(), 0);
    auto *source = qobject_cast<TabPage *>(stack->currentWidget());
    QVERIFY(source);
    IconButton *split = paneButton(source->activePane(), IconType::SplitRight);
    QVERIFY(split);
    split->click();
    QTRY_COMPARE(source->panes().size(), 2);
    source->setActivePane(source->panes().at(1));
    source->setCustomTitle(QStringLiteral("双窗格"));

    QVERIFY(triggerTabMenuAction(bar, 0, QStringLiteral("复制标签页")));
    QTRY_COMPARE(bar->count(), 3);
    QTRY_COMPARE(bar->currentIndex(), 1);
    auto *copy = qobject_cast<TabPage *>(stack->currentWidget());
    QVERIFY(copy);
    QVERIFY(copy != source);
    QCOMPARE(copy->panes().size(), 2);
    QCOMPARE(copy->customTitle(), QStringLiteral("双窗格"));
    QVERIFY(copy->layoutState().isSplit);
    QCOMPARE(copy->layoutState().children.size(), 2);
    QCOMPARE(copy->activePane(), copy->panes().at(1));
    for (Pane *pane : copy->panes())
        QVERIFY(pane->request().isLocal);
    for (Pane *pane : copy->panes())
        QTRY_VERIFY(pane->view()->isSessionActive());
    window.close();
}

void TestTabMenu::reopenLastClosedTab()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = testShell();
    MainWindow window(dir.path(), config, {}, false);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    window.activateWindow();

    auto *bar = window.findChild<ZTabBar *>();
    auto *stack = window.findChild<QStackedWidget *>();
    IconButton *plus = tabAddButton(window);
    QVERIFY(bar);
    QVERIFY(stack);
    QVERIFY(plus);
    plus->click();
    QTRY_COMPARE(bar->count(), 1);

    auto *source = qobject_cast<TabPage *>(stack->currentWidget());
    QVERIFY(source);
    IconButton *split = paneButton(source->activePane(), IconType::SplitRight);
    QVERIFY(split);
    split->click();
    QTRY_COMPARE(source->panes().size(), 2);
    source->setCustomTitle(QStringLiteral("待恢复"));
    source->setActivePane(source->panes().at(1));

    QVERIFY(triggerTabMenuAction(bar, 0, QStringLiteral("关闭标签页")));
    QTRY_COMPARE(bar->count(), 0);

    window.activateWindow();
    QApplication::setActiveWindow(&window);
    QTest::keyClick(&window, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_COMPARE(bar->count(), 1);
    auto *reopened = qobject_cast<TabPage *>(stack->currentWidget());
    QVERIFY(reopened);
    QCOMPARE(reopened->panes().size(), 2);
    QCOMPARE(reopened->customTitle(), QStringLiteral("待恢复"));
    QVERIFY(reopened->layoutState().isSplit);
    QCOMPARE(reopened->activePane(), reopened->panes().at(1));
    for (Pane *pane : reopened->panes())
        QTRY_VERIFY(pane->view()->isSessionActive());
    window.close();
}

QTEST_MAIN(TestTabMenu)
#include "test_tabmenu.moc"
