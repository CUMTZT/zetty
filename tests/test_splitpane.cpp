#include "TestShell.h"
#include "ui/MainWindow.h"
#include "ui/HomePage.h"
#include "ui/IconButton.h"
#include "ui/SftpPanel.h"
#include "ui/TerminalSearchBar.h"
#include "ui/TerminalView.h"
#include "ui/Theme.h"
#include "core/ConfigStore.h"
#include "core/SftpClient.h"
#include "core/SshCommandBuilder.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QShortcut>
#include <QSplitter>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QTreeView>
#include <QtTest>

#ifdef Q_OS_UNIX
#include <signal.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include <cstring>

using namespace zetty;

class TestSplitPane : public QObject {
    Q_OBJECT

private slots:
    void alternatingSplitAndClose();
    void closeDuringDrag();
    void statusBarAboveTerminal();
    void activePaneStatusBarIsBrighter();
    void dragHandleUsesMoveCursor();
    void dropZoneUsesTwoFifths();
    void maximizePaneHidesSiblingsAndRestores();
    void localPaneOpensCurrentDirectory();
    void sftpButtonTogglesPanel();
    void sftpOpenAnimatesSmoothly();
#ifdef Q_OS_UNIX
    void openTerminalAtSftpDirectory();
#endif
    void openSftpPanelNavigatesExistingPanel();
    void reconnectClosesSftpPanel();
#ifdef Q_OS_UNIX
    void reconnectKeepsSftpPanelForSameEndpoint();
    void reconnectStopsInFlightSftp();
    void closeWaitsForPendingSftpCleanup();
    void closeCleanupWaitUsesSharedDeadline();
    void closeWaitsForMultipleActiveTransfers();
    void opensshStaysStartingUntilControlSocket();
    void opensshWithoutControlMasterReportsUnknown();
    void initialInputRunsAfterSessionEstablished();
    void autoReconnectSignalsFollowSshExit();
    void autoReconnectsSshAfterUnexpectedExit();
    void autoReconnectStopsAtAttemptLimit();
    void disabledAutoReconnectDoesNotRetry();
#endif

    void findShortcutOpensSearchBar();
    void invalidLayoutFallbackAttachesPane();
};

static IconButton *buttonFor(Pane *pane, IconType type)
{
    for (auto *button : pane->findChildren<IconButton *>()) {
        if (button->iconType() == type)
            return button;
    }
    return nullptr;
}

#ifdef Q_OS_UNIX
static QByteArray fileContents(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QByteArray();
    return file.readAll();
}

static int reserveLocalPort()
{
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return 0;
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    int port = 0;
    if (::bind(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) == 0) {
        socklen_t len = sizeof(addr);
        if (::getsockname(fd, reinterpret_cast<struct sockaddr *>(&addr), &len) == 0)
            port = ntohs(addr.sin_port);
    }
    ::close(fd);
    return port;
}

static bool portAcceptsConnections(int port)
{
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return false;
    struct sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(static_cast<quint16>(port));
    const bool ok = ::connect(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) == 0;
    ::close(fd);
    return ok;
}

static LaunchSpec fakeOpenSshLaunchSpec(const QString &program, const QString &socketPath)
{
    LaunchSpec spec;
    spec.backend = LaunchBackend::Process;
    spec.program = program;
    spec.isLocal = false;
    spec.hasSshSnapshot = true;
    spec.sshControlPath = socketPath;
    spec.displayName = QStringLiteral("SSH 会话");
    spec.args << QStringLiteral("-o") << QStringLiteral("ControlMaster=auto")
              << QStringLiteral("-o")
              << (QStringLiteral("ControlPath=") + socketPath);
    spec.environment.insert(QStringLiteral("TERM"), QStringLiteral("xterm-256color"));
    spec.environment.insert(QStringLiteral("ZETTY_TEST_SOCKET"), socketPath);
    return spec;
}

static QString writeAutoReconnectFakeSsh(const QString &rootDir, const QString &countPath,
                                         int succeedAt)
{
    const QString binDir = QDir(rootDir).filePath(QStringLiteral("bin"));
    if (!QDir().mkpath(binDir))
        return QString();
    const QString fakeSsh = QDir(binDir).filePath(QStringLiteral("ssh"));
    QFile program(fakeSsh);
    if (!program.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return QString();
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
count=0
if [ -f "@COUNT@" ]; then
    count=$(cat "@COUNT@")
fi
count=$((count + 1))
printf '%s\n' "$count" > "@COUNT@"
control=""
for arg in "$@"; do
    case "$arg" in
        ControlPath=*)
            control=${arg#ControlPath=}
            control=${control#\"}
            control=${control%\"}
            ;;
    esac
done
if [ "$count" -eq 1 ] || [ "$count" -ge @SUCCEED_AT@ ]; then
    if [ -n "$control" ]; then
        : > "$control"
    fi
fi
printf 'fake ssh prompt\n'
if [ "$count" -eq 1 ]; then
    sleep 0.5
    if [ -n "$control" ]; then
        rm -f "$control"
    fi
    exit 255
fi
if [ "$count" -lt @SUCCEED_AT@ ]; then
    exit 255
fi
trap 'if [ -n "$control" ]; then rm -f "$control"; fi; exit 0' TERM INT HUP
while :; do
    sleep 1
done
)SCRIPT");
    script.replace(QStringLiteral("@COUNT@"), countPath);
    script.replace(QStringLiteral("@SUCCEED_AT@"), QString::number(succeedAt));
    program.write(script.toUtf8());
    program.close();
    if (!program.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                | QFileDevice::ExeOwner)) {
        return QString();
    }
    return binDir;
}
#endif

void TestSplitPane::alternatingSplitAndClose()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = testShell();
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
    auto *originalClose = buttonFor(original, IconType::Close);
    QVERIFY(originalClose);
    QVERIFY(!originalClose->isVisible());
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
        QVERIFY(close->isVisible());
        close->click();
        QCOMPARE(page->activePane(), original);
        QCOMPARE(original->parentWidget(), static_cast<QWidget *>(page));
        QVERIFY(!page->layoutState().isSplit);
        QTRY_VERIFY(added.isNull());
    }
    QVERIFY(!originalClose->isVisible());
    QVERIFY(original->view()->isSessionActive());
    window.close();
}

void TestSplitPane::findShortcutOpensSearchBar()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = testShell();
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
    Pane *pane = page->activePane();
    QVERIFY(pane);

    QShortcut *findShortcut = nullptr;
    for (QShortcut *shortcut : window.findChildren<QShortcut *>()) {
        if (shortcut->key() == QKeySequence(QStringLiteral("Ctrl+Shift+F"))) {
            findShortcut = shortcut;
            break;
        }
    }
    QVERIFY(findShortcut);
    QVERIFY(QMetaObject::invokeMethod(findShortcut, "activated", Qt::DirectConnection));
    auto *bar = pane->findChild<TerminalSearchBar *>();
    QVERIFY(bar);
    QTRY_VERIFY(bar->isVisible());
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

void TestSplitPane::activePaneStatusBarIsBrighter()
{
    Pane active(SessionRequest::local());
    Pane inactive(SessionRequest::local());
    active.resize(520, 320);
    inactive.resize(520, 320);
    active.setFramed(true);
    inactive.setFramed(true);
    active.setActive(true);
    active.show();
    inactive.show();
    QVERIFY(QTest::qWaitForWindowExposed(&active));
    QVERIFY(QTest::qWaitForWindowExposed(&inactive));

    auto *activeBar = active.findChild<QWidget *>(QStringLiteral("paneStatusBar"));
    auto *inactiveBar = inactive.findChild<QWidget *>(QStringLiteral("paneStatusBar"));
    QVERIFY(activeBar);
    QVERIFY(inactiveBar);
    auto backgroundAt = [](QWidget *bar) {
        const QImage image = bar->grab().toImage();
        const qreal ratio = image.devicePixelRatio();
        return image.pixelColor(qRound(160.0 * ratio), qRound(5.0 * ratio));
    };
    const QColor activeBackground = backgroundAt(activeBar);
    const QColor inactiveBackground = backgroundAt(inactiveBar);
    QVERIFY(activeBackground != inactiveBackground);
    const Theme &t = theme();
    if (t.light)
        QVERIFY(activeBackground.lightness() < inactiveBackground.lightness());
    else
        QVERIFY(activeBackground.lightness() > inactiveBackground.lightness());
    active.close();
    inactive.close();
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

void TestSplitPane::maximizePaneHidesSiblingsAndRestores()
{
    auto *left = new Pane(SessionRequest::local());
    auto *right = new Pane(SessionRequest::local());
    auto *bottom = new Pane(SessionRequest::local());
    TabPage page(left);
    page.resize(1000, 700);
    page.show();
    QVERIFY(QTest::qWaitForWindowExposed(&page));
    page.insertPane(left, right, Qt::Horizontal);
    page.insertPane(right, bottom, Qt::Vertical);
    QTRY_VERIFY(right->width() > 100 && bottom->height() > 100);
    QTest::qWait(30);
    const SessionNodeState before = page.layoutState();
    QVERIFY(before.isSplit);
    QCOMPARE(before.orientation, Qt::Horizontal);
    QCOMPARE(before.children.size(), 2);
    QVERIFY(before.children.at(1).isSplit);
    QCOMPARE(before.children.at(1).orientation, Qt::Vertical);
    const int leftWidth = left->width();
    const int rightWidth = right->width();
    const int bottomHeight = bottom->height();

    IconButton *maxButton = buttonFor(left, IconType::Maximize);
    QVERIFY(maxButton);
    QVERIFY(maxButton->isVisible());
    QCOMPARE(maxButton->accessibleName(), QStringLiteral("最大化窗格"));
    maxButton->click();
    QCOMPARE(page.maximizedPane(), left);
    QVERIFY(page.isPaneMaximized());
    QVERIFY(left->isVisible());
    QVERIFY(!right->isVisible());
    QVERIFY(!bottom->isVisible());
    QTRY_VERIFY(left->width() >= page.width() - 2);
    QCOMPARE(maxButton->iconType(), IconType::Restore);
    QCOMPARE(maxButton->accessibleName(), QStringLiteral("还原窗格"));

    const SessionNodeState maximized = page.layoutState();
    QVERIFY(maximized.isSplit);
    QCOMPARE(maximized.orientation, before.orientation);
    QCOMPARE(maximized.children.size(), before.children.size());
    QVERIFY(maximized.children.at(1).isSplit);
    QCOMPARE(maximized.children.at(1).orientation, before.children.at(1).orientation);
    QCOMPARE(maximized.sizes, before.sizes);
    QCOMPARE(maximized.children.at(1).sizes, before.children.at(1).sizes);

    page.focusPaneInDirection(Qt::RightArrow);
    QCOMPARE(page.activePane(), left);

    maxButton->click();
    QVERIFY(!page.isPaneMaximized());
    QVERIFY(page.maximizedPane() == nullptr);
    QVERIFY(left->isVisible());
    QVERIFY(right->isVisible());
    QVERIFY(bottom->isVisible());
    QCOMPARE(maxButton->iconType(), IconType::Maximize);
    QCOMPARE(maxButton->accessibleName(), QStringLiteral("最大化窗格"));
    QTRY_VERIFY(qAbs(left->width() - leftWidth) <= 2);
    QTRY_VERIFY(qAbs(right->width() - rightWidth) <= 2);
    QTRY_VERIFY(qAbs(bottom->height() - bottomHeight) <= 2);

    page.togglePaneMaximize(right);
    QVERIFY(page.isPaneMaximized());
    QCOMPARE(page.maximizedPane(), right);
    page.closePane(right);
    QVERIFY(!page.isPaneMaximized());
    QVERIFY(left->isVisible());
    QVERIFY(bottom->isVisible());
    QCOMPARE(page.panes().size(), 2);
    QVERIFY(!page.panes().contains(right));
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

void TestSplitPane::localPaneOpensCurrentDirectory()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    Pane pane(SessionRequest::local());
    pane.resize(600, 300);
    pane.show();
    QVERIFY(QTest::qWaitForWindowExposed(&pane));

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
    spec.workingDirectory = dir.path();
    spec.displayName = QStringLiteral("本地终端");
    QVERIFY(pane.startSession(spec));

    auto *button = pane.findChild<IconButton *>(
        QStringLiteral("paneOpenFolderButton"));
    QVERIFY(button);
    QTRY_VERIFY(button->isVisible() && button->isEnabled());
    // Wait until the forked child finishes chdir() before reading /proc/<pid>/cwd.
    QTRY_COMPARE(pane.view()->localWorkingDirectory(), QDir::cleanPath(dir.path()));
    QSignalSpy requests(&pane, &Pane::openLocalDirectoryRequested);
    button->click();
    QCOMPARE(requests.count(), 1);
    QCOMPARE(requests.takeFirst().at(0).toString(),
             QDir::cleanPath(dir.path()));
    pane.view()->stopSession();

    Pane remote(SessionRequest::ssh(QStringLiteral("unused")));
    auto *remoteButton = remote.findChild<IconButton *>(
        QStringLiteral("paneOpenFolderButton"));
    QVERIFY(remoteButton);
    QVERIFY(remoteButton->isHidden());
}

void TestSplitPane::sftpButtonTogglesPanel()
{
    Pane pane(SessionRequest::ssh(QStringLiteral("unused")));
    SftpLaunchSpec sftp;
    sftp.useSystemSftp = true;
    sftp.profile.host = QStringLiteral("localhost");
    pane.openSftpPanel(sftp);
    QPointer<SftpPanel> panel = pane.findChild<SftpPanel *>();
    QVERIFY(panel);

    QPushButton *button =
        pane.findChild<QPushButton *>(QStringLiteral("paneSftpButton"));
    QVERIFY(button);
    QVERIFY(button->property("panelOpen").toBool());

    QSignalSpy requests(&pane, &Pane::sftpRequested);
    button->click();
    QCOMPARE(requests.count(), 0);
    QVERIFY(!button->property("panelOpen").toBool());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(panel.isNull());

    button->click();
    QCOMPARE(requests.count(), 1);
}

void TestSplitPane::sftpOpenAnimatesSmoothly()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
#ifdef Q_OS_WIN
    const QString fakeSftp = testShellFixture();
#else
    const QString fakeSftp = dir.filePath(QStringLiteral("fake-sftp"));
    {
        QFile program(fakeSftp);
        QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
        program.write("#!/bin/sh\nsleep 5\n");
    }
    QVERIFY(QFile::setPermissions(fakeSftp, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                               | QFileDevice::ExeOwner));
#endif

    Pane pane(SessionRequest::ssh(QStringLiteral("unused")));
    pane.resize(1100, 600);
    pane.show();
    QVERIFY(QTest::qWaitForWindowExposed(&pane));

    SftpLaunchSpec sftp;
    sftp.useSystemSftp = true;
    sftp.profile.host = QStringLiteral("localhost");
    sftp.sftpProgram = fakeSftp;
    pane.openSftpPanel(sftp);

    QPointer<SftpPanel> panel = pane.findChild<SftpPanel *>();
    QVERIFY(panel);
    QPointer<QWidget> drawer = panel->parentWidget();
    QVERIFY(drawer);
    QVERIFY(panel->isVisible());
    // While sliding open, the inner panel keeps its final width inside a
    // narrower clipping drawer so toolbars do not squish.
    QVERIFY(panel->width() >= 380);
    QVERIFY(drawer->width() < panel->width());

    QTRY_VERIFY_WITH_TIMEOUT(drawer->width() >= 380 && drawer->width() == panel->width(), 2000);
    QVERIFY(panel->isVisible());

    // Clicking the status-bar button animates closing smoothly, keeping the
    // inner panel at full width while the drawer collapses to zero.
    QPushButton *button =
        pane.findChild<QPushButton *>(QStringLiteral("paneSftpButton"));
    QVERIFY(button);
    QVERIFY(button->property("panelOpen").toBool());
    button->click();
    QVERIFY(!button->property("panelOpen").toBool());
    QVERIFY(panel);
    QVERIFY(!panel->isEnabled());
    QTRY_VERIFY_WITH_TIMEOUT(!panel.isNull() && drawer->width() < panel->width(), 1000);

    // Re-opening mid-close reverses the animation on the same panel instance.
    pane.openSftpPanel(sftp);
    QCOMPARE(pane.findChild<SftpPanel *>(), panel.data());
    QVERIFY(button->property("panelOpen").toBool());
    QVERIFY(panel->isEnabled());
    QTRY_VERIFY_WITH_TIMEOUT(drawer->width() >= 380 && drawer->width() == panel->width(), 2000);

    // Closing to completion destroys both panel and drawer.
    button->click();
    QTRY_VERIFY_WITH_TIMEOUT(panel.isNull() && drawer.isNull(), 2000);

    // shutdownSftpPanel() mid-animation tears down both panel and drawer immediately.
    Pane interruptPane(SessionRequest::ssh(QStringLiteral("unused")));
    interruptPane.resize(1100, 600);
    interruptPane.show();
    QVERIFY(QTest::qWaitForWindowExposed(&interruptPane));
    interruptPane.openSftpPanel(sftp);
    QPointer<SftpPanel> interruptPanel = interruptPane.findChild<SftpPanel *>();
    QVERIFY(interruptPanel);
    QPointer<QWidget> interruptDrawer = interruptPanel->parentWidget();
    QVERIFY(interruptDrawer);
    interruptPane.shutdownSftpPanel();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(interruptPanel.isNull());
    QVERIFY(interruptDrawer.isNull());
}

#ifdef Q_OS_UNIX
void TestSplitPane::openTerminalAtSftpDirectory()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString binDir = dir.filePath(QStringLiteral("bin"));
    QVERIFY(QDir().mkpath(binDir));
    const QString inputLog = dir.filePath(QStringLiteral("ssh-input.log"));
    const QString fakeSsh = QDir(binDir).filePath(QStringLiteral("ssh"));
    {
        QFile program(fakeSsh);
        QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QString escapedLog = inputLog;
        escapedLog.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
        const QByteArray script = QByteArray(R"SCRIPT(#!/bin/sh
control=""
for arg in "$@"; do
    case "$arg" in
        *ControlPath=*)
            control=${arg#*ControlPath=}
            control=${control#\"}
            control=${control%\"}
            ;;
    esac
done
if [ -n "$control" ]; then
    : > "$control"
fi
printf 'fake ssh\n'
exec cat >> ')SCRIPT") + QFile::encodeName(escapedLog) + QByteArray("'\n");
        program.write(script);
    }
    QVERIFY(QFile::setPermissions(fakeSsh, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                             | QFileDevice::ExeOwner));
    const QString fakeSftp = QDir(binDir).filePath(QStringLiteral("sftp"));
    {
        QFile program(fakeSftp);
        QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
        program.write(R"SCRIPT(#!/bin/sh
while IFS= read -r command; do
    case "$command" in
        pwd) echo 'Remote working directory: /home/user' ;;
        ls\ -la*)
            cat <<'LIST'
-rw-r--r--    1 user  staff    10 Dec 15 21:56 /searchroot/alpha.txt
LIST
            ;;
        *) exit 1 ;;
    esac
done
)SCRIPT");
    }
    QVERIFY(QFile::setPermissions(fakeSftp, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                               | QFileDevice::ExeOwner));

    const QByteArray previousPath = qgetenv("PATH");
    const bool hadPath = qEnvironmentVariableIsSet("PATH");
    qputenv("PATH", QFile::encodeName(binDir) + ':' + previousPath);
    const auto restorePath = qScopeGuard([&]() {
        if (hadPath)
            qputenv("PATH", previousPath);
        else
            qunsetenv("PATH");
    });

    AppConfigData config;
    SshProfile profile;
    profile.id = QStringLiteral("remote-dir-profile");
    profile.name = QStringLiteral("Remote Dir");
    profile.host = QStringLiteral("127.0.0.1");
    profile.user = QStringLiteral("user");
    profile.backend = SshBackend::OpenSsh;
    profile.authMethod = SshAuthMethod::Auto;
    config.profiles.append(profile);
    ConfigStore::normalize(&config);

    MainWindow window(dir.filePath(QStringLiteral("config")), config, profile.id, false);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QTRY_VERIFY(window.findChild<TabPage *>());
    TabPage *sourcePage = window.findChild<TabPage *>();
    Pane *sourcePane = sourcePage ? sourcePage->activePane() : nullptr;
    QVERIFY(sourcePane);
    QVERIFY(sourcePane->request().remoteDirectory.isEmpty());

    SftpLaunchSpec sftp;
    sftp.useSystemSftp = true;
    sftp.profile.host = QStringLiteral("localhost");
    sftp.sftpProgram = fakeSftp;
    sftp.initialDirectory = QStringLiteral("/searchroot");
    sourcePane->openSftpPanel(sftp);
    SftpPanel *panel = sourcePane->findChild<SftpPanel *>();
    QVERIFY(panel);
    QTRY_COMPARE(sourcePane->view()->state(), TerminalView::State::Running);
    QPointer<SftpPanel> originalPanel(panel);
    IconButton *openTerminal = panel->findChild<IconButton *>(
        QStringLiteral("sftpOpenTerminalButton"));
    QVERIFY(openTerminal);
    QTRY_VERIFY(openTerminal->isVisible() && openTerminal->isEnabled());

    // Default toolbar action switches the live terminal directory in place
    // without creating a new tab or reopening the SFTP panel.
    openTerminal->click();
    auto readInputLog = [&]() -> QByteArray {
        QFile file(inputLog);
        if (!file.open(QIODevice::ReadOnly))
            return QByteArray();
        return file.readAll();
    };
    QTRY_VERIFY_WITH_TIMEOUT(
        readInputLog().contains("cd '/searchroot'"), 5000);
    QCOMPARE(window.findChildren<TabPage *>().size(), 1);
    QCOMPARE(sourcePane->findChild<SftpPanel *>(), originalPanel.data());
    QVERIFY(originalPanel && originalPanel->isVisible());

    // Explicit "open in new tab" opens a clean terminal tab without
    // spawning a second SFTP sidebar automatically.
    emit panel->openTerminalRequested(QStringLiteral("/searchroot"));

    auto findRemotePane = [&]() -> Pane * {
        for (Pane *pane : window.findChildren<Pane *>()) {
            if (pane->request().remoteDirectory == QStringLiteral("/searchroot"))
                return pane;
        }
        return nullptr;
    };
    Pane *remotePane = nullptr;
    QTRY_VERIFY((remotePane = findRemotePane()) != nullptr);
    QCOMPARE(remotePane->view()->launchSpec().initialInput,
             QStringLiteral("cd '/searchroot'\n"));
    QTRY_COMPARE(window.findChildren<TabPage *>().size(), 2);
    QCOMPARE(sourcePane->findChild<SftpPanel *>(), originalPanel.data());
    QCoreApplication::processEvents();
    QVERIFY(!remotePane->findChild<SftpPanel *>());

    // Manually opening SFTP in the new tab still lands in the recorded path.
    QPushButton *sftpButton =
        remotePane->findChild<QPushButton *>(QStringLiteral("paneSftpButton"));
    QVERIFY(sftpButton);
    QVERIFY(!sftpButton->property("panelOpen").toBool());
    sftpButton->click();
    SftpPanel *remoteSftp = nullptr;
    QTRY_VERIFY((remoteSftp = remotePane->findChild<SftpPanel *>()) != nullptr);
    QVERIFY(remoteSftp->isVisible());
    QTreeView *remoteTree =
        remoteSftp->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(remoteTree);
    auto hasAlpha = [](QTreeView *tree) {
        const QAbstractItemModel *model = tree->model();
        if (!model)
            return false;
        for (int i = 0; i < model->rowCount(); ++i) {
            if (model->index(i, 0).data().toString() == QStringLiteral("alpha.txt"))
                return true;
        }
        return false;
    };
    QTRY_VERIFY_WITH_TIMEOUT(hasAlpha(remoteTree), 5000);
    auto currentCrumbButton = [](SftpPanel *panel) -> QPushButton * {
        for (QPushButton *button : panel->findChildren<QPushButton *>()) {
            if (button->objectName() == QLatin1String("sftpCrumb")
                && button->property("current").toBool()) {
                return button;
            }
        }
        return nullptr;
    };
    QPushButton *currentCrumb = currentCrumbButton(remoteSftp);
    QVERIFY(currentCrumb);
    QVERIFY2(currentCrumb->toolTip().endsWith(QStringLiteral("/searchroot")),
             qPrintable(currentCrumb->toolTip()));

    QPointer<SftpPanel> reopenedPanel(remoteSftp);
    sftpButton->click();
    QTRY_VERIFY(reopenedPanel.isNull());
    QTRY_VERIFY(!sftpButton->property("panelOpen").toBool());
    sftpButton->click();
    QTRY_VERIFY((remoteSftp = remotePane->findChild<SftpPanel *>()) != nullptr);
    QVERIFY(remoteSftp->isVisible());
    remoteTree = remoteSftp->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(remoteTree);
    QTRY_VERIFY_WITH_TIMEOUT(hasAlpha(remoteTree), 5000);
    currentCrumb = currentCrumbButton(remoteSftp);
    QVERIFY(currentCrumb);
    QVERIFY2(currentCrumb->toolTip().endsWith(QStringLiteral("/searchroot")),
             qPrintable(currentCrumb->toolTip()));
    window.close();
}
#endif

void TestSplitPane::openSftpPanelNavigatesExistingPanel()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
#ifdef Q_OS_WIN
    const QString fakeSftp = testShellFixture();
#else
    const QString fakeSftp = dir.filePath(QStringLiteral("fake-sftp"));
    {
        QFile program(fakeSftp);
        QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
        program.write(R"SCRIPT(#!/bin/sh
while IFS= read -r line; do
    case "$line" in
        pwd)
            printf 'Remote working directory: /root\n'
            ;;
        ls\ -la*/var/log*)
            printf -- '-rw-r--r--    1 root  root   123 Dec 10 10:00 /var/log/syslog\n'
            ;;
        ls\ -la*/root*)
            printf 'drwxr-xr-x    2 root  root  4096 Dec 10 10:00 /root/go\n'
            ;;
        *) exit 1 ;;
    esac
done
)SCRIPT");
    }
    QVERIFY(QFile::setPermissions(fakeSftp, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                               | QFileDevice::ExeOwner));
#endif

    Pane pane(SessionRequest::ssh(QStringLiteral("p1")));
    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = fakeSftp;
    spec.initialDirectory = QStringLiteral("/root");
    pane.openSftpPanel(spec, true);
    QPointer<SftpPanel> panel = pane.findChild<SftpPanel *>();
    QVERIFY(panel);
    QTRY_COMPARE_WITH_TIMEOUT(panel->remoteDirectory(), QStringLiteral("/root"), 5000);

    spec.initialDirectory = QStringLiteral("/var/log");
    pane.openSftpPanel(spec, true);
    QCOMPARE(pane.findChild<SftpPanel *>(), panel.data());
    QTRY_COMPARE_WITH_TIMEOUT(panel->remoteDirectory(), QStringLiteral("/var/log"), 5000);

    // Calling again for the same directory is a no-op and keeps the panel alive.
    pane.openSftpPanel(spec, true);
    QCOMPARE(pane.findChild<SftpPanel *>(), panel.data());
    QCOMPARE(panel->remoteDirectory(), QStringLiteral("/var/log"));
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
    local.program = testShell();
#ifdef Q_OS_WIN
    local.args = QStringList{QStringLiteral("/c"), QStringLiteral("exit")};
#else
    local.args = QStringList{QStringLiteral("-c"), QStringLiteral("exit")};
#endif
    local.displayName = QStringLiteral("local");
    local.isLocal = true;
    pane.startSession(local);
    QVERIFY(panel && panel->isShuttingDown());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(panel.isNull());
}

#ifdef Q_OS_UNIX
void TestSplitPane::reconnectKeepsSftpPanelForSameEndpoint()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString fakeSsh = dir.filePath(QStringLiteral("ssh-keep-sftp"));
    {
        QFile program(fakeSsh);
        QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
        program.write(R"SCRIPT(#!/bin/sh
: > "$ZETTY_TEST_SOCKET"
printf 'fake ssh output\n'
sleep 5
)SCRIPT");
    }
    QVERIFY(QFile::setPermissions(fakeSsh, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                            | QFileDevice::ExeOwner));
    const QString fakeSftp = dir.filePath(QStringLiteral("sftp-keep"));
    {
        QFile program(fakeSftp);
        QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
        program.write("#!/bin/sh\nsleep 30\n");
    }
    QVERIFY(QFile::setPermissions(fakeSftp, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                             | QFileDevice::ExeOwner));

    Pane pane(SessionRequest::ssh(QStringLiteral("unused")));
    SftpLaunchSpec sftp;
    sftp.useSystemSftp = true;
    sftp.profile.host = QStringLiteral("127.0.0.1");
    sftp.profile.user = QStringLiteral("user");
    sftp.profile.port = 22;
    sftp.sftpProgram = fakeSftp;
    sftp.autoReconnect = true;
    pane.openSftpPanel(sftp);
    SftpPanel *panel = pane.findChild<SftpPanel *>();
    QVERIFY(panel);
    QPointer<SftpPanel> guard(panel);

    LaunchSpec launch =
        fakeOpenSshLaunchSpec(fakeSsh, dir.filePath(QStringLiteral("keep.sock")));
    launch.sshProfile.host = QStringLiteral("127.0.0.1");
    launch.sshProfile.user = QStringLiteral("user");
    launch.sshProfile.port = 22;
    QSignalSpy established(pane.view(), &TerminalView::sessionEstablished);
    QVERIFY(pane.startSession(launch));
    QTRY_COMPARE_WITH_TIMEOUT(established.count(), 1, 5000);
    QVERIFY(guard && !guard->isShuttingDown());
    QCOMPARE(pane.findChild<SftpPanel *>(), guard.data());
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
    local.program = testShell();
#ifdef Q_OS_WIN
    local.args = QStringList{QStringLiteral("/c"), QStringLiteral("exit")};
#else
    local.args = QStringList{QStringLiteral("-c"), QStringLiteral("exit")};
#endif
    local.displayName = QStringLiteral("local");
    local.isLocal = true;
    pane.startSession(local);

    QVERIFY(panel && panel->isShuttingDown());
    QTRY_VERIFY(::kill(static_cast<pid_t>(pid), 0) != 0);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(panel.isNull());
}

void TestSplitPane::closeWaitsForPendingSftpCleanup()
{
    QTemporaryDir transferDir;
    QVERIFY(transferDir.isValid());
    const QString markerPath = transferDir.filePath(QStringLiteral("close-marker"));
    const QString programPath = transferDir.filePath(QStringLiteral("fake-sftp-close"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
while IFS= read -r command; do
    case "$command" in
        pwd)
            echo 'Remote working directory: /home/user'
            ;;
        put\ -p*)
            temp=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"[^"]*" "([^"]*)"$/\1/')
            printf 'partial' > "$temp"
            printf 'put-started %s\n' "$temp" >> '@MARKER@'
            exec sleep 30
            ;;
        -rm*)
            temp=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)"$/\1/')
            sleep 0.3
            rm -f "$temp"
            printf 'cleanup-ran\n' >> '@MARKER@'
            ;;
        *)
            ;;
    esac
done
)SCRIPT");
    script.replace(QStringLiteral("@MARKER@"), markerPath);
    program.write(script.toUtf8());
    program.close();
    QVERIFY(program.setPermissions(QFile::ReadOwner | QFile::ExeOwner));

    const QString source = transferDir.filePath(QStringLiteral("source.txt"));
    {
        QFile file(source);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("close-test");
    }
    const QString target = transferDir.filePath(QStringLiteral("target.txt"));

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = programPath;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE(ready.count(), 1);
    client->uploadFile(source, target, false);
    QTRY_VERIFY_WITH_TIMEOUT(fileContents(markerPath).contains("put-started"), 10000);

    QString remoteTemp;
    for (const QString &line : QString::fromUtf8(fileContents(markerPath)).split(QLatin1Char('\n'))) {
        if (line.startsWith(QStringLiteral("put-started "))) {
            remoteTemp = line.mid(QStringLiteral("put-started ").size());
            break;
        }
    }
    QVERIFY(!remoteTemp.isEmpty());
    QVERIFY(QFileInfo::exists(remoteTemp));
    client->stop();
    QVERIFY(pendingRemoteCleanupCount() > 0);
    QVERIFY(QFileInfo::exists(remoteTemp));

    QTemporaryDir configDir;
    QVERIFY(configDir.isValid());
    AppConfigData config;
    config.terminal.shell = testShell();
    MainWindow window(configDir.path(), config, {}, false);
    QVERIFY(pendingRemoteCleanupCount() > 0);
    QVERIFY(!fileContents(markerPath).contains("cleanup-ran"));
    bool promptDelivered = false;
    SshPromptResponse promptResponse;
    QTimer::singleShot(0, &window, [&]() {
        SshPromptRequest prompt;
        prompt.type = SshPromptRequest::Type::Password;
        prompt.host = QStringLiteral("127.0.0.1");
        prompt.user = QStringLiteral("user");
        promptResponse = window.handleSshPrompt(prompt);
        promptDelivered = true;
    });
    window.close();
    QVERIFY(!QFileInfo::exists(remoteTemp));
    QVERIFY(fileContents(markerPath).contains("cleanup-ran"));
    QCOMPARE(pendingRemoteCleanupCount(), 0);
    QVERIFY(promptDelivered);
    QVERIFY(!promptResponse.accepted);
}

void TestSplitPane::closeCleanupWaitUsesSharedDeadline()
{
    QTemporaryDir transferDir;
    QVERIFY(transferDir.isValid());
    const QString markerPath = transferDir.filePath(QStringLiteral("timeout-marker"));
    const QString programPath = transferDir.filePath(QStringLiteral("fake-sftp-timeout"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
while IFS= read -r command; do
    case "$command" in
        pwd)
            echo 'Remote working directory: /home/user'
            ;;
        put\ -p*)
            temp=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"[^"]*" "([^"]*)"$/\1/')
            printf 'partial' > "$temp"
            printf 'put-started %s\n' "$temp" >> '@MARKER@'
            exec sleep 30
            ;;
        -rm*)
            temp=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)"$/\1/')
            sleep 3
            rm -f "$temp"
            printf 'cleanup-ran\n' >> '@MARKER@'
            ;;
        *)
            ;;
    esac
done
)SCRIPT");
    script.replace(QStringLiteral("@MARKER@"), markerPath);
    program.write(script.toUtf8());
    program.close();
    QVERIFY(program.setPermissions(QFile::ReadOwner | QFile::ExeOwner));

    const QString source = transferDir.filePath(QStringLiteral("source.txt"));
    {
        QFile file(source);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("timeout-test");
    }
    const QString target = transferDir.filePath(QStringLiteral("target.txt"));

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = programPath;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE(ready.count(), 1);
    client->uploadFile(source, target, false);
    QTRY_VERIFY_WITH_TIMEOUT(fileContents(markerPath).contains("put-started"), 10000);

    QString remoteTemp;
    for (const QString &line : QString::fromUtf8(fileContents(markerPath)).split(QLatin1Char('\n'))) {
        if (line.startsWith(QStringLiteral("put-started "))) {
            remoteTemp = line.mid(QStringLiteral("put-started ").size());
            break;
        }
    }
    QVERIFY(!remoteTemp.isEmpty());
    client->stop();

    QTemporaryDir configDir;
    QVERIFY(configDir.isValid());
    AppConfigData config;
    config.terminal.shell = testShell();
    MainWindow window(configDir.path(), config, {}, false);
    QVERIFY(pendingRemoteCleanupCount() > 0);
    QElapsedTimer firstCall;
    firstCall.start();
    window.close();
    QVERIFY2(pendingRemoteCleanupCount() > 0,
             "测试清理进程应在关窗窗口结束时仍在运行");
    QVERIFY(firstCall.elapsed() < 3000);

    // The post-exec fallback must use the same deadline as closeEvent rather
    // than starting a second full cleanup window.
    QElapsedTimer secondCall;
    secondCall.start();
    window.shutdownSftpForExit();
    QVERIFY2(secondCall.elapsed() < 500,
             "退出兜底等待不应重新获得完整的清理窗口");
    QTRY_VERIFY_WITH_TIMEOUT(pendingRemoteCleanupCount() == 0, 6000);
    QVERIFY(!QFileInfo::exists(remoteTemp));
    QVERIFY(fileContents(markerPath).contains("cleanup-ran"));
}

void TestSplitPane::closeWaitsForMultipleActiveTransfers()
{
    QTemporaryDir root;
    QVERIFY(root.isValid());

    AppConfigData config;
    config.terminal.shell = testShell();
    config.session.restoreOnStartup = true;
    config.session.autoReconnectSsh = false;
    SshProfile profile;
    profile.id = QStringLiteral("multi-pane-sftp");
    profile.name = QStringLiteral("多窗格 SFTP");
    profile.host = QStringLiteral("127.0.0.1");
    profile.user = QStringLiteral("user");
    profile.backend = SshBackend::OpenSsh;
    config.profiles.append(profile);
    for (int i = 0; i < 3; ++i) {
        SessionTabState tab;
        tab.root.request = SessionRequest::ssh(profile.id);
        config.savedSession.tabs.append(tab);
    }
    config.savedSession.activeTab = 0;

    QTemporaryDir configDir;
    QVERIFY(configDir.isValid());
    MainWindow window(configDir.path(), config, {}, true);
    QTRY_VERIFY_WITH_TIMEOUT(window.findChildren<Pane *>().size() == 3, 5000);
    const QList<Pane *> panes = window.findChildren<Pane *>();
    QCOMPARE(panes.size(), 3);

    QVector<QString> markers;
    QVector<QString> remoteTemps;
    for (int i = 0; i < panes.size(); ++i) {
        const QString clientDir = root.filePath(QStringLiteral("client-%1").arg(i));
        QVERIFY(QDir().mkpath(clientDir));
        const QString programPath = clientDir + QStringLiteral("/fake-sftp");
        const QString markerPath = clientDir + QStringLiteral("/marker");
        QFile program(programPath);
        QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
while IFS= read -r command; do
    case "$command" in
        pwd)
            echo 'Remote working directory: /home/user'
            ;;
        ls*)
            ;;
        put\ -p*)
            temp=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"[^"]*" "([^"]*)"$/\1/')
            printf 'partial' > "$temp"
            printf 'put-started %s\n' "$temp" >> '@MARKER@'
            exec sleep 30
            ;;
        -rm*)
            temp=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)"$/\1/')
            rm -f "$temp"
            printf 'cleanup-ran\n' >> '@MARKER@'
            ;;
        *)
            ;;
    esac
done
)SCRIPT");
        script.replace(QStringLiteral("@MARKER@"), markerPath);
        program.write(script.toUtf8());
        program.close();
        QVERIFY(program.setPermissions(QFile::ReadOwner | QFile::ExeOwner));

        const QString source = clientDir + QStringLiteral("/source.txt");
        {
            QFile file(source);
            QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
            file.write("active-transfer");
        }
        const QString target = clientDir + QStringLiteral("/target.txt");

        SftpLaunchSpec spec;
        spec.useSystemSftp = true;
        spec.profile.host = QStringLiteral("localhost");
        spec.sftpProgram = programPath;
        panes.at(i)->openSftpPanel(spec);
        SftpPanel *panel = panes.at(i)->findChild<SftpPanel *>();
        QVERIFY(panel);
        SftpClient *client = panel->findChild<SftpClient *>();
        QVERIFY(client);
        QSignalSpy ready(client, &SftpClient::ready);
        QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 10000);
        client->uploadFile(source, target, false);
        QTRY_VERIFY_WITH_TIMEOUT(fileContents(markerPath).contains("put-started"), 10000);
        markers.append(markerPath);
        const QString markerText = QString::fromUtf8(fileContents(markerPath));
        const int lineEnd = markerText.indexOf(QLatin1Char('\n'));
        const QString prefix = QStringLiteral("put-started ");
        QVERIFY(lineEnd > prefix.size());
        QVERIFY(markerText.startsWith(prefix));
        const QString remoteTemp = markerText.mid(prefix.size(), lineEnd - prefix.size());
        QVERIFY(QFileInfo::exists(remoteTemp));
        remoteTemps.append(remoteTemp);
    }

    QElapsedTimer elapsed;
    elapsed.start();
    window.close();
    const qint64 closeMs = elapsed.elapsed();
    QVERIFY2(closeMs < 2000, qPrintable(QStringLiteral("关窗耗时 %1 ms").arg(closeMs)));
    QCOMPARE(pendingRemoteCleanupCount(), 0);
    for (int i = 0; i < markers.size(); ++i) {
        QVERIFY(fileContents(markers.at(i)).contains("cleanup-ran"));
        QVERIFY(!QFileInfo::exists(remoteTemps.at(i)));
    }
}

void TestSplitPane::opensshStaysStartingUntilControlSocket()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString programPath = dir.filePath(QStringLiteral("fake-ssh"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    program.write(R"SCRIPT(#!/bin/sh
echo preauth-output
: > "$ZETTY_TEST_READY"
while [ ! -f "$ZETTY_TEST_RELEASE" ]; do
    sleep 0.05
done
: > "$ZETTY_TEST_SOCKET"
sleep 30
)SCRIPT");
    program.close();
    QVERIFY(program.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                   | QFileDevice::ExeOwner));

    const QString readyPath = dir.filePath(QStringLiteral("ready"));
    const QString releasePath = dir.filePath(QStringLiteral("release"));
    const QString socketPath = dir.filePath(QStringLiteral("control.sock"));
    LaunchSpec spec;
    spec.backend = LaunchBackend::Process;
    spec.program = programPath;
    spec.isLocal = false;
    spec.hasSshSnapshot = true;
    spec.sshControlPath = socketPath;
    spec.displayName = QStringLiteral("SSH 会话");
    spec.args << QStringLiteral("-o") << QStringLiteral("ControlMaster=auto")
              << QStringLiteral("-o") << (QStringLiteral("ControlPath=") + socketPath);
    spec.environment.insert(QStringLiteral("ZETTY_TEST_READY"), readyPath);
    spec.environment.insert(QStringLiteral("ZETTY_TEST_RELEASE"), releasePath);
    spec.environment.insert(QStringLiteral("ZETTY_TEST_SOCKET"), socketPath);

    TerminalView view;
    view.resize(640, 400);
    view.show();
    QVERIFY(view.startSession(spec));
    QCOMPARE(view.state(), TerminalView::State::Starting);
    QVERIFY(view.connectionStatusText().contains(QStringLiteral("正在连接")));
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(readyPath), 5000);
    QTest::qWait(150);
    QCOMPARE(view.state(), TerminalView::State::Starting);
    {
        QFile release(releasePath);
        QVERIFY(release.open(QIODevice::WriteOnly | QIODevice::Truncate));
    }
    QTRY_COMPARE_WITH_TIMEOUT(view.state(), TerminalView::State::Running, 5000);
    QVERIFY(view.connectionStatusText().isEmpty());
    view.stopSession();
}

void TestSplitPane::opensshWithoutControlMasterReportsUnknown()
{
    const QString sshdPath = QString::fromLocal8Bit(qgetenv("ZETTY_TEST_SSHD"));
    if (sshdPath.isEmpty())
        QSKIP("设置 ZETTY_TEST_SSHD 后运行真实 OpenSSH 终端测试");
    const QString ssh = QStandardPaths::findExecutable(QStringLiteral("ssh"));
    if (ssh.isEmpty())
        QSKIP("未找到 ssh 客户端");
    if (QStandardPaths::findExecutable(QStringLiteral("ssh-keygen")).isEmpty())
        QSKIP("未找到 ssh-keygen");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    auto runKeygen = [&](const QStringList &args) {
        QProcess keygen;
        keygen.start(QStringLiteral("ssh-keygen"), args);
        return keygen.waitForFinished(15000) && keygen.exitStatus() == QProcess::NormalExit
            && keygen.exitCode() == 0;
    };
    QVERIFY(runKeygen({QStringLiteral("-q"), QStringLiteral("-t"), QStringLiteral("ed25519"),
                       QStringLiteral("-N"), QString(), QStringLiteral("-f"),
                       dir.filePath(QStringLiteral("host_ed25519"))}));
    QVERIFY(runKeygen({QStringLiteral("-q"), QStringLiteral("-t"), QStringLiteral("rsa"),
                       QStringLiteral("-b"), QStringLiteral("2048"), QStringLiteral("-m"),
                       QStringLiteral("PEM"), QStringLiteral("-N"), QString(),
                       QStringLiteral("-f"), dir.filePath(QStringLiteral("id_rsa"))}));
    QVERIFY(QFile::copy(dir.filePath(QStringLiteral("id_rsa.pub")),
                        dir.filePath(QStringLiteral("authorized_keys"))));
    QVERIFY(QFile::setPermissions(dir.filePath(QStringLiteral("authorized_keys")),
                                  QFileDevice::ReadOwner | QFileDevice::WriteOwner));

    const int port = reserveLocalPort();
    QVERIFY(port > 0);
    const QString sshdConfig = dir.filePath(QStringLiteral("sshd_config"));
    {
        QFile config(sshdConfig);
        QVERIFY(config.open(QIODevice::WriteOnly | QIODevice::Truncate));
        config.write(QStringLiteral(
                         "Port %1\n"
                         "ListenAddress 127.0.0.1\n"
                         "HostKey %2\n"
                         "PidFile %3\n"
                         "AuthorizedKeysFile %4\n"
                         "StrictModes no\n"
                         "UsePAM no\n"
                         "PasswordAuthentication no\n"
                         "KbdInteractiveAuthentication no\n"
                         "PubkeyAuthentication yes\n"
                         "AllowTcpForwarding yes\n"
                         "Subsystem sftp internal-sftp\n"
                         "LogLevel ERROR\n")
                         .arg(port)
                         .arg(dir.filePath(QStringLiteral("host_ed25519")))
                         .arg(dir.filePath(QStringLiteral("sshd.pid")))
                         .arg(dir.filePath(QStringLiteral("authorized_keys")))
                         .toUtf8());
    }

    QProcess sshd;
    sshd.setProcessChannelMode(QProcess::MergedChannels);
    sshd.start(sshdPath, QStringList{QStringLiteral("-D"), QStringLiteral("-e"),
                                     QStringLiteral("-f"), sshdConfig});
    QVERIFY(sshd.waitForStarted(3000));
    const auto stopSshd = qScopeGuard([&]() {
        if (sshd.state() != QProcess::NotRunning) {
            sshd.kill();
            sshd.waitForFinished(1000);
        }
    });
    QElapsedTimer startup;
    startup.start();
    bool accepting = false;
    while (startup.elapsed() < 5000 && sshd.state() != QProcess::NotRunning) {
        if (portAcceptsConnections(port)) {
            accepting = true;
            break;
        }
        QTest::qWait(50);
    }
    if (!accepting) {
        qWarning("test_splitpane sshd failed (state=%d exit=%d): %s",
                 static_cast<int>(sshd.state()), sshd.exitCode(),
                 sshd.readAll().constData());
    }
    QVERIFY2(accepting, "测试用 sshd 未开始监听");

    const QString knownHosts = dir.filePath(QStringLiteral("known_hosts"));
    {
        QFile pub(dir.filePath(QStringLiteral("host_ed25519.pub")));
        QVERIFY(pub.open(QIODevice::ReadOnly));
        const QStringList raw = QString::fromLatin1(pub.readAll()).split(
            QRegularExpression(QStringLiteral("\\s+")));
        QStringList parts;
        for (const QString &part : raw) {
            if (!part.isEmpty())
                parts.append(part);
        }
        QVERIFY(parts.size() >= 2);
        QFile known(knownHosts);
        QVERIFY(known.open(QIODevice::WriteOnly | QIODevice::Truncate));
        known.write(QStringLiteral("[127.0.0.1]:%1 %2 %3\n")
                        .arg(port)
                        .arg(parts.at(0), parts.at(1))
                        .toUtf8());
    }

    SshProfile profile;
    profile.id = QStringLiteral("local-openssh-no-master");
    profile.name = QStringLiteral("本地 OpenSSH");
    profile.host = QStringLiteral("127.0.0.1");
    QString userName = QString::fromLocal8Bit(qgetenv("USER"));
    if (userName.isEmpty())
        userName = QString::fromLocal8Bit(qgetenv("LOGNAME"));
    profile.user = userName;
    profile.port = port;
    profile.identityFile = dir.filePath(QStringLiteral("id_rsa"));
    profile.backend = SshBackend::OpenSsh;
    profile.authMethod = SshAuthMethod::PublicKey;
    profile.extraArgs = QStringLiteral(
        "-T -o BatchMode=yes -o StrictHostKeyChecking=yes "
        "-o GlobalKnownHostsFile=/dev/null -o ControlMaster=no");

    SshSettings settings;
    settings.connectTimeout = 8;
    settings.keepAlive = false;
    SshBuildOptions options;
    options.inheritOpenSshConfig = false;
    options.controlPath = dir.filePath(QStringLiteral("control.sock"));
    options.knownHostsPath = knownHosts;
    const SshBuildResult build = SshCommandBuilder::build(
        profile, {}, settings, ssh, options);
    QVERIFY2(build.ok, qPrintable(build.error));
    QVERIFY(!build.usesConfigFile);
    QCOMPARE(SshCommandBuilder::effectiveControlSharing(build.args).state,
             SshControlSharing::Disabled);

    LaunchSpec spec;
    spec.backend = LaunchBackend::Process;
    spec.program = ssh;
    spec.args = build.args;
    spec.isLocal = false;
    spec.hasSshSnapshot = true;
    spec.sshProfile = profile;
    spec.sshControlPath = options.controlPath;
    spec.displayName = QStringLiteral("无连接共享");
    spec.environment.insert(QStringLiteral("TERM"), QStringLiteral("xterm-256color"));

    TerminalView view;
    view.resize(640, 400);
    view.show();
    QVERIFY(view.startSession(spec));
    QCOMPARE(view.state(), TerminalView::State::Unknown);
    QVERIFY(view.connectionStatusText().contains(QStringLiteral("未启用连接共享")));
    QVERIFY(!QFileInfo::exists(options.controlPath));
    QTest::qWait(800);
    QCOMPARE(view.state(), TerminalView::State::Unknown);
    QVERIFY(!QFileInfo::exists(options.controlPath));
    view.stopSession();

    SshProfile pathNoneProfile = profile;
    pathNoneProfile.extraArgs = QStringLiteral(
        "-T -o BatchMode=yes -o StrictHostKeyChecking=yes "
        "-o GlobalKnownHostsFile=/dev/null -o ControlPath=none");
    const SshBuildResult pathNoneBuild = SshCommandBuilder::build(
        pathNoneProfile, {}, settings, ssh, options);
    QVERIFY2(pathNoneBuild.ok, qPrintable(pathNoneBuild.error));
    QCOMPARE(SshCommandBuilder::effectiveControlSharing(pathNoneBuild.args).state,
             SshControlSharing::Unknown);

    LaunchSpec pathNoneSpec;
    pathNoneSpec.backend = LaunchBackend::Process;
    pathNoneSpec.program = ssh;
    pathNoneSpec.args = pathNoneBuild.args;
    pathNoneSpec.isLocal = false;
    pathNoneSpec.hasSshSnapshot = true;
    pathNoneSpec.sshProfile = pathNoneProfile;
    pathNoneSpec.sshControlPath = options.controlPath;
    pathNoneSpec.displayName = QStringLiteral("无控制路径");
    pathNoneSpec.environment.insert(QStringLiteral("TERM"), QStringLiteral("xterm-256color"));

    TerminalView pathNoneView;
    pathNoneView.resize(640, 400);
    pathNoneView.show();
    QVERIFY(pathNoneView.startSession(pathNoneSpec));
    QCOMPARE(pathNoneView.state(), TerminalView::State::Unknown);
    QVERIFY(pathNoneView.connectionStatusText().contains(QStringLiteral("无法确认连接共享")));
    QTest::qWait(800);
    QCOMPARE(pathNoneView.state(), TerminalView::State::Unknown);
    QVERIFY(!QFileInfo::exists(options.controlPath));
    pathNoneView.stopSession();

    SshProfile sharedProfile = profile;
    sharedProfile.extraArgs = QStringLiteral(
        "-T -o BatchMode=yes -o StrictHostKeyChecking=yes "
        "-o GlobalKnownHostsFile=/dev/null -o ControlPersist=no");
    const SshBuildResult sharedBuild = SshCommandBuilder::build(
        sharedProfile, {}, settings, ssh, options);
    QVERIFY2(sharedBuild.ok, qPrintable(sharedBuild.error));
    const SshControlSharingInfo sharedInfo =
        SshCommandBuilder::effectiveControlSharing(sharedBuild.args);
    QCOMPARE(sharedInfo.state, SshControlSharing::Expected);
    QCOMPARE(sharedInfo.controlPath, options.controlPath);

    LaunchSpec sharedSpec;
    sharedSpec.backend = LaunchBackend::Process;
    sharedSpec.program = ssh;
    sharedSpec.args = sharedBuild.args;
    sharedSpec.isLocal = false;
    sharedSpec.hasSshSnapshot = true;
    sharedSpec.sshProfile = sharedProfile;
    sharedSpec.sshControlPath = options.controlPath;
    sharedSpec.displayName = QStringLiteral("共享连接");
    sharedSpec.environment.insert(QStringLiteral("TERM"), QStringLiteral("xterm-256color"));

    TerminalView sharedView;
    sharedView.resize(640, 400);
    sharedView.show();
    QSignalSpy sharedEstablished(&sharedView, &TerminalView::sessionEstablished);
    QVERIFY(sharedView.startSession(sharedSpec));
    QCOMPARE(sharedView.state(), TerminalView::State::Starting);
    QTRY_COMPARE_WITH_TIMEOUT(sharedView.state(), TerminalView::State::Running, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(sharedEstablished.count(), 1, 5000);
    QVERIFY(QFileInfo::exists(options.controlPath));
    sharedView.stopSession();
    QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(options.controlPath), 5000);
}

void TestSplitPane::initialInputRunsAfterSessionEstablished()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString capturePath = dir.filePath(QStringLiteral("initial-input"));
    const QString programPath = dir.filePath(QStringLiteral("initial-input-ssh"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    program.write(R"SCRIPT(#!/bin/sh
: > "$ZETTY_TEST_SOCKET"
printf 'fake ssh output\n'
IFS= read -r line
printf '%s\n' "$line" > "$ZETTY_TEST_CAPTURE"
sleep 0.2
)SCRIPT");
    program.close();
    QVERIFY(program.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                   | QFileDevice::ExeOwner));

    const QString socketPath = dir.filePath(QStringLiteral("initial.sock"));
    TerminalView view;
    view.resize(640, 400);
    view.show();
    QSignalSpy established(&view, &TerminalView::sessionEstablished);
    LaunchSpec spec = fakeOpenSshLaunchSpec(programPath, socketPath);
    spec.environment.insert(QStringLiteral("ZETTY_TEST_CAPTURE"), capturePath);
    spec.initialInput = QStringLiteral("cd '/srv/it'\\''s data'\n");
    QVERIFY(view.startSession(spec));
    QTRY_COMPARE_WITH_TIMEOUT(established.count(), 1, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(capturePath), 5000);
    QCOMPARE(fileContents(capturePath),
             QByteArrayLiteral("cd '/srv/it'\\''s data'\n"));
}

void TestSplitPane::autoReconnectSignalsFollowSshExit()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    auto makeScript = [&](const QString &name, bool createSocket, int exitCode) {
        const QString path = dir.filePath(name);
        QFile program(path);
        if (!program.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return QString();
        QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
if [ "@CREATE@" = "1" ]; then
    : > "$ZETTY_TEST_SOCKET"
fi
printf 'fake ssh output\n'
sleep 0.4
exit @CODE@
)SCRIPT");
        script.replace(QStringLiteral("@CREATE@"), createSocket ? QStringLiteral("1")
                                                                 : QStringLiteral("0"));
        script.replace(QStringLiteral("@CODE@"), QString::number(exitCode));
        program.write(script.toUtf8());
        program.close();
        if (!program.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                    | QFileDevice::ExeOwner)) {
            return QString();
        }
        return path;
    };

    {
        const QString socket = dir.filePath(QStringLiteral("unexpected.sock"));
        const QString program = makeScript(QStringLiteral("unexpected-ssh"), true, 255);
        QVERIFY(!program.isEmpty());
        TerminalView view;
        view.resize(640, 400);
        view.show();
        QSignalSpy established(&view, &TerminalView::sessionEstablished);
        QSignalSpy ended(&view, &TerminalView::sessionEndedUnexpectedly);
        QVERIFY(view.startSession(fakeOpenSshLaunchSpec(program, socket)));
        QTRY_COMPARE_WITH_TIMEOUT(view.state(), TerminalView::State::Running, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(established.count(), 1, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(view.state(), TerminalView::State::Exited, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 5000);
        QVERIFY(ended.at(0).at(0).toBool());
    }
    {
        const QString socket = dir.filePath(QStringLiteral("normal.sock"));
        const QString program = makeScript(QStringLiteral("normal-ssh"), true, 0);
        QVERIFY(!program.isEmpty());
        TerminalView view;
        view.resize(640, 400);
        view.show();
        QSignalSpy established(&view, &TerminalView::sessionEstablished);
        QSignalSpy ended(&view, &TerminalView::sessionEndedUnexpectedly);
        QVERIFY(view.startSession(fakeOpenSshLaunchSpec(program, socket)));
        QTRY_COMPARE_WITH_TIMEOUT(view.state(), TerminalView::State::Running, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(established.count(), 1, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(view.state(), TerminalView::State::Exited, 5000);
        QTest::qWait(100);
        QCOMPARE(ended.count(), 0);
    }
    {
        const QString socket = dir.filePath(QStringLiteral("command-ssh.sock"));
        const QString program = makeScript(QStringLiteral("command-ssh"), true, 255);
        QVERIFY(!program.isEmpty());
        TerminalView view;
        view.resize(640, 400);
        view.show();
        QSignalSpy established(&view, &TerminalView::sessionEstablished);
        QSignalSpy ended(&view, &TerminalView::sessionEndedUnexpectedly);
        LaunchSpec spec = fakeOpenSshLaunchSpec(program, socket);
        spec.sshProfile.remoteCommand = QStringLiteral("uname -a");
        QVERIFY(view.startSession(spec));
        QTRY_COMPARE_WITH_TIMEOUT(view.state(), TerminalView::State::Running, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(established.count(), 1, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(view.state(), TerminalView::State::Exited, 5000);
        QTest::qWait(100);
        QCOMPARE(ended.count(), 0);
    }
    {
        const QString socket = dir.filePath(QStringLiteral("preauth.sock"));
        const QString program = makeScript(QStringLiteral("preauth-ssh"), false, 255);
        QVERIFY(!program.isEmpty());
        TerminalView view;
        view.resize(640, 400);
        view.show();
        QSignalSpy established(&view, &TerminalView::sessionEstablished);
        QSignalSpy ended(&view, &TerminalView::sessionEndedUnexpectedly);
        QVERIFY(view.startSession(fakeOpenSshLaunchSpec(program, socket)));
        QTRY_COMPARE_WITH_TIMEOUT(view.state(), TerminalView::State::Exited, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 5000);
        QVERIFY(!ended.at(0).at(0).toBool());
        QCOMPARE(established.count(), 0);
        QCOMPARE(view.state(), TerminalView::State::Exited);
    }
}

void TestSplitPane::autoReconnectsSshAfterUnexpectedExit()
{
    QTemporaryDir fakeDir;
    QVERIFY(fakeDir.isValid());
    const QString countPath = fakeDir.filePath(QStringLiteral("invocations"));
    const QString binDir =
        writeAutoReconnectFakeSsh(fakeDir.path(), countPath, 3);
    QVERIFY(!binDir.isEmpty());
    const QString fakeSsh = QDir(binDir).filePath(QStringLiteral("ssh"));

    const QByteArray previousPath = qgetenv("PATH");
    const bool hadPath = qEnvironmentVariableIsSet("PATH");
    qputenv("PATH", QFile::encodeName(binDir) + ':' + previousPath);
    const auto restorePath = qScopeGuard([&]() {
        if (hadPath)
            qputenv("PATH", previousPath);
        else
            qunsetenv("PATH");
    });
    QCOMPARE(QFileInfo(QStandardPaths::findExecutable(QStringLiteral("ssh"))).absoluteFilePath(),
             QFileInfo(fakeSsh).absoluteFilePath());

    AppConfigData config;
    config.terminal.shell = testShell();
    config.session.restoreOnStartup = true;
    config.session.autoReconnectSsh = true;
    config.session.autoReconnectOnDisconnect = true;
    config.session.reconnectAttempts = 3;
    config.session.reconnectInterval = 1;
    SshProfile profile;
    profile.id = QStringLiteral("auto-reconnect");
    profile.name = QStringLiteral("自动重连");
    profile.host = QStringLiteral("fake.example.com");
    profile.user = QStringLiteral("tester");
    profile.port = 2222;
    profile.backend = SshBackend::OpenSsh;
    config.profiles.append(profile);
    SessionTabState saved;
    saved.root.request = SessionRequest::ssh(profile.id);
    config.savedSession.tabs.append(saved);

    QTemporaryDir configDir;
    QVERIFY(configDir.isValid());
    MainWindow window(configDir.path(), config, {}, true);
    window.show();
    Pane *pane = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT((pane = window.findChild<Pane *>()) != nullptr, 5000);
    QVERIFY(pane);
    QTRY_VERIFY_WITH_TIMEOUT(fileContents(countPath).trimmed().toInt() >= 2, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(
        pane->view()->autoReconnectStatus().contains(QStringLiteral("自动重连中")), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(
        fileContents(countPath).trimmed().toInt() >= 3
            && pane->view()->state() == TerminalView::State::Running,
        15000);
    QCOMPARE(fileContents(countPath).trimmed().toInt(), 3);
    QTRY_VERIFY_WITH_TIMEOUT(pane->view()->autoReconnectStatus().isEmpty(), 5000);
    QTest::qWait(500);
    QCOMPARE(fileContents(countPath).trimmed().toInt(), 3);
    window.close();
}

void TestSplitPane::autoReconnectStopsAtAttemptLimit()
{
    QTemporaryDir fakeDir;
    QVERIFY(fakeDir.isValid());
    const QString countPath = fakeDir.filePath(QStringLiteral("invocations"));
    const QString binDir =
        writeAutoReconnectFakeSsh(fakeDir.path(), countPath, 99);
    QVERIFY(!binDir.isEmpty());
    const QString fakeSsh = QDir(binDir).filePath(QStringLiteral("ssh"));

    const QByteArray previousPath = qgetenv("PATH");
    const bool hadPath = qEnvironmentVariableIsSet("PATH");
    qputenv("PATH", QFile::encodeName(binDir) + ':' + previousPath);
    const auto restorePath = qScopeGuard([&]() {
        if (hadPath)
            qputenv("PATH", previousPath);
        else
            qunsetenv("PATH");
    });
    QCOMPARE(QFileInfo(QStandardPaths::findExecutable(QStringLiteral("ssh"))).absoluteFilePath(),
             QFileInfo(fakeSsh).absoluteFilePath());

    AppConfigData config;
    config.terminal.shell = testShell();
    config.session.restoreOnStartup = true;
    config.session.autoReconnectSsh = true;
    config.session.autoReconnectOnDisconnect = true;
    config.session.reconnectAttempts = 1;
    config.session.reconnectInterval = 1;
    SshProfile profile;
    profile.id = QStringLiteral("auto-reconnect-limit");
    profile.name = QStringLiteral("自动重连上限");
    profile.host = QStringLiteral("fake.example.com");
    profile.user = QStringLiteral("tester");
    profile.port = 2222;
    profile.backend = SshBackend::OpenSsh;
    config.profiles.append(profile);
    SessionTabState saved;
    saved.root.request = SessionRequest::ssh(profile.id);
    config.savedSession.tabs.append(saved);

    QTemporaryDir configDir;
    QVERIFY(configDir.isValid());
    MainWindow window(configDir.path(), config, {}, true);
    window.show();
    Pane *pane = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT((pane = window.findChild<Pane *>()) != nullptr, 5000);
    QVERIFY(pane);
    QTRY_VERIFY_WITH_TIMEOUT(fileContents(countPath).trimmed().toInt() >= 2, 8000);
    QTRY_VERIFY_WITH_TIMEOUT(
        pane->view()->autoReconnectStatus().contains(QStringLiteral("自动重连失败")), 5000);
    QCOMPARE(pane->view()->state(), TerminalView::State::Exited);
    QTest::qWait(1500);
    QCOMPARE(fileContents(countPath).trimmed().toInt(), 2);
    window.close();
}

void TestSplitPane::disabledAutoReconnectDoesNotRetry()
{
    QTemporaryDir fakeDir;
    QVERIFY(fakeDir.isValid());
    const QString countPath = fakeDir.filePath(QStringLiteral("invocations"));
    const QString binDir =
        writeAutoReconnectFakeSsh(fakeDir.path(), countPath, 3);
    QVERIFY(!binDir.isEmpty());

    const QByteArray previousPath = qgetenv("PATH");
    const bool hadPath = qEnvironmentVariableIsSet("PATH");
    qputenv("PATH", QFile::encodeName(binDir) + ':' + previousPath);
    const auto restorePath = qScopeGuard([&]() {
        if (hadPath)
            qputenv("PATH", previousPath);
        else
            qunsetenv("PATH");
    });

    AppConfigData config;
    config.terminal.shell = testShell();
    config.session.restoreOnStartup = true;
    config.session.autoReconnectSsh = true;
    config.session.autoReconnectOnDisconnect = false;
    config.session.reconnectAttempts = 3;
    config.session.reconnectInterval = 1;
    SshProfile profile;
    profile.id = QStringLiteral("auto-reconnect-disabled");
    profile.name = QStringLiteral("关闭自动重连");
    profile.host = QStringLiteral("fake.example.com");
    profile.user = QStringLiteral("tester");
    profile.port = 2222;
    profile.backend = SshBackend::OpenSsh;
    config.profiles.append(profile);
    SessionTabState saved;
    saved.root.request = SessionRequest::ssh(profile.id);
    config.savedSession.tabs.append(saved);

    QTemporaryDir configDir;
    QVERIFY(configDir.isValid());
    MainWindow window(configDir.path(), config, {}, true);
    window.show();
    Pane *pane = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT((pane = window.findChild<Pane *>()) != nullptr, 5000);
    QVERIFY(pane);
    QTRY_VERIFY_WITH_TIMEOUT(fileContents(countPath).trimmed().toInt() >= 1, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(pane->view()->state() == TerminalView::State::Exited, 5000);
    QVERIFY(pane->view()->autoReconnectStatus().isEmpty());
    QTest::qWait(1500);
    QCOMPARE(fileContents(countPath).trimmed().toInt(), 1);
    window.close();
}
#endif

void TestSplitPane::invalidLayoutFallbackAttachesPane()
{
    auto *first = new Pane(SessionRequest::local());
    auto *second = new Pane(SessionRequest::local());
    SessionNodeState invalid;
    invalid.isSplit = true;
    invalid.children.clear();
    TabPage page(invalid, QVector<Pane *>{first, second});
    QCOMPARE(page.panes().size(), 2);
    QVERIFY(page.panes().contains(first));
    QVERIFY(page.panes().contains(second));
    QCOMPARE(page.activePane(), first);
    QVERIFY(first->parentWidget() != nullptr);
    QVERIFY(second->parentWidget() != nullptr);
}

QTEST_MAIN(TestSplitPane)
#include "test_splitpane.moc"
