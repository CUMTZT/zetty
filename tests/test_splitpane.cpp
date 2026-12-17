#include "ui/MainWindow.h"
#include "ui/HomePage.h"
#include "ui/IconButton.h"
#include "ui/SftpPanel.h"
#include "ui/TerminalView.h"
#include "core/SftpClient.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QPushButton>
#include <QSplitter>
#include <QTemporaryDir>
#include <QTimer>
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
    void closeWaitsForPendingSftpCleanup();
    void closeCleanupWaitUsesSharedDeadline();
    void closeWaitsForMultipleActiveTransfers();
    void opensshStaysStartingUntilControlSocket();
};

static IconButton *buttonFor(Pane *pane, IconType type)
{
    for (auto *button : pane->findChildren<IconButton *>()) {
        if (button->iconType() == type)
            return button;
    }
    return nullptr;
}

static QByteArray fileContents(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QByteArray();
    return file.readAll();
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
    config.terminal.shell = QStringLiteral("/bin/sh");
    MainWindow window(configDir.path(), config, {}, false);
    QVERIFY(pendingRemoteCleanupCount() > 0);
    QVERIFY(!fileContents(markerPath).contains("cleanup-ran"));
    bool promptDelivered = false;
    SshPromptResponse promptResponse;
    QTimer::singleShot(0, &window, [&]() {
        SshPromptRequest prompt;
        prompt.type = SshPromptRequest::Password;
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
    config.terminal.shell = QStringLiteral("/bin/sh");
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
    config.terminal.shell = QStringLiteral("/bin/sh");
    config.session.restoreOnStartup = true;
    config.session.autoReconnectSsh = false;
    SshProfile profile;
    profile.id = QStringLiteral("multi-pane-sftp");
    profile.name = QStringLiteral("多窗格 SFTP");
    profile.host = QStringLiteral("127.0.0.1");
    profile.user = QStringLiteral("user");
    profile.backend = QStringLiteral("openssh");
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
: > "$ZERMINAL_TEST_READY"
while [ ! -f "$ZERMINAL_TEST_RELEASE" ]; do
    sleep 0.05
done
: > "$ZERMINAL_TEST_SOCKET"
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
    spec.environment.insert(QStringLiteral("ZERMINAL_TEST_READY"), readyPath);
    spec.environment.insert(QStringLiteral("ZERMINAL_TEST_RELEASE"), releasePath);
    spec.environment.insert(QStringLiteral("ZERMINAL_TEST_SOCKET"), socketPath);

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

QTEST_MAIN(TestSplitPane)
#include "test_splitpane.moc"
