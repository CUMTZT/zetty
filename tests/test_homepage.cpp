#include "app/ConfigRepository.h"
#include "ui/HomePage.h"
#include "ui/HostTreeSidebar.h"
#include "ui/IconButton.h"
#include "ui/MainWindow.h"
#include "ui/Editors.h"
#include "ui/TabPage.h"
#include "ui/TunnelDialogs.h"
#include "core/ConfigStore.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QLineEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QSplitter>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QTreeWidget>
#include <QtTest>

#include <functional>

using namespace zerminal;

class TestHomePage : public QObject {
    Q_OBJECT

private slots:
    void emptyStateAndCloseLastTab();
    void restoredSessionSkipsHome();
    void quickConnectCreatesEphemeralTab();
    void autoStartsTunnelsAtLaunch();
    void opensTerminalAndRetriesTunnel();
    void tunnelManagerOpensModeless();
    void hostTreeSidebarGroupsSearchAndCollapse();
    void hostTreeSidebarStaysHiddenInNarrowWindow();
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
    config.terminal.shell = QStringLiteral("/bin/sh");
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
    config.terminal.shell = QStringLiteral("/bin/sh");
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
    config.terminal.shell = QStringLiteral("/bin/sh");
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
    config.terminal.shell = QStringLiteral("/bin/sh");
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
    QCOMPARE(tree->topLevelItemCount(), 3);
    QTreeWidgetItem *recent = findItem(QStringLiteral("最近连接"));
    QVERIFY(recent);
    QCOMPARE(recent->text(1), QStringLiteral("1"));
    QCOMPARE(recent->childCount(), 1);
    QCOMPARE(recent->child(0)->text(0), QStringLiteral("prod-web"));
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
    config.terminal.shell = QStringLiteral("/bin/sh");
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

QTEST_MAIN(TestHomePage)
#include "test_homepage.moc"
