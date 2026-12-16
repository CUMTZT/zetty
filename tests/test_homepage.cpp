#include "ui/HomePage.h"
#include "ui/IconButton.h"
#include "ui/MainWindow.h"
#include "ui/TabPage.h"

#include <QPushButton>
#include <QTemporaryDir>
#include <QtTest>

using namespace zerminal;

class TestHomePage : public QObject {
    Q_OBJECT

private slots:
    void emptyStateAndCloseLastTab();
    void restoredSessionSkipsHome();
};

void TestHomePage::emptyStateAndCloseLastTab()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = QStringLiteral("/bin/sh");
    MainWindow window(dir.path(), config, {}, false);
    window.show();

    auto *home = window.findChild<HomePage *>();
    QVERIFY(home);
    QTRY_VERIFY(home->isVisible());
    QTest::qWait(100);
    QVERIFY(window.findChildren<TabPage *>().isEmpty());

    QPushButton *newTerminal = nullptr;
    for (QPushButton *button : home->findChildren<QPushButton *>()) {
        if (button->text() == QStringLiteral("新建本地终端")) {
            newTerminal = button;
            break;
        }
    }
    QVERIFY(newTerminal);
    newTerminal->click();

    QTRY_VERIFY(window.findChild<TabPage *>());
    QVERIFY(!home->isVisible());
    auto *page = window.findChild<TabPage *>();
    QVERIFY(page);
    auto *pane = page->activePane();
    QVERIFY(pane);
    IconButton *close = nullptr;
    for (IconButton *button : pane->findChildren<IconButton *>()) {
        if (button->iconType() == IconType::Close) {
            close = button;
            break;
        }
    }
    QVERIFY(close);
    close->click();

    QTRY_VERIFY(window.findChildren<TabPage *>().isEmpty());
    QTRY_VERIFY(home->isVisible());
    QVERIFY(window.isVisible());
    window.close();
}

void TestHomePage::restoredSessionSkipsHome()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = QStringLiteral("/bin/sh");
    config.session.restoreOnStartup = true;
    SessionTabState saved;
    saved.root.request = SessionRequest::local();
    config.savedSession.tabs.append(saved);

    MainWindow window(dir.path(), config, {}, true);
    window.show();
    auto *home = window.findChild<HomePage *>();
    QVERIFY(home);
    QTRY_VERIFY(window.findChild<TabPage *>());
    QVERIFY(!home->isVisible());
    window.close();
}

QTEST_MAIN(TestHomePage)
#include "test_homepage.moc"
