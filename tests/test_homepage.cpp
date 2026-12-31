#include "app/ConfigRepository.h"
#include "core/ConfigStore.h"
#include "core/I18n.h"
#include "core/SshTunnelManager.h"
#include "TestShell.h"
#include "ui/HomePage.h"
#include "ui/HostTreeSidebar.h"
#include "ui/IconButton.h"
#include "ui/MainWindow.h"
#include "ui/ProfileSelectorDialog.h"
#include "ui/Editors.h"
#include "ui/TabPage.h"
#include "ui/TitleBar.h"
#include "ui/TerminalView.h"
#include "ui/TemporaryProxyDialog.h"
#include "ui/TunnelDialogs.h"
#include "ui/WorkspaceStatusBar.h"

#include <QApplication>
#include <QMenu>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QFrame>
#include <QLineEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QSpinBox>
#include <QSplitter>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QTreeWidget>
#include <QtTest>

#include <functional>

using namespace zetty;

static QTreeWidgetItem *findHostTreeItem(QTreeWidget *tree, const QString &text)
{
    if (!tree)
        return nullptr;
    std::function<QTreeWidgetItem *(QTreeWidgetItem *)> visit =
        [&](QTreeWidgetItem *item) -> QTreeWidgetItem * {
        if (item->text(0) == text)
            return item;
        for (int i = 0; i < item->childCount(); ++i) {
            if (QTreeWidgetItem *found = visit(item->child(i)))
                return found;
        }
        return nullptr;
    };
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
        if (QTreeWidgetItem *found = visit(tree->topLevelItem(i)))
            return found;
    }
    return nullptr;
}

class TestHomePage : public QObject {
    Q_OBJECT

private slots:
    void emptyStateAndCloseLastTab();
    void restoredSessionSkipsHome();
    void profileSelectorCoversWindow();
    void quickConnectCreatesEphemeralTab();
    void autoStartsTunnelsAtLaunch();
    void opensTerminalAndRetriesTunnel();
    void tunnelManagerOpensModeless();
    void hostTreeSidebarGroupsSearchAndCollapse();
    void hostTreeSidebarStaysHiddenInNarrowWindow();
    void workspaceStatusBarTracksActivePaneAndProxy();
#ifdef Q_OS_WIN
    void wslHomeEntryOpensTab();
    void wslPromptDirectoryExpandsHome();
    void wslTabAndSplit();
#endif
    void runtimeZoomUpdatesFontAndStatusBar();
    void chromeVisibilitySettingsHideBars();
    void hostTreeStatePersistsAcrossReload();
    void i18nCatalogsLoadAndTranslate();
    void themeFollowsSystemLightAndDark();
};

void TestHomePage::emptyStateAndCloseLastTab()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = testShell();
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
    config.terminal.shell = testShell();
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

void TestHomePage::profileSelectorCoversWindow()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    MainWindow window(dir.path(), {}, {}, false);
    window.resize(960, 640);
    // A known color outside the panel distinguishes a dimmed snapshot from
    // an unpainted or opaque black dialog background.
    QFrame marker(&window);
    marker.setGeometry(20, 100, 20, 20);
    marker.setStyleSheet(QStringLiteral("background-color: #4080e0;"));
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    ProfileSelectorDialog dialog({}, {}, &window);
    QRect overlay;
    QColor backdrop;
    QTimer::singleShot(400, &window, [&]() {
        auto *selector = qobject_cast<ProfileSelectorDialog *>(QApplication::activeModalWidget());
        if (!selector)
            return;
        overlay = selector->geometry();
        const QPoint sample = marker.geometry().center();
        backdrop = selector->grab(QRect(sample, QSize(1, 1))).toImage().pixelColor(0, 0);
        QTest::mouseClick(selector, Qt::LeftButton, Qt::NoModifier, sample);
    });
    dialog.exec();

    QCOMPARE(overlay, window.geometry());
    QVERIFY(backdrop.blue() > backdrop.green());
    QVERIFY(backdrop.green() > backdrop.red());
    QVERIFY(backdrop.blue() < 0xe0);
    QVERIFY(!QApplication::activeModalWidget());
}

void TestHomePage::quickConnectCreatesEphemeralTab()
{
    if (QStandardPaths::findExecutable(QStringLiteral("ssh")).isEmpty())
        QSKIP("未找到 ssh 客户端");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = testShell();
    MainWindow window(dir.path(), config, {}, false);
    window.show();

    IconButton *connections =
        window.findChild<IconButton *>(QStringLiteral("connections"));
    QVERIFY(connections);
    QCOMPARE(connections->iconType(), IconType::Connections);

    auto *sidebar = window.findChild<HostTreeSidebar *>();
    QVERIFY(sidebar);
    QVERIFY(!sidebar->isVisible());
    connections->click();
    QTRY_VERIFY_WITH_TIMEOUT(sidebar->isVisible(), 2000);
    QVERIFY(connections->isActive());
    auto *quickConnect =
        sidebar->findChild<QPushButton *>(QStringLiteral("hostTreeQuickConnect"));
    QVERIFY(quickConnect);
    QVERIFY(quickConnect->isVisible());

    QTimer poll;
    poll.setInterval(20);
    bool handledQuickConnect = false;
    QObject::connect(&poll, &QTimer::timeout, [&]() {
        QWidget *modal = QApplication::activeModalWidget();
        if (!modal)
            return;
        if (auto *quick = qobject_cast<QuickConnectDialog *>(modal)) {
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
    quickConnect->click();
    poll.stop();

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

void TestHomePage::autoStartsTunnelsAtLaunch()
{
#ifdef Q_OS_WIN
    QSKIP("Requires a /bin/sh fixture");
#endif
    QTemporaryDir fakeDir;
    QTemporaryDir configDir;
    QVERIFY(fakeDir.isValid());
    QVERIFY(configDir.isValid());
    const QString binDir = fakeDir.filePath(QStringLiteral("bin"));
    QVERIFY(QDir().mkpath(binDir));
    const QString marker = fakeDir.filePath(QStringLiteral("started"));
    const QString fakeSsh = QDir(binDir).filePath(QStringLiteral("ssh"));
    {
        QFile program(fakeSsh);
        QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
printf 'started\n' >> "@MARKER@"
sleep 30
)SCRIPT");
        script.replace(QStringLiteral("@MARKER@"), marker);
        program.write(script.toUtf8());
        program.close();
        QVERIFY(program.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                       | QFileDevice::ExeOwner));
    }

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
    SshProfile profile;
    profile.id = QStringLiteral("tunnel-host");
    profile.name = QStringLiteral("隧道主机");
    profile.host = QStringLiteral("fake.example.com");
    profile.user = QStringLiteral("tester");
    profile.port = 2222;
    profile.backend = SshBackend::OpenSsh;
    config.profiles.append(profile);

    SshTunnel autoTunnel;
    autoTunnel.id = QStringLiteral("auto-tunnel");
    autoTunnel.name = QStringLiteral("自动隧道");
    autoTunnel.profileId = profile.id;
    autoTunnel.type = TunnelType::Local;
    autoTunnel.listenAddress = QStringLiteral("127.0.0.1");
    autoTunnel.listenPort = 15432;
    autoTunnel.targetHost = QStringLiteral("127.0.0.1");
    autoTunnel.targetPort = 5432;
    autoTunnel.autoStart = true;
    config.tunnels.append(autoTunnel);

    SshTunnel manualTunnel = autoTunnel;
    manualTunnel.id = QStringLiteral("manual-tunnel");
    manualTunnel.name = QStringLiteral("手动隧道");
    manualTunnel.listenPort = 15433;
    manualTunnel.autoStart = false;
    config.tunnels.append(manualTunnel);

    MainWindow window(configDir.path(), config, {}, false);
    window.show();
    const auto invocationCount = [&]() -> qint64 {
        QFile file(marker);
        if (!file.open(QIODevice::ReadOnly))
            return 0;
        return file.readAll().count(QByteArrayLiteral("started"));
    };
    QTRY_VERIFY_WITH_TIMEOUT(invocationCount() >= 1, 5000);
    QTest::qWait(1200);
    QCOMPARE(invocationCount(), 1);
    window.close();
}

void TestHomePage::opensTerminalAndRetriesTunnel()
{
#ifdef Q_OS_WIN
    QSKIP("Requires a /bin/sh fixture");
#endif
    QTemporaryDir fakeDir;
    QTemporaryDir configDir;
    QVERIFY(fakeDir.isValid());
    QVERIFY(configDir.isValid());
    const QString binDir = fakeDir.filePath(QStringLiteral("bin"));
    QVERIFY(QDir().mkpath(binDir));
    const QString marker = fakeDir.filePath(QStringLiteral("events"));
    const QString fakeSsh = QDir(binDir).filePath(QStringLiteral("ssh"));
    {
        QFile program(fakeSsh);
        QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
log="@MARKER@"
is_tunnel=0
control_path=""
for arg in "$@"; do
    case "$arg" in
        -N) is_tunnel=1 ;;
        ControlPath=*) control_path="${arg#ControlPath=}" ;;
    esac
done
control_path=$(printf '%s' "$control_path" | tr -d '"')
if [ "$is_tunnel" = "1" ]; then
    if [ -n "$control_path" ] && [ -f "$control_path" ]; then
        printf 'tunnel-reused\n' >> "$log"
        sleep 30
        exit 0
    fi
    printf 'tunnel-auth-failure\n' >> "$log"
    echo "Permission denied (publickey,password)." >&2
    exit 255
fi
if [ -n "$control_path" ]; then
    mkdir -p "$(dirname "$control_path")"
    : > "$control_path"
    printf 'terminal-opened\n' >> "$log"
fi
sleep 30
exit 0
)SCRIPT");
        script.replace(QStringLiteral("@MARKER@"), marker);
        program.write(script.toUtf8());
        program.close();
        QVERIFY(program.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                       | QFileDevice::ExeOwner));
    }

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
    SshProfile profile;
    profile.id = QStringLiteral("interactive-tunnel-host");
    profile.name = QStringLiteral("交互隧道主机");
    profile.host = QStringLiteral("interactive.example.com");
    profile.user = QStringLiteral("tester");
    profile.port = 2222;
    profile.backend = SshBackend::OpenSsh;
    config.profiles.append(profile);

    SshTunnel tunnel;
    tunnel.id = QStringLiteral("interactive-tunnel");
    tunnel.name = QStringLiteral("交互认证隧道");
    tunnel.profileId = profile.id;
    tunnel.type = TunnelType::Local;
    tunnel.listenAddress = QStringLiteral("127.0.0.1");
    tunnel.listenPort = 15434;
    tunnel.targetHost = QStringLiteral("127.0.0.1");
    tunnel.targetPort = 5432;
    tunnel.autoStart = true;
    config.tunnels.append(tunnel);

    MainWindow window(configDir.path(), config, {}, false);
    window.show();
    const auto eventLog = [&]() {
        QFile file(marker);
        if (!file.open(QIODevice::ReadOnly))
            return QByteArray();
        return file.readAll();
    };
    QTRY_VERIFY_WITH_TIMEOUT(eventLog().contains("tunnel-auth-failure"), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(eventLog().contains("terminal-opened"), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(eventLog().contains("tunnel-reused"), 8000);
    QTest::qWait(800);
    const QByteArray events = eventLog();
    QCOMPARE(events.count("tunnel-auth-failure"), 1);
    QCOMPARE(events.count("terminal-opened"), 1);
    QCOMPARE(events.count("tunnel-reused"), 1);

    int terminalPanes = 0;
    for (Pane *pane : window.findChildren<Pane *>()) {
        if (!pane->request().isLocal && pane->request().profileId == profile.id)
            ++terminalPanes;
    }
    QCOMPARE(terminalPanes, 1);
    window.close();
}

void TestHomePage::tunnelManagerOpensModeless()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = testShell();
    MainWindow window(dir.path(), config, {}, false);
    window.show();
    auto *connections =
        window.findChild<IconButton *>(QStringLiteral("connections"));
    QVERIFY(connections);
    auto *sidebar = window.findChild<HostTreeSidebar *>();
    QVERIFY(sidebar);
    connections->click();
    QTRY_VERIFY_WITH_TIMEOUT(sidebar->isVisible(), 2000);
    auto *tunnels =
        sidebar->findChild<QPushButton *>(QStringLiteral("hostTreeTunnels"));
    QVERIFY(tunnels);
    QTRY_VERIFY(tunnels->isVisible());
    tunnels->click();

    TunnelManagerDialog *dialog = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT(
        (dialog = window.findChild<TunnelManagerDialog *>()) != nullptr, 5000);
    QVERIFY(dialog->isVisible());
    QVERIFY(!dialog->isModal());
    QVERIFY(!QApplication::activeModalWidget());
    dialog->close();
    QTRY_VERIFY_WITH_TIMEOUT(window.findChild<TunnelManagerDialog *>() == nullptr, 5000);
    window.close();
}

void TestHomePage::hostTreeSidebarGroupsSearchAndCollapse()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = testShell();
    auto addProfile = [&config](const QString &id, const QString &name,
                                const QString &group, const QString &host) {
        SshProfile profile;
        profile.id = id;
        profile.name = name;
        profile.group = group;
        profile.host = host;
        profile.user = QStringLiteral("ops");
        profile.port = 2222;
        config.profiles.append(profile);
    };
    addProfile(QStringLiteral("prod-web"), QStringLiteral("prod-web"),
               QStringLiteral("公司/生产"), QStringLiteral("prod.example.com"));
    addProfile(QStringLiteral("prod-db"), QStringLiteral("prod-db"),
               QStringLiteral("公司/生产/数据库"), QStringLiteral("db.example.com"));
    addProfile(QStringLiteral("dev-box"), QStringLiteral("dev-box"),
               QStringLiteral("公司/开发"), QStringLiteral("dev.example.com"));
    addProfile(QStringLiteral("local-host"), QStringLiteral("local-host"),
               QString(), QStringLiteral("local.example.com"));
    config.recentProfileIds = QStringList{QStringLiteral("prod-web")};

    MainWindow window(dir.path(), config, {}, false);
    window.resize(1100, 700);
    window.show();
    auto *connections =
        window.findChild<IconButton *>(QStringLiteral("connections"));
    auto *sidebar = window.findChild<HostTreeSidebar *>();
    auto *splitter =
        window.findChild<QSplitter *>(QStringLiteral("mainBodySplitter"));
    QVERIFY(connections);
    QVERIFY(sidebar);
    QVERIFY(splitter);
    QVERIFY(!sidebar->isVisible());

    connections->click();
    QTRY_VERIFY_WITH_TIMEOUT(sidebar->isVisible(), 2000);
    QVERIFY(connections->isActive());
    QTRY_VERIFY_WITH_TIMEOUT(splitter->sizes().value(0) >= 200, 3000);

    QTreeWidget *tree = sidebar->treeWidget();
    QVERIFY(tree);
    auto findItem = [&tree](const QString &text) {
        std::function<QTreeWidgetItem *(QTreeWidgetItem *)> visit =
            [&](QTreeWidgetItem *item) -> QTreeWidgetItem * {
            if (item->text(0) == text)
                return item;
            for (int i = 0; i < item->childCount(); ++i) {
                if (QTreeWidgetItem *found = visit(item->child(i)))
                    return found;
            }
            return nullptr;
        };
        for (int i = 0; i < tree->topLevelItemCount(); ++i) {
            if (QTreeWidgetItem *found = visit(tree->topLevelItem(i)))
                return found;
        }
        return static_cast<QTreeWidgetItem *>(nullptr);
    };

    QTRY_VERIFY(findItem(QStringLiteral("prod-web")) != nullptr);
    QCOMPARE(tree->topLevelItemCount(), 2);
    QVERIFY(findItem(QStringLiteral("最近连接")) == nullptr);
    QTreeWidgetItem *company = findItem(QStringLiteral("公司"));
    QVERIFY(company);
    QCOMPARE(company->text(1), QStringLiteral("3"));
    QVERIFY(company->isExpanded());
    QCOMPARE(findItem(QStringLiteral("生产"))->text(1), QStringLiteral("2"));
    QCOMPARE(findItem(QStringLiteral("数据库"))->text(1), QStringLiteral("1"));
    QCOMPARE(findItem(QStringLiteral("开发"))->text(1), QStringLiteral("1"));
    QCOMPARE(findItem(QStringLiteral("未分组"))->text(1), QStringLiteral("1"));

    sidebar->searchEdit()->setText(QStringLiteral("db.example"));
    QTRY_VERIFY(findItem(QStringLiteral("prod-db")) != nullptr);
    QVERIFY(findItem(QStringLiteral("prod-web")) == nullptr);
    QVERIFY(findItem(QStringLiteral("最近连接")) == nullptr);
    QVERIFY(findItem(QStringLiteral("公司"))->isExpanded());
    QVERIFY(findItem(QStringLiteral("生产"))->isExpanded());
    QVERIFY(findItem(QStringLiteral("数据库"))->isExpanded());

    sidebar->searchEdit()->setText(QStringLiteral("开发"));
    QTRY_VERIFY(findItem(QStringLiteral("dev-box")) != nullptr);
    QVERIFY(findItem(QStringLiteral("prod-db")) == nullptr);
    sidebar->clearSearch();
    QTRY_VERIFY(findItem(QStringLiteral("prod-web")) != nullptr);

    company = findItem(QStringLiteral("公司"));
    QVERIFY(company);
    QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier,
                      tree->visualItemRect(company).center());
    QTRY_VERIFY(!findItem(QStringLiteral("公司"))->isExpanded());

    auto *repository = window.findChild<ConfigRepository *>();
    QVERIFY(repository);
    SshProfile extra;
    extra.id = QStringLiteral("extra");
    extra.name = QStringLiteral("extra-host");
    extra.group = QStringLiteral("公司/测试");
    extra.host = QStringLiteral("extra.example.com");
    QVERIFY(repository->addProfile(extra));
    QTRY_VERIFY(findItem(QStringLiteral("extra-host")) != nullptr);
    QVERIFY(!findItem(QStringLiteral("公司"))->isExpanded());
    QCOMPARE(findItem(QStringLiteral("公司"))->text(1), QStringLiteral("4"));

    company = findItem(QStringLiteral("公司"));
    QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier,
                      tree->visualItemRect(company).center());
    QTRY_VERIFY(findItem(QStringLiteral("公司"))->isExpanded());
    QVERIFY(findItem(QStringLiteral("测试")) != nullptr);

    sidebar->focusSearch();
    QTest::keyClick(sidebar->searchEdit(), Qt::Key_Escape);
    QTRY_VERIFY_WITH_TIMEOUT(!sidebar->isVisible(), 3000);
    QVERIFY(!connections->isActive());
    window.close();
}

void TestHomePage::hostTreeSidebarStaysHiddenInNarrowWindow()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = testShell();
    MainWindow window(dir.path(), config, {}, false);
    window.setMinimumSize(0, 0);
    window.resize(560, 420);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    auto *connections =
        window.findChild<IconButton *>(QStringLiteral("connections"));
    auto *sidebar = window.findChild<HostTreeSidebar *>();
    QVERIFY(connections);
    QVERIFY(sidebar);
    connections->click();
    QTest::qWait(120);
    QVERIFY(!sidebar->isVisible());
    QVERIFY(!connections->isActive());
    window.close();
}

void TestHomePage::workspaceStatusBarTracksActivePaneAndProxy()
{
    QTemporaryDir fakeDir;
    QTemporaryDir configDir;
    QVERIFY(fakeDir.isValid());
    QVERIFY(configDir.isValid());
    const QString binDir = fakeDir.filePath(QStringLiteral("bin"));
    QVERIFY(QDir().mkpath(binDir));
#ifdef Q_OS_WIN
    QVERIFY(QFile::copy(testShellFixture(), QDir(binDir).filePath(QStringLiteral("ssh.exe"))));
#else
    const QString fakeSsh = QDir(binDir).filePath(QStringLiteral("ssh"));
    {
        QFile script(fakeSsh);
        QVERIFY(script.open(QIODevice::WriteOnly | QIODevice::Truncate));
        script.write(R"SCRIPT(#!/bin/sh
control_path=""
for arg in "$@"; do
  case "$arg" in
    ControlPath=*) control_path="${arg#ControlPath=}" ;;
  esac
done
control_path=$(printf '%s' "$control_path" | tr -d '"')
if [ -n "$control_path" ]; then
  mkdir -p "$(dirname "$control_path")" 2>/dev/null || true
  : > "$control_path" 2>/dev/null || true
fi
sleep 30
exit 0
)SCRIPT");
        script.close();
        QVERIFY(script.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                      | QFileDevice::ExeOwner));
    }
#endif
    const QByteArray previousPath = qgetenv("PATH");
    const bool hadPath = qEnvironmentVariableIsSet("PATH");
    qputenv("PATH", QFile::encodeName(binDir) + QDir::listSeparator().toLatin1() + previousPath);
    const auto restorePath = qScopeGuard([&]() {
        if (hadPath)
            qputenv("PATH", previousPath);
        else
            qunsetenv("PATH");
    });

    AppConfigData config;
    config.terminal.shell = testShell();
    SshProfile first;
    first.id = QStringLiteral("ssh-1");
    first.name = QStringLiteral("Prod SSH");
    first.host = QStringLiteral("prod.example.com");
    first.user = QStringLiteral("alice");
    first.port = 2222;
    first.backend = SshBackend::OpenSsh;
    first.proxy.type = ProxyType::Socks5;
    first.proxy.host = QStringLiteral("127.0.0.1");
    first.proxy.port = 17891;
    config.profiles.append(first);
    SshProfile second;
    second.id = QStringLiteral("ssh-2");
    second.name = QStringLiteral("Proxy SSH");
    second.host = QStringLiteral("proxy.example.com");
    second.user = QStringLiteral("bob");
    second.port = 2200;
    second.backend = SshBackend::OpenSsh;
    config.profiles.append(second);
    ConfigStore::normalize(&config);

    MainWindow window(configDir.path(), config, {}, false);
    window.resize(1100, 700);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    auto *status = window.findChild<WorkspaceStatusBar *>();
    QVERIFY(status);
    QCOMPARE(status->height(), 24);
    QCOMPARE(status->objectName(), QStringLiteral("workspaceStatusBar"));
    auto *state = status->findChild<QPushButton *>(QStringLiteral("workspaceStatusState"));
    auto *sessionLabel = status->findChild<QLabel *>(QStringLiteral("workspaceStatusSession"));
    auto *backend = status->findChild<QPushButton *>(QStringLiteral("workspaceStatusBackend"));
    auto *proxy = status->findChild<QPushButton *>(QStringLiteral("workspaceStatusProxy"));
    auto *tunnels = status->findChild<QPushButton *>(QStringLiteral("workspaceStatusTunnels"));
    auto *encoding = status->findChild<QLabel *>(QStringLiteral("workspaceStatusEncoding"));
    auto *term = status->findChild<QLabel *>(QStringLiteral("workspaceStatusTerm"));
    auto *grid = status->findChild<QLabel *>(QStringLiteral("workspaceStatusGrid"));
    QVERIFY(state);
    QVERIFY(sessionLabel);
    QVERIFY(backend);
    QVERIFY(proxy);
    QVERIFY(tunnels);
    QVERIFY(encoding);
    QVERIFY(term);
    QVERIFY(grid);
    for (QPushButton *button : {state, backend, proxy, tunnels}) {
        QCOMPARE(button->focusPolicy(), Qt::NoFocus);
        QVERIFY(!button->accessibleName().isEmpty());
        QVERIFY(!button->toolTip().isEmpty());
    }

    QTRY_COMPARE(state->text(), QStringLiteral("就绪 · 共 2 台主机"));
    QVERIFY(!sessionLabel->isVisible());
    QVERIFY(!backend->isVisible());
    QVERIFY(!proxy->isVisible());
    QVERIFY(!tunnels->isVisible());
    QVERIFY(!encoding->isVisible());
    QVERIFY(!term->isVisible());
    QVERIFY(!grid->isVisible());

    HomePage *home = window.findChild<HomePage *>();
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
    QTRY_COMPARE(state->text(), QStringLiteral("已连接"));
    QVERIFY(sessionLabel->isVisible());
    QCOMPARE(sessionLabel->text(), QStringLiteral("本地终端"));
    QVERIFY(!backend->isVisible());
    QVERIFY(!proxy->isVisible());
    QTRY_VERIFY(encoding->isVisible());
    QVERIFY(term->isVisible());
    QCOMPARE(encoding->text(), QStringLiteral("UTF-8"));
    QCOMPARE(term->text(), QStringLiteral("xterm-256color"));
    QVERIFY(grid->isVisible());
    auto *localTab = window.findChild<TabPage *>();
    QVERIFY(localTab);
    TerminalView *localView = localTab->activePane()->view();
    QVERIFY(localView);
    QCOMPARE(grid->text(),
             QStringLiteral("%1 × %2").arg(localView->columns()).arg(localView->rows()));

    auto *sidebar = window.findChild<HostTreeSidebar *>();
    QVERIFY(sidebar);
    sidebar->profileActivated(QStringLiteral("ssh-1"));
    QTRY_COMPARE(window.findChildren<TabPage *>().size(), 2);
    QTRY_COMPARE(sessionLabel->text(), QStringLiteral("alice@prod.example.com:2222"));
    QCOMPARE(backend->text(), QStringLiteral("OpenSSH"));
    QVERIFY(backend->isVisible());
    QTRY_COMPARE(proxy->text(), QStringLiteral("SOCKS5 127.0.0.1:17891"));
    QVERIFY(proxy->isVisible());
    QVERIFY(proxy->toolTip().contains(QStringLiteral("主机代理")));
#ifdef Q_OS_WIN
    // Windows OpenSSH has no ControlMaster socket to report readiness.
    QTRY_COMPARE(state->text(), QStringLiteral("连接中"));
#else
    QTRY_COMPARE(state->text(), QStringLiteral("已连接"));
#endif
    QVERIFY(grid->isVisible());

    bool handledProxyDialog = false;
    QTimer proxyTimer;
    proxyTimer.setInterval(10);
    QObject::connect(&proxyTimer, &QTimer::timeout, &proxyTimer, [&]() {
        auto *dialog =
            qobject_cast<TemporaryProxyDialog *>(QApplication::activeModalWidget());
        if (!dialog)
            return;
        auto *type =
            dialog->findChild<QComboBox *>(QStringLiteral("temporaryProxyTypeCombo"));
        auto *host =
            dialog->findChild<QLineEdit *>(QStringLiteral("temporaryProxyHostEdit"));
        auto *port =
            dialog->findChild<QSpinBox *>(QStringLiteral("temporaryProxyPortSpin"));
        auto *accept = dialog->findChild<QPushButton *>(
            QStringLiteral("temporaryProxyAcceptButton"));
        if (!type || !host || !port || !accept)
            return;
        handledProxyDialog = true;
        proxyTimer.stop();
        type->setCurrentIndex(qMax(0, type->findData(QStringLiteral("socks5"))));
        host->setText(QStringLiteral("127.0.0.1"));
        port->setValue(19080);
        accept->click();
    });
    proxyTimer.start();
    sidebar->profileProxyRequested(QStringLiteral("ssh-2"));
    proxyTimer.stop();
    QVERIFY(handledProxyDialog);
    QTRY_COMPARE(window.findChildren<TabPage *>().size(), 3);
    QTRY_COMPARE(sessionLabel->text(), QStringLiteral("bob@proxy.example.com:2200"));
    QTRY_COMPARE(proxy->text(), QStringLiteral("SOCKS5 127.0.0.1:19080"));
    QVERIFY(proxy->toolTip().contains(QStringLiteral("临时代理")));

    auto *tunnelManager = window.findChild<SshTunnelManager *>();
    QVERIFY(tunnelManager);
    SshTunnel tunnel;
    tunnel.id = QStringLiteral("status-tunnel");
    tunnel.name = QStringLiteral("Status tunnel");
    tunnel.profileId = QStringLiteral("ssh-1");
    tunnel.type = TunnelType::Local;
    tunnel.listenAddress = QStringLiteral("127.0.0.1");
    tunnel.listenPort = 15432;
    tunnel.targetHost = QStringLiteral("127.0.0.1");
    tunnel.targetPort = 5432;
    QVERIFY(tunnelManager->startTunnel(tunnel, config));
    QTRY_VERIFY(tunnels->isVisible());
    QTRY_COMPARE(tunnels->text(), QStringLiteral("隧道: 1"));

    window.setMinimumSize(0, 0);
    window.resize(520, 420);
    QCoreApplication::processEvents();
    QTRY_VERIFY(!term->isVisible());
    QTRY_VERIFY(!encoding->isVisible());
    QTRY_VERIFY(!backend->isVisible());
    QVERIFY(state->isVisible());
    const QVector<QWidget *> segments = {state, sessionLabel, backend, proxy,
                                         tunnels, encoding, term, grid};
    QVector<QRect> visibleRects;
    for (QWidget *segment : segments) {
        if (segment->isVisible())
            visibleRects.append(segment->geometry());
    }
    for (int i = 0; i < visibleRects.size(); ++i) {
        for (int j = i + 1; j < visibleRects.size(); ++j)
            QVERIFY(!visibleRects.at(i).intersects(visibleRects.at(j)));
    }
    window.close();
}

void TestHomePage::hostTreeStatePersistsAcrossReload()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = testShell();
    SshProfile profile;
    profile.id = QStringLiteral("persist-host");
    profile.name = QStringLiteral("persist-host");
    profile.group = QStringLiteral("公司/生产");
    profile.host = QStringLiteral("persist.example.com");
    profile.user = QStringLiteral("ops");
    config.profiles.append(profile);

    {
        MainWindow window(dir.path(), config, {}, false);
        window.resize(1100, 700);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto *connections =
            window.findChild<IconButton *>(QStringLiteral("connections"));
        auto *sidebar = window.findChild<HostTreeSidebar *>();
        auto *splitter =
            window.findChild<QSplitter *>(QStringLiteral("mainBodySplitter"));
        QVERIFY(connections);
        QVERIFY(sidebar);
        QVERIFY(splitter);
        connections->click();
        QTRY_VERIFY_WITH_TIMEOUT(sidebar->isVisible(), 2000);
        QTRY_VERIFY_WITH_TIMEOUT(splitter->sizes().value(0) >= 200, 3000);
        QTest::qWait(300);

        QTreeWidget *tree = sidebar->treeWidget();
        QVERIFY(tree);
        QTreeWidgetItem *company = findHostTreeItem(tree, QStringLiteral("公司"));
        QVERIFY(company);
        QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier,
                          tree->visualItemRect(company).center());
        QTRY_VERIFY(!findHostTreeItem(tree, QStringLiteral("公司"))->isExpanded());

        QList<int> sizes = splitter->sizes();
        QVERIFY(sizes.size() >= 2);
        const int total = sizes.at(0) + sizes.at(1);
        splitter->setSizes(QList<int>{330, qMax(1, total - 330)});
        QCoreApplication::processEvents();
        splitter->splitterMoved(330, 1);
        QTest::qWait(260);
        window.close();
    }

    AppConfigData loaded;
    QString error;
    bool firstRun = true;
    QVERIFY2(ConfigStore::load(dir.path(), &loaded, &error, &firstRun),
             qPrintable(error));
    QVERIFY(loaded.window.hostTreeOpen);
    QCOMPARE(loaded.window.hostTreeWidth, 330);
    QVERIFY(loaded.window.collapsedProfileGroups.contains(QStringLiteral("公司")));

    MainWindow restored(dir.path(), loaded, {}, false);
    restored.resize(1100, 700);
    restored.show();
    QVERIFY(QTest::qWaitForWindowExposed(&restored));
    auto *connections =
        restored.findChild<IconButton *>(QStringLiteral("connections"));
    auto *sidebar = restored.findChild<HostTreeSidebar *>();
    auto *splitter =
        restored.findChild<QSplitter *>(QStringLiteral("mainBodySplitter"));
    QVERIFY(connections);
    QVERIFY(sidebar);
    QVERIFY(splitter);
    QTRY_VERIFY_WITH_TIMEOUT(sidebar->isVisible(), 3000);
    QTRY_VERIFY(connections->isActive());
    QTRY_VERIFY_WITH_TIMEOUT(splitter->sizes().value(0) >= 300, 3000);
    QTreeWidget *tree = sidebar->treeWidget();
    QVERIFY(tree);
    QTreeWidgetItem *company = findHostTreeItem(tree, QStringLiteral("公司"));
    QVERIFY(company);
    QVERIFY(!company->isExpanded());
    restored.close();

    // A temporary narrow-window suppression must not overwrite the user's
    // persisted open preference when the window is closed.
    AppConfigData narrowConfig = loaded;
    MainWindow narrow(dir.path(), narrowConfig, {}, false);
    narrow.setMinimumSize(0, 0);
    narrow.resize(560, 420);
    narrow.show();
    QVERIFY(QTest::qWaitForWindowExposed(&narrow));
    QTest::qWait(120);
    auto *narrowConnections =
        narrow.findChild<IconButton *>(QStringLiteral("connections"));
    auto *narrowSidebar = narrow.findChild<HostTreeSidebar *>();
    QVERIFY(narrowConnections);
    QVERIFY(narrowSidebar);
    QVERIFY(!narrowSidebar->isVisible());
    QVERIFY(!narrowConnections->isActive());
    narrow.close();

    AppConfigData afterNarrow;
    QVERIFY2(ConfigStore::load(dir.path(), &afterNarrow, &error, &firstRun),
             qPrintable(error));
    QVERIFY(afterNarrow.window.hostTreeOpen);
}

#ifdef Q_OS_WIN
void TestHomePage::wslHomeEntryOpensTab()
{
    const QString name = qEnvironmentVariable("ZETTY_TEST_WSL");
    if (name.isEmpty())
        QSKIP("Set ZETTY_TEST_WSL to exercise the home page WSL entry");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = testShell();
    MainWindow window(dir.path(), config, {}, false);
    window.resize(1100, 700);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto *home = window.findChild<HomePage *>();
    QVERIFY(home);
    auto *button = home->findChild<QPushButton *>(QStringLiteral("homeWslButton"));
    QVERIFY(button);
    QVERIFY(button->isVisible());
    button->click();
    auto *menu = home->findChild<QMenu *>(QStringLiteral("homeWslMenu"));
    QVERIFY(menu);
    QAction *selected = nullptr;
    for (auto *action : menu->actions()) {
        if (action->data().toString() == name)
            selected = action;
    }
    QVERIFY(selected);
    menu->hide();
    selected->trigger();
    auto *tab = window.findChild<TabPage *>();
    QVERIFY(tab);
    Pane *pane = tab->activePane();
    QVERIFY(pane);
    QCOMPARE(pane->request().wslDistribution, name);
    QTRY_VERIFY_WITH_TIMEOUT(pane->view()->isSessionActive(), 5000);
    pane->view()->stopSession();
    QVERIFY(window.close());
}

void TestHomePage::wslPromptDirectoryExpandsHome()
{
    struct PromptCase {
        QByteArray prompt;
        QString expected;
    };
    const QVector<PromptCase> cases = {
        {"root@DESKTOP-FNTTMRN:~/zhangteng# ",
         QStringLiteral("//wsl.localhost/Debian/root/zhangteng")},
        {"alice@host:~/work# ", QStringLiteral("//wsl.localhost/Debian/home/alice/work")},
        {"root@host:/var/log# ", QStringLiteral("//wsl.localhost/Debian/var/log")},
    };
    for (const PromptCase &promptCase : cases) {
        TerminalView view;
        LaunchSpec spec;
        spec.program = testShellFixture();
        spec.args = QStringList{QStringLiteral("--prompt"),
                                QString::fromLatin1(promptCase.prompt.toBase64())};
        spec.isLocal = true;
        spec.request = SessionRequest::local(QStringLiteral("Debian"));
        view.resize(800, 300);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QVERIFY(view.startSession(spec));
        QTRY_COMPARE_WITH_TIMEOUT(view.localWorkingDirectory(), promptCase.expected, 5000);
        view.stopSession();
    }
}

void TestHomePage::wslTabAndSplit()
{
    const QString name = qEnvironmentVariable("ZETTY_TEST_WSL");
    if (name.isEmpty())
        QSKIP("Set ZETTY_TEST_WSL to exercise the WSL menu and split");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = testShell();
    MainWindow window(dir.path(), config, {}, false);
    window.resize(1100, 700);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto *button = window.findChild<IconButton *>(QStringLiteral("localEnvironmentButton"));
    QVERIFY(button);
    button->click();
    auto *menu = button->findChild<QMenu *>(QStringLiteral("localEnvironmentMenu"));
    QVERIFY(menu);
    QAction *selected = nullptr;
    for (auto *action : menu->actions()) {
        if (action->data().toString() == name)
            selected = action;
    }
    QVERIFY(selected);
    menu->hide();
    selected->trigger();
    auto *tab = window.findChild<TabPage *>();
    QVERIFY(tab);
    Pane *pane = tab->activePane();
    QVERIFY(pane);
    QCOMPARE(pane->request().wslDistribution, name);
    pane->splitRequested(pane, Qt::Horizontal, pane->request());
    QTRY_COMPARE(tab->panes().size(), 2);
    for (Pane *part : tab->panes()) {
        QCOMPARE(part->request().wslDistribution, name);
        QCOMPARE(part->tabTitle(), QStringLiteral("WSL · ") + name);
        QVERIFY(part->view()->isSessionActive());
    }

    // The Windows WSL launcher may keep a child process alive for the session.
    QTest::qWait(1000);
    QTimer confirmation;
    connect(&confirmation, &QTimer::timeout, this, [] {
        auto *dialog = QApplication::activeModalWidget();
        if (!dialog)
            return;
        for (auto *button : dialog->findChildren<QPushButton *>()) {
            if (button->text() == QStringLiteral("关闭")) {
                button->click();
                return;
            }
        }
        dialog->close();
    });
    confirmation.start(20);
    QVERIFY(window.close());
    confirmation.stop();
    AppConfigData saved;
    QString error;
    QVERIFY2(ConfigStore::load(dir.path(), &saved, &error, nullptr), qPrintable(error));
    QCOMPARE(saved.savedSession.tabs.size(), 1);
    const auto &root = saved.savedSession.tabs.first().root;
    QCOMPARE(root.children.size(), 2);
    for (const auto &child : root.children)
        QCOMPARE(child.request.wslDistribution, name);
}

#endif

void TestHomePage::runtimeZoomUpdatesFontAndStatusBar()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = testShell();
    config.appearance.fontSize = 14;
    MainWindow window(dir.path(), config, {}, false);
    window.resize(1100, 700);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    window.activateWindow();

    auto *status = window.findChild<WorkspaceStatusBar *>();
    QVERIFY(status);
    auto *zoomStatus = status->findChild<QPushButton *>(
        QStringLiteral("workspaceStatusZoom"));
    QVERIFY(zoomStatus);

    QTest::keyClick(&window, Qt::Key_T, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_VERIFY(window.findChild<TabPage *>());
    TerminalView *view = window.findChild<TabPage *>()->activePane()->view();
    QVERIFY(view);
    QTRY_COMPARE(view->font().pixelSize(), 14);
    QTRY_COMPARE(zoomStatus->text(), QStringLiteral("100%"));
    QCOMPARE(window.zoomPercent(), 100);
    QCOMPARE(window.zoomDelta(), 0);

    QTest::keyClick(&window, Qt::Key_Equal, Qt::ControlModifier);
    QTRY_COMPARE(window.zoomDelta(), 1);
    QCOMPARE(window.zoomPercent(), 107);
    QCOMPARE(view->font().pixelSize(), 15);
    QCOMPARE(zoomStatus->text(), QStringLiteral("107%"));
    QTest::keyClick(&window, Qt::Key_Equal, Qt::ControlModifier);
    QTRY_COMPARE(window.zoomDelta(), 2);
    QCOMPARE(window.zoomPercent(), 114);
    QCOMPARE(view->font().pixelSize(), 16);
    QCOMPARE(zoomStatus->text(), QStringLiteral("114%"));

    QTest::keyClick(&window, Qt::Key_Minus, Qt::ControlModifier);
    QTRY_COMPARE(window.zoomDelta(), 1);
    QCOMPARE(view->font().pixelSize(), 15);
    QCOMPARE(zoomStatus->text(), QStringLiteral("107%"));

    zoomStatus->click();
    QTRY_COMPARE(window.zoomDelta(), 0);
    QCOMPARE(window.zoomPercent(), 100);
    QCOMPARE(view->font().pixelSize(), 14);
    QCOMPARE(zoomStatus->text(), QStringLiteral("100%"));

    for (int i = 0; i < 20; ++i)
        QTest::keyClick(&window, Qt::Key_Equal, Qt::ControlModifier);
    QTRY_COMPARE(window.zoomDelta(), 12);
    QCOMPARE(window.zoomPercent(), 186);
    QCOMPARE(view->font().pixelSize(), 26);
    for (int i = 0; i < 20; ++i)
        QTest::keyClick(&window, Qt::Key_Minus, Qt::ControlModifier);
    QTRY_COMPARE(window.zoomDelta(), -4);
    QCOMPARE(window.zoomPercent(), 71);
    QCOMPARE(view->font().pixelSize(), 10);

    zoomStatus->click();
    QTRY_COMPARE(window.zoomDelta(), 0);
    QCOMPARE(view->font().pixelSize(), 14);
    window.close();

    AppConfigData saved;
    QString error;
    QVERIFY2(ConfigStore::load(dir.path(), &saved, &error, nullptr), qPrintable(error));
    QCOMPARE(saved.appearance.fontSize, 14);
}

void TestHomePage::chromeVisibilitySettingsHideBars()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = testShell();
    config.appearance.showStatusBar = false;
    MainWindow window(dir.path(), config, {}, false);
    window.resize(1000, 650);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    auto *status = window.findChild<WorkspaceStatusBar *>();
    QVERIFY(status);
    QVERIFY(status->isHidden());
    window.close();
}

void TestHomePage::i18nCatalogsLoadAndTranslate()
{
    QVERIFY(QFile::exists(QStringLiteral(":/i18n/zetty_en_US.qm")));
    QVERIFY(QFile::exists(QStringLiteral(":/i18n/zetty_zh_TW.qm")));

    const QString prevLang = I18n::activeLanguage();
    QCOMPARE(I18n::installTranslators(*QCoreApplication::instance(), QStringLiteral("en_US")),
             QStringLiteral("en_US"));
    QCOMPARE(QCoreApplication::translate("zetty", "设置"), QStringLiteral("Settings"));
    QCOMPARE(QCoreApplication::translate("SettingsAppearancePage", "界面语言"),
             QStringLiteral("Interface language"));
    QCOMPARE(QCoreApplication::translate("zetty", "连接已断开"), QStringLiteral("Disconnected"));

    QCOMPARE(I18n::installTranslators(*QCoreApplication::instance(), QStringLiteral("zh_TW")),
             QStringLiteral("zh_TW"));
    QCOMPARE(QCoreApplication::translate("zetty", "设置"), QStringLiteral("設定"));
    QCOMPARE(QCoreApplication::translate("zetty", "终端"), QStringLiteral("終端機"));
    QCOMPARE(QCoreApplication::translate("zetty", "连接已断开"), QStringLiteral("連線已中斷"));

    // Restore source language so subsequent tests see Simplified Chinese.
    I18n::installTranslators(*QCoreApplication::instance(),
                             prevLang.isEmpty() ? QStringLiteral("zh_CN") : prevLang);
    QCOMPARE(QCoreApplication::translate("zetty", "设置"), QStringLiteral("设置"));
}

void TestHomePage::themeFollowsSystemLightAndDark()
{
    ThemeManager &tm = ThemeManager::instance();
    const QString prevRequested = tm.requestedId();
    QSignalSpy spy(&tm, &ThemeManager::themeChanged);

    tm.setSystemDarkOverrideForTesting(1);
    tm.setTheme(ThemeManager::systemThemeId());
    QCOMPARE(tm.requestedId(), QStringLiteral("system"));
    QCOMPARE(tm.currentId(), QStringLiteral("tabby-dark"));
    QCOMPARE(tm.byId(QStringLiteral("system")).id, QStringLiteral("tabby-dark"));

    spy.clear();
    tm.setSystemDarkOverrideForTesting(0);
    QCOMPARE(tm.currentId(), QStringLiteral("daylight"));
    QCOMPARE(tm.byId(QStringLiteral("system")).id, QStringLiteral("daylight"));
    QVERIFY(spy.count() >= 1);

    spy.clear();
    tm.setSystemDarkOverrideForTesting(1);
    QCOMPARE(tm.currentId(), QStringLiteral("tabby-dark"));
    QVERIFY(spy.count() >= 1);

    tm.setSystemDarkOverrideForTesting(-1);
    tm.setTheme(prevRequested.isEmpty() ? QStringLiteral("tabby-dark") : prevRequested);
}

QTEST_MAIN(TestHomePage)
#include "test_homepage.moc"
