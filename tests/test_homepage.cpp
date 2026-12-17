#include "ui/HomePage.h"
#include "ui/IconButton.h"
#include "ui/MainWindow.h"
#include "ui/Editors.h"
#include "ui/ProfileSelectorDialog.h"
#include "ui/TabPage.h"
#include "core/ConfigStore.h"

#include <QApplication>
#include <QLineEdit>
#include <QPushButton>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

using namespace zerminal;

class TestHomePage : public QObject {
    Q_OBJECT

private slots:
    void emptyStateAndCloseLastTab();
    void restoredSessionSkipsHome();
    void quickConnectCreatesEphemeralTab();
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

void TestHomePage::quickConnectCreatesEphemeralTab()
{
    if (QStandardPaths::findExecutable(QStringLiteral("ssh")).isEmpty())
        QSKIP("未找到 ssh 客户端");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = QStringLiteral("/bin/sh");
    MainWindow window(dir.path(), config, {}, false);
    window.show();

    QPushButton *connections =
        window.findChild<QPushButton *>(QStringLiteral("connections"));
    QVERIFY(connections);

    QTimer poll;
    poll.setInterval(20);
    bool handledSelector = false;
    bool handledQuickConnect = false;
    QObject::connect(&poll, &QTimer::timeout, [&]() {
        QWidget *modal = QApplication::activeModalWidget();
        if (!modal)
            return;
        if (auto *selector = qobject_cast<ProfileSelectorDialog *>(modal)) {
            if (handledSelector)
                return;
            handledSelector = true;
            auto *search = selector->findChild<QLineEdit *>(
                QStringLiteral("profileSelectorSearch"));
            if (!search)
                return;
            search->setText(QStringLiteral("快速连接"));
            QTest::keyClick(search, Qt::Key_Return);
        } else if (auto *quick = qobject_cast<QuickConnectDialog *>(modal)) {
            if (handledQuickConnect)
                return;
            handledQuickConnect = true;
            auto *input = quick->findChild<QLineEdit *>(
                QStringLiteral("quickConnectInput"));
            if (!input)
                return;
            input->setText(
                QStringLiteral("ssh -p 1 -o ConnectTimeout=1 user@127.0.0.1"));
            QTest::keyClick(input, Qt::Key_Return);
        }
    });
    poll.start();
    connections->click();
    poll.stop();

    QVERIFY(handledSelector);
    QVERIFY(handledQuickConnect);
    QTRY_VERIFY_WITH_TIMEOUT(window.findChild<TabPage *>(), 5000);
    window.close();

    AppConfigData reloaded;
    QString loadError;
    bool firstRun = false;
    QVERIFY2(ConfigStore::load(dir.path(), &reloaded, &loadError, &firstRun),
             qPrintable(loadError));
    QVERIFY(reloaded.profiles.isEmpty());
    QVERIFY(reloaded.savedSession.tabs.isEmpty());
}

QTEST_MAIN(TestHomePage)
#include "test_homepage.moc"
