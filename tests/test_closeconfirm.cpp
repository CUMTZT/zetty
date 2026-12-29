#include "TestShell.h"
#include "ui/HomePage.h"
#include "ui/IconButton.h"
#include "ui/MainWindow.h"
#include "ui/Pane.h"
#include "ui/TabPage.h"
#include "ui/TerminalView.h"

#include <QAbstractButton>
#include <QApplication>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

#include <functional>

using namespace zerminal;

class TestCloseConfirm : public QObject {
    Q_OBJECT

private slots:
    void busyPaneRequiresConfirmation();
    void windowCloseRequiresConfirmation();
    void sshSessionDoesNotCountAsBusy();
};

static MainWindow *openWindowWithShell(const QTemporaryDir &dir)
{
    AppConfigData config;
    config.terminal.shell = testShell();
    auto *window = new MainWindow(dir.path(), config, {}, false);
    window->show();
    if (!QTest::qWaitForWindowExposed(window)) {
        delete window;
        return nullptr;
    }
    return window;
}

static bool openLocalTabAndStartBusyProcess(MainWindow *window, Pane **paneOut,
                                            TerminalView **viewOut)
{
    auto *home = window->findChild<HomePage *>();
    if (!home)
        return false;
    QPushButton *newTerminal = nullptr;
    for (QPushButton *button : home->findChildren<QPushButton *>()) {
        if (button->text() == QStringLiteral("新建本地终端")) {
            newTerminal = button;
            break;
        }
    }
    if (!newTerminal)
        return false;
    newTerminal->click();
    TabPage *page = nullptr;
    if (!QTest::qWaitFor([&]() {
            page = window->findChild<TabPage *>();
            return page != nullptr;
        }, 3000)) {
        return false;
    }
    Pane *pane = page->activePane();
    if (!pane)
        return false;
    TerminalView *view = pane->view();
    if (!QTest::qWaitFor([view]() { return view->isSessionActive(); }, 3000))
        return false;
    QTest::qWait(200);
#ifdef Q_OS_WIN
    QTest::keyClicks(view, QStringLiteral("cmd /d"));
#else
    QTest::keyClicks(view, QStringLiteral("sleep 30"));
#endif
    QTest::keyClick(view, Qt::Key_Return);
    if (!QTest::qWaitFor([pane]() { return pane->hasRunningProcess(); }, 5000))
        return false;
    *paneOut = pane;
    *viewOut = view;
    return true;
}

static bool answerNextConfirmation(const QString &buttonText, bool *prompted,
                                   const std::function<void()> &action)
{
    bool answered = false;
    QTimer poll;
    poll.setInterval(10);
    QObject::connect(&poll, &QTimer::timeout, [&]() {
        QWidget *dialog = QApplication::activeModalWidget();
        if (!dialog)
            return;
        poll.stop();
        if (prompted)
            *prompted = true;
        for (QAbstractButton *button : dialog->findChildren<QAbstractButton *>()) {
            if (button->text() == buttonText) {
                answered = true;
                button->click();
                return;
            }
        }
        dialog->close();
    });
    QTimer guard;
    guard.setSingleShot(true);
    QObject::connect(&guard, &QTimer::timeout, []() {
        if (QWidget *modal = QApplication::activeModalWidget())
            modal->close();
    });
    guard.start(3000);
    poll.start();
    action();
    poll.stop();
    guard.stop();
    return answered;
}

void TestCloseConfirm::busyPaneRequiresConfirmation()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    MainWindow *window = openWindowWithShell(dir);
    QVERIFY(window);
    Pane *pane = nullptr;
    TerminalView *view = nullptr;
    QVERIFY(openLocalTabAndStartBusyProcess(window, &pane, &view));
    Q_UNUSED(view);

    IconButton *close = nullptr;
    for (IconButton *button : pane->findChildren<IconButton *>()) {
        if (button->iconType() == IconType::Close) {
            close = button;
            break;
        }
    }
    QVERIFY(close);

    bool prompted = false;
    QVERIFY(answerNextConfirmation(QStringLiteral("取消"), &prompted,
                                   [close]() { close->click(); }));
    QVERIFY(prompted);
    QCOMPARE(window->findChildren<TabPage *>().size(), 1);
    QVERIFY(pane->hasRunningProcess());

    QVERIFY(answerNextConfirmation(QStringLiteral("关闭"), &prompted,
                                   [close]() { close->click(); }));
    QTRY_VERIFY(window->findChildren<TabPage *>().isEmpty());
    QVERIFY(window->findChild<HomePage *>()->isVisible());
    window->close();
    delete window;
}

void TestCloseConfirm::windowCloseRequiresConfirmation()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    MainWindow *window = openWindowWithShell(dir);
    QVERIFY(window);
    Pane *pane = nullptr;
    TerminalView *view = nullptr;
    QVERIFY(openLocalTabAndStartBusyProcess(window, &pane, &view));
    Q_UNUSED(pane);
    Q_UNUSED(view);

    bool prompted = false;
    QVERIFY(answerNextConfirmation(QStringLiteral("取消"), &prompted,
                                   [window]() { window->close(); }));
    QVERIFY(prompted);
    QVERIFY(window->isVisible());

    QVERIFY(answerNextConfirmation(QStringLiteral("关闭"), &prompted,
                                   [window]() { window->close(); }));
    QVERIFY(!window->isVisible());
    delete window;
}

void TestCloseConfirm::sshSessionDoesNotCountAsBusy()
{
    TerminalView view;
    LaunchSpec spec;
    spec.program = testShell();
    spec.isLocal = false;
    QVERIFY(view.startSession(spec));
    QVERIFY(view.isSessionActive());
    QVERIFY(!view.hasRunningProcess());
    view.stopSession();
}

QTEST_MAIN(TestCloseConfirm)
#include "test_closeconfirm.moc"
