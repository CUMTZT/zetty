#include "ui/MainWindow.h"
#include "ui/HomePage.h"
#include "ui/IconButton.h"
#include "ui/SftpPanel.h"
#include "core/SftpClient.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPushButton>
#include <QSplitter>
#include <QTemporaryDir>
#include <QtTest>

#include <signal.h>
#include <unistd.h>

using namespace zerminal;

class TestSplitPane : public QObject {
    Q_OBJECT

private slots:
    void alternatingSplitAndClose();
    void closeDuringDrag();
    void statusBarAboveTerminal();
    void dragHandleUsesMoveCursor();
    void dropZoneUsesTwoFifths();
    void reconnectClosesSftpPanel();
    void reconnectStopsInFlightSftp();
};

static IconButton *buttonFor(Pane *pane, IconType type)
{
    for (auto *button : pane->findChildren<IconButton *>()) {
        if (button->iconType() == type)
            return button;
    }
    return nullptr;
}

void TestSplitPane::alternatingSplitAndClose()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = QStringLiteral("/bin/sh");
    MainWindow window(dir.path(), config, {}, false);
    window.show();
    auto *home = window.findChild<HomePage *>();
    QVERIFY(home);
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
    auto *page = window.findChild<TabPage *>();
    Pane *original = page->activePane();
    QVERIFY(original);
    for (int i = 0; i < 16; ++i) {
        auto *split = buttonFor(original, i % 2 ? IconType::SplitDown : IconType::SplitRight);
        QVERIFY(split);
        split->click();
        QCOMPARE(page->panes().size(), 2);
        QPointer<Pane> added = page->activePane();
        QVERIFY(added && added != original);
        QVERIFY(added->view()->isSessionActive());
        auto *close = buttonFor(added, IconType::Close);
        QVERIFY(close);
        close->click();
        QCOMPARE(page->activePane(), original);
        QCOMPARE(original->parentWidget(), static_cast<QWidget *>(page));
        QVERIFY(!page->layoutState().isSplit);
        QTRY_VERIFY(added.isNull());
    }
    QVERIFY(original->view()->isSessionActive());
    window.close();
}

void TestSplitPane::closeDuringDrag()
{
    auto *left = new Pane(SessionRequest::local());
    TabPage page(left);
    page.resize(960, 600);
    page.show();
    auto *right = new Pane(SessionRequest::local());
    auto *below = new Pane(SessionRequest::local());
    page.insertPane(left, right, Qt::Horizontal);
    page.insertPane(right, below, Qt::Vertical);
    const QPoint drop = below->mapToGlobal(QPoint(4, 30));
    left->paneDragStarted(left, drop);
    page.closePane(below);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    left->paneDragFinished(left, drop);
    QCOMPARE(page.panes().size(), 2);
    QCOMPARE(right->parentWidget(), left->parentWidget());
    const auto tree = page.layoutState();
    QVERIFY(tree.isSplit);
    QCOMPARE(tree.orientation, Qt::Horizontal);
    QCOMPARE(tree.children.size(), 2);
}

void TestSplitPane::statusBarAboveTerminal()
{
    Pane pane(SessionRequest::local());
    pane.resize(600, 400);
    pane.show();
    QVERIFY(QTest::qWaitForWindowExposed(&pane));

    IconButton *split = buttonFor(&pane, IconType::SplitRight);
    QVERIFY(split);
    const int controlY = split->mapTo(&pane, QPoint(0, 0)).y();
    const int viewY = pane.view()->mapTo(&pane, QPoint(0, 0)).y();
    QVERIFY(controlY < viewY);
    pane.close();
}

void TestSplitPane::dragHandleUsesMoveCursor()
{
    Pane pane(SessionRequest::local());
    QWidget *handle = nullptr;
    for (QWidget *widget : pane.findChildren<QWidget *>()) {
        if (widget->accessibleName() == QStringLiteral("拖动以调整分屏")) {
            handle = widget;
            break;
        }
    }
    QVERIFY(handle);
    QCOMPARE(handle->cursor().shape(), Qt::SizeAllCursor);
}

void TestSplitPane::dropZoneUsesTwoFifths()
{
    auto *left = new Pane(SessionRequest::local());
    auto *right = new Pane(SessionRequest::local());
    TabPage page(left);
    page.resize(1000, 600);
    page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&page));
    page.insertPane(left, right, Qt::Horizontal);
    QTRY_VERIFY(right->height() > 100 && right->width() > 100);
    QCOMPARE(page.layoutState().orientation, Qt::Horizontal);

    const QPoint drop = right->mapToGlobal(
        QPoint(right->width() / 2, qRound(right->height() * 0.35)));
    left->paneDragStarted(left, drop);
    left->paneDragFinished(left, drop);

    const SessionNodeState tree = page.layoutState();
    QVERIFY(tree.isSplit);
    QCOMPARE(tree.orientation, Qt::Vertical);
}

void TestSplitPane::reconnectClosesSftpPanel()
{
    Pane pane(SessionRequest::ssh(QStringLiteral("unused")));
    SftpLaunchSpec sftp;
    sftp.useSystemSftp = true;
    sftp.profile.host = QStringLiteral("localhost");
    pane.openSftpPanel(sftp);
    QPointer<SftpPanel> panel = pane.findChild<SftpPanel *>();
    QVERIFY(panel);

    LaunchSpec local;
    local.program = QStringLiteral("/bin/sh");
    local.args = QStringList{QStringLiteral("-c"), QStringLiteral("exit")};
    local.displayName = QStringLiteral("local");
    local.isLocal = true;
    pane.startSession(local);
    QVERIFY(panel && panel->isShuttingDown());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(panel.isNull());
}

void TestSplitPane::reconnectStopsInFlightSftp()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString marker = dir.filePath(QStringLiteral("sftp.pid"));
    const QString program = dir.filePath(QStringLiteral("fake-sftp"));
    {
        QFile script(program);
        QVERIFY(script.open(QIODevice::WriteOnly | QIODevice::Truncate));
        script.write(QStringLiteral("#!/bin/sh\necho $$ > '%1'\nexec sleep 30\n")
                         .arg(marker)
                         .toUtf8());
    }
    QVERIFY(QFile::setPermissions(program, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                               | QFileDevice::ExeOwner));

    Pane pane(SessionRequest::ssh(QStringLiteral("unused")));
    SftpLaunchSpec sftp;
    sftp.useSystemSftp = true;
    sftp.profile.host = QStringLiteral("localhost");
    sftp.profile.user = QStringLiteral("user");
    sftp.sftpProgram = program;
    pane.openSftpPanel(sftp);
    QPointer<SftpPanel> panel = pane.findChild<SftpPanel *>();
    QVERIFY(panel);
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(marker), 10000);

    QFile pidFile(marker);
    QVERIFY(pidFile.open(QIODevice::ReadOnly));
    const qint64 pid = pidFile.readAll().trimmed().toLongLong();
    QVERIFY(pid > 0);
    QCOMPARE(::kill(static_cast<pid_t>(pid), 0), 0);

    LaunchSpec local;
    local.program = QStringLiteral("/bin/sh");
    local.args = QStringList{QStringLiteral("-c"), QStringLiteral("exit")};
    local.displayName = QStringLiteral("local");
    local.isLocal = true;
    pane.startSession(local);

    QVERIFY(panel && panel->isShuttingDown());
    QTRY_VERIFY(::kill(static_cast<pid_t>(pid), 0) != 0);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(panel.isNull());
}

QTEST_MAIN(TestSplitPane)
#include "test_splitpane.moc"
