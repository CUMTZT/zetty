#include "ui/IconButton.h"
#include "ui/MainWindow.h"
#include "ui/TitleBar.h"
#include "ui/ZTabBar.h"

#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QMenu>
#include <QSignalSpy>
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
                action->trigger();
                menu->close();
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
    bar.resize(600, 46);
    TabInfo info;
    info.title = QStringLiteral("tab");
    QVector<TabInfo> tabs;
    for (int i = 0; i < 3; ++i)
        tabs.append(info);
    bar.setTabs(tabs, 0);

    QSignalSpy spy(&bar, &ZTabBar::tabContextMenuRequested);
    const QPoint pos(140, 22);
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
    config.terminal.shell = QStringLiteral("/bin/sh");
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
    bar.resize(800, 46);
    TabInfo shortTab;
    shortTab.title = QStringLiteral("a");
    TabInfo longTab;
    longTab.title = QString(32, QLatin1Char('W'));
    QVector<TabInfo> tabs = {shortTab, longTab};
    bar.setTabs(tabs, 0);
    bar.show();
    QVERIFY(QTest::qWaitForWindowExposed(&bar));

    QSignalSpy spy(&bar, &ZTabBar::tabSelected);
    const QPoint pos(150, 23);
    QTest::mouseClick(&bar, Qt::LeftButton, Qt::NoModifier, pos);
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.takeFirst().at(0).toInt(), 0);
}

QTEST_MAIN(TestTabMenu)
#include "test_tabmenu.moc"
