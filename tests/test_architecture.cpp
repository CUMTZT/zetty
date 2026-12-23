#include "app/ApplicationContext.h"
#include "app/AutoReconnectCoordinator.h"
#include "app/ConfigRepository.h"
#include "app/SshPromptBroker.h"
#include "app/TunnelCoordinator.h"
#include "core/KnownHostsStore.h"
#include "core/LocalUploadPlanner.h"
#include "core/Logging.h"
#include "core/PromptDirectoryParser.h"
#include "core/PtyProcess.h"
#include "core/BuiltinSshBackend.h"
#include "core/CredentialVaultKey.h"
#include "core/DnsResolver.h"
#include "core/ITerminalTransport.h"
#include "core/Result.h"
#include "core/SftpDeleteScan.h"
#include "core/SftpDirectoryDownloadScan.h"
#include "core/SftpError.h"
#include "core/SftpPathUtils.h"
#include "core/SftpRetryPolicy.h"
#include "core/SftpSearchEngine.h"
#include "core/SftpTransferQueue.h"
#include "core/Socks5Protocol.h"
#include "core/SplitTreeModel.h"
#include "core/SshEndpointKey.h"
#include "core/TerminalEmulator.h"
#include "core/TerminalSelection.h"
#include "core/UnixFd.h"

#include <QFile>
#include <QFileInfo>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <atomic>

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

using namespace zerminal;

class TestArchitecture : public QObject {
    Q_OBJECT

private slots:
    void resultValueAndVoid();
    void uniqueFdClosesPipe();
    void sshEndpointKeyMatchesAndDigests();
    void splitTreeModelHelpers();
    void sftpPathUtilsAndErrors();
    void sftpTransferQueueLifecycle();
    void sftpDeleteScanAndSearchEngine();
    void sftpDirectoryDownloadScanAndUploadPlanner();
    void promptDirectoryParserCases();
    void knownHostsStoreCreatesPrivateFile();
    void socks5ProtocolHandshakeAndAuth();
    void configRepositoryDomainSignalsAndEphemeral();
    void sshPromptBrokerSerializesAndCancels();
    void applicationContextComposesServices();
    void autoReconnectCoordinatorBackoffAndLimits();
    void tunnelCoordinatorTrackingAndCleanup();
    void sftpRetryPolicyAndTerminalTransport();
    void dnsResolverNumericAndCancellation();
    void credentialVaultKeyEncodeAndParse();
    void loggingLevelConfiguration();
    void terminalSelectionStateAndTrim();
};

void TestArchitecture::resultValueAndVoid()
{
    const auto ok = Result<int, QString>::ok(42);
    QVERIFY(ok.isOk());
    QVERIFY(static_cast<bool>(ok));
    QCOMPARE(ok.value(), 42);

    const auto err = Result<int, QString>::err(QStringLiteral("boom"));
    QVERIFY(err.isErr());
    QCOMPARE(err.error(), QStringLiteral("boom"));

    const auto voidOk = Result<void, QString>::ok();
    QVERIFY(voidOk.isOk());
    const auto voidErr = Result<void, QString>::err(QStringLiteral("nope"));
    QVERIFY(voidErr.isErr());
    QCOMPARE(voidErr.error(), QStringLiteral("nope"));
}

void TestArchitecture::uniqueFdClosesPipe()
{
#ifdef Q_OS_UNIX
    int fds[2] = {-1, -1};
    QCOMPARE(::pipe(fds), 0);
    {
        UniqueFd readEnd(fds[0]);
        UniqueFd writeEnd(fds[1]);
        QVERIFY(readEnd.isValid());
        UniqueFd moved(std::move(writeEnd));
        QVERIFY(!writeEnd.isValid());
        QVERIFY(moved.isValid());
        QCOMPARE(moved.reset(), 0);
        QVERIFY(!moved.isValid());
    }
    char byte = 0;
    QCOMPARE(::read(fds[0], &byte, 1), ssize_t(-1));
#endif
}

void TestArchitecture::sshEndpointKeyMatchesAndDigests()
{
    SshProfile a;
    a.host = QStringLiteral("example.com");
    a.user = QStringLiteral("root");
    a.port = 22;
    a.backend = QStringLiteral("openssh");

    SshProfile b = a;
    b.backend = QStringLiteral("OPENSSH");
    QVERIFY(SshEndpointKey::sameConnection(a, b));

    JumpHost j;
    j.host = QStringLiteral("bastion.example.com");
    j.user = QStringLiteral("jump");
    j.port = 2222;

    const SshEndpointKey keyA(a, {j});
    const SshEndpointKey keyB(b, {j});
    QCOMPARE(keyA, keyB);
    QCOMPARE(keyA.stableDigest(), keyB.stableDigest());

    const SshEndpointKey keyNoJump(a, {});
    QVERIFY(keyA != keyNoJump);
    QVERIFY(keyA.stableDigest() != keyNoJump.stableDigest());
}

void TestArchitecture::splitTreeModelHelpers()
{
    SessionNodeState root;
    root.isSplit = true;
    root.children.append(SplitTreeModel::leafNode(SessionRequest::local()));
    root.children.append(SplitTreeModel::leafNode(SessionRequest::ssh(QStringLiteral("p1"))));
    QCOMPARE(SplitTreeModel::leafCount(root), 2);
    QVector<SessionRequest> leaves;
    SplitTreeModel::collectLeafRequests(root, &leaves);
    QCOMPARE(leaves.size(), 2);
    QVERIFY(leaves.at(0).isLocal);
    QCOMPARE(leaves.at(1).profileId, QStringLiteral("p1"));
}

void TestArchitecture::sftpPathUtilsAndErrors()
{
    QCOMPARE(normalizedRemotePath(QStringLiteral("//root/go//")), QStringLiteral("/root/go"));
    QCOMPARE(joinRemoteChildPath(QStringLiteral("/root"), QStringLiteral("file.txt")),
             QStringLiteral("/root/file.txt"));
    QCOMPARE(joinRemoteChildPath(QStringLiteral("/root"), QStringLiteral("../evil")), QString());
    QCOMPARE(resolveEnteredRemotePath(QStringLiteral("../etc"), QStringLiteral("/var/log"),
                                      QStringLiteral("/root")),
             QStringLiteral("/var/etc"));

    QCOMPARE(classifySftpError(QStringLiteral("Permission denied（SFTP 3）")).code,
             SftpErrorCode::PermissionDenied);
    QCOMPARE(classifySftpError(QStringLiteral("No such file（SFTP 2）")).code,
             SftpErrorCode::NotFound);
    QCOMPARE(classifySftpError(QStringLiteral("连接丢失（SFTP 7）")).code,
             SftpErrorCode::ConnectionLost);
    QVERIFY(classifySftpError(QStringLiteral("connection timed out")).isTransient());
    QCOMPARE(classifySftpError(QStringLiteral("connection timed out")).code,
             SftpErrorCode::Timeout);
    QCOMPARE(classifySftpError(QStringLiteral("认证失败")).code,
             SftpErrorCode::AuthFailed);
}

void TestArchitecture::sftpTransferQueueLifecycle()
{
    SftpTransferQueue queue;
    SftpTransferTask a;
    a.upload = true;
    a.localPath = QStringLiteral("/tmp/a");
    a.remotePath = QStringLiteral("/root/a");
    SftpTransferTask b = a;
    b.localPath = QStringLiteral("/tmp/b");
    b.remotePath = QStringLiteral("/root/b");
    SftpTransferTask c = a;
    c.localPath = QStringLiteral("/tmp/c");
    c.remotePath = QStringLiteral("/root/c");

    queue.submitBatch({a, b, c}, true);
    QCOMPARE(queue.pendingCount(), 3);
    QVERIFY(!queue.hasCurrent());
    const quint64 idA = queue.pending().at(0).id;
    const quint64 idB = queue.pending().at(1).id;
    const quint64 idC = queue.pending().at(2).id;
    QVERIFY(idA != 0 && idB != idA && idC != idB);

    QVERIFY(queue.movePending(idC, -2));
    QCOMPARE(queue.pending().at(0).id, idC);
    QVERIFY(!queue.movePending(idC, -1));

    const auto removed = queue.removePending(idB);
    QVERIFY(removed.has_value());
    QCOMPARE(removed->state, SftpTransferTask::State::Canceled);
    QCOMPARE(queue.pendingCount(), 2);

    const auto active = queue.takeNextPending();
    QVERIFY(active.has_value());
    QCOMPARE(active->id, idC);
    QCOMPARE(active->state, SftpTransferTask::State::Active);
    QCOMPARE(queue.activeOrPendingCount(), 2);

    const auto failed =
        queue.finishCurrent(SftpTransferTask::State::Failed, QStringLiteral("boom"));
    QVERIFY(failed.has_value());
    QCOMPARE(queue.failedCount(), 1);
    queue.removeFailedMatching({*failed});
    QCOMPARE(queue.failedCount(), 0);

    QCOMPARE(queue.cancelAllPending(), 1);
    QCOMPARE(queue.pendingCount(), 0);
    QVERIFY(queue.hasHistory());

    for (int i = 0; i < SftpTransferQueue::kMaxHistoryEntries + 10; ++i) {
        SftpTransferTask h = a;
        h.id = static_cast<quint64>(1000 + i);
        queue.appendFinished(h);
    }
    QCOMPARE(queue.finished().size(), SftpTransferQueue::kMaxHistoryEntries);
}

void TestArchitecture::sftpDeleteScanAndSearchEngine()
{
    SftpDeleteScan del;
    del.start({SftpDeleteScan::Seed{QStringLiteral("/root/dir"), true, false}});
    QCOMPARE(del.takeNextDirectory(), QStringLiteral("/root/dir"));
    SftpEntry sub;
    sub.name = QStringLiteral("sub");
    sub.isDirectory = true;
    SftpEntry bad;
    bad.name = QStringLiteral("../escape");
    SftpEntry file;
    file.name = QStringLiteral("a.txt");
    file.isRegularFile = true;
    QVERIFY(del.processListing(QStringLiteral("/root/dir"), {sub, bad, file}));
    QCOMPARE(del.nonEmptyTopLevelDirCount(), 1);
    QCOMPARE(del.files(), QStringList{QStringLiteral("/root/dir/a.txt")});
    QCOMPARE(del.takeNextDirectory(), QStringLiteral("/root/dir/sub"));
    QVERIFY(del.processListing(QStringLiteral("/root/dir/sub"), {}));
    QVERIFY(del.takeNextDirectory().isEmpty());

    SftpSearchEngine search;
    SftpSearchLimits limits;
    limits.maxDirectories = 4;
    limits.maxEntries = 10;
    limits.maxResults = 2;
    search.setLimits(limits);
    search.start(QStringLiteral("/root"), QStringLiteral("*.txt"),
                 SftpSearchMode::Glob, true);
    QString next;
    QCOMPARE(search.takeNextDirectory(&next), SftpSearchEngine::NextStep::List);
    QCOMPARE(next, QStringLiteral("/root"));
    SftpEntry f2 = file;
    f2.name = QStringLiteral("b.txt");
    SftpEntry f3 = file;
    f3.name = QStringLiteral("c.txt");
    // Hits cap at 2 and stop cleanly.
    QVERIFY(!search.processListing(QStringLiteral("/root"), {sub, file, f2, f3}));
    QVERIFY(search.isTruncated());
    QCOMPARE(search.hits().size(), 2);
    search.finish();
    QVERIFY(!search.isRunning());
    QVERIFY(search.isActive());
    search.reset();
    QVERIFY(!search.isActive());
}

void TestArchitecture::sftpDirectoryDownloadScanAndUploadPlanner()
{
    SftpDirectoryDownloadScan dl;
    dl.start(QStringLiteral("/remote/root//"), QStringLiteral("/tmp/out"));
    QVERIFY(dl.isActive());
    const auto rootDir = dl.takeNextDirectory();
    QCOMPARE(rootDir.remotePath, QStringLiteral("/remote/root"));
    QCOMPARE(rootDir.localPath, QStringLiteral("/tmp/out"));

    SftpEntry dot;
    dot.name = QStringLiteral(".");
    dot.isDirectory = true;
    SftpEntry badName;
    badName.name = QStringLiteral("a/b");
    badName.isRegularFile = true;
    SftpEntry symlink;
    symlink.name = QStringLiteral("link");
    symlink.isSymlink = true;
    symlink.isDirectory = true;
    SftpEntry sub;
    sub.name = QStringLiteral("sub");
    sub.isDirectory = true;
    SftpEntry file;
    file.name = QStringLiteral("data.bin");
    file.isRegularFile = true;
    file.size = 1234;
    QCOMPARE(dl.processListing(rootDir.remotePath, {dot, badName, symlink, sub, file}),
             SftpDirectoryDownloadScan::ListingStatus::Ok);
    // badName and symlink skipped; dot ignored without incrementing skipped.
    QCOMPARE(dl.skippedCount(), 2);
    QCOMPARE(dl.files().size(), 1);
    QCOMPARE(dl.files().at(0).localPath, QStringLiteral("/tmp/out/data.bin"));
    QCOMPARE(dl.files().at(0).size, qint64(1234));
    QCOMPARE(dl.localDirectories(),
             (QStringList{QStringLiteral("/tmp/out"), QStringLiteral("/tmp/out/sub")}));
    const auto subDir = dl.takeNextDirectory();
    QCOMPARE(subDir.remotePath, QStringLiteral("/remote/root/sub"));
    QCOMPARE(dl.takeNextDirectory().remotePath, QString());
    dl.requestCancel();
    QVERIFY(dl.isCancelRequested());
    dl.clear();
    QVERIFY(!dl.isActive());
    QVERIFY(!dl.isCancelRequested());

    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString rootPath = temp.filePath(QStringLiteral("proj"));
    QVERIFY(QDir().mkpath(rootPath + QStringLiteral("/nested")));
    QFile f(rootPath + QStringLiteral("/nested/hello.txt"));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("hi");
    f.close();
#ifdef Q_OS_UNIX
    QVERIFY(QFile::link(rootPath, rootPath + QStringLiteral("/loop")));
#endif

    LocalUploadPlanner::Plan plan;
    QString error;
    QVERIFY2(LocalUploadPlanner::collectDirectory(
                 rootPath, QStringLiteral("/remote/proj"), &plan, &error),
             qPrintable(error));
    QCOMPARE(plan.remoteDirectories,
             (QStringList{QStringLiteral("/remote/proj"),
                          QStringLiteral("/remote/proj/nested")}));
    QCOMPARE(plan.files.size(), 1);
    QCOMPARE(plan.files.at(0).remotePath,
             QStringLiteral("/remote/proj/nested/hello.txt"));
#ifdef Q_OS_UNIX
    QCOMPARE(plan.skipped, 1);
    LocalUploadPlanner::Plan symPlan;
    QVERIFY(!LocalUploadPlanner::collectDirectory(
        rootPath + QStringLiteral("/loop"), QStringLiteral("/remote/loop"),
        &symPlan, &error));
#endif
    std::atomic<bool> cancel{true};
    LocalUploadPlanner::Plan canceledPlan;
    error.clear();
    QVERIFY(!LocalUploadPlanner::collectDirectory(
        rootPath, QStringLiteral("/remote/proj"), &canceledPlan, &error, &cancel));
    QVERIFY(canceledPlan.files.isEmpty());
    QVERIFY(canceledPlan.remoteDirectories.isEmpty());
    QVERIFY(error.contains(QStringLiteral("取消")));

    LocalUploadPlanner planner;
    planner.start(std::move(plan));
    QVERIFY(planner.isActive());
    QVERIFY(planner.hasDirectories());
    QCOMPARE(planner.takeNextDirectory(), QStringLiteral("/remote/proj"));
    QCOMPARE(planner.takeNextDirectory(), QStringLiteral("/remote/proj/nested"));
    QVERIFY(!planner.hasPendingDirectories());
    planner.requestCancel();
    QVERIFY(planner.isCancelRequested());
    planner.clear();
    QVERIFY(!planner.isActive());
}

void TestArchitecture::promptDirectoryParserCases()
{
    QCOMPARE(PromptDirectoryParser::extractFromLine(
                 QStringLiteral("root@host:/var/log# "), false),
             QStringLiteral("/var/log"));
    QCOMPARE(PromptDirectoryParser::extractFromLine(
                 QStringLiteral("[user@host ~/my dir]$ ls"), false),
             QStringLiteral("~/my dir"));
    QCOMPARE(PromptDirectoryParser::extractFromLine(
                 QStringLiteral("(venv) user@host:/opt/app$ "), false),
             QStringLiteral("/opt/app"));
    QCOMPARE(PromptDirectoryParser::extractFromLine(
                 QStringLiteral("error: scp user@host:/var/log failed"), false),
             QString());

    TerminalEmulator emu;
    emu.resize(80, 24);
    emu.feed("user@host:/etc/nginx\r\n$ ");
    QCOMPARE(PromptDirectoryParser::parse(emu), QStringLiteral("/etc/nginx"));
    emu.feed("\033[?1049hroot@host:/tmp# ");
    QCOMPARE(PromptDirectoryParser::parse(emu), QString());
}

void TestArchitecture::knownHostsStoreCreatesPrivateFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("known_hosts"));
    QString error;
    QVERIFY2(KnownHostsStore::appendEntry(path, QStringLiteral("example.com"), 2222,
                                          QStringLiteral("ssh-ed25519"),
                                          QByteArray("fake-key-blob"), &error),
             qPrintable(error));
    const QFileInfo info(path);
    QVERIFY(info.exists());
#ifdef Q_OS_UNIX
    const auto perms = info.permissions();
    QVERIFY(!(perms & QFileDevice::ReadGroup));
    QVERIFY(!(perms & QFileDevice::WriteGroup));
    QVERIFY(!(perms & QFileDevice::ReadOther));
    QVERIFY(!(perms & QFileDevice::WriteOther));
#endif
    QVERIFY2(KnownHostsStore::appendEntry(path, QStringLiteral("second.example"), 22,
                                          QStringLiteral("ssh-ed25519"),
                                          QByteArray("second-blob"), &error),
             qPrintable(error));
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QList<QByteArray> lines = file.readAll().trimmed().split('\n');
    QCOMPARE(lines.size(), 2);
    QVERIFY(lines.at(0).startsWith("[example.com]:2222 ssh-ed25519 "));
    QVERIFY(lines.at(1).startsWith("second.example ssh-ed25519 "));
}

void TestArchitecture::socks5ProtocolHandshakeAndAuth()
{
    QVERIFY(constantTimeEquals(QByteArray("secret"), QByteArray("secret")));
    QVERIFY(!constantTimeEquals(QByteArray("secret"), QByteArray("secreT")));
    QVERIFY(!constantTimeEquals(QByteArray("short"), QByteArray("longer")));

    // Authenticated handshake with pipelined Greeting + Auth + domain Request.
    Socks5Config auth;
    auth.authEnabled = true;
    auth.username = QStringLiteral("alice");
    auth.password = QStringLiteral("p@ss");

    Socks5Stage stage = Socks5Stage::Greeting;
    QByteArray in("\x05\x02\x00\x02", 4);
    in.append(QByteArray("\x01\x05" "alice" "\x04" "p@ss", 12));
    in.append(QByteArray("\x05\x01\x00\x03\x0b" "example.com" "\x00\x50", 18));
    in.append(QByteArray("GET /"));
    QByteArray out;

    QCOMPARE(advanceSocks5(&stage, &in, &out, auth).step, Socks5Step::Continue);
    QCOMPARE(stage, Socks5Stage::Auth);
    QCOMPARE(advanceSocks5(&stage, &in, &out, auth).step, Socks5Step::Continue);
    QCOMPARE(stage, Socks5Stage::Request);
    const Socks5Result req = advanceSocks5(&stage, &in, &out, auth);
    QCOMPARE(req.step, Socks5Step::OpenChannel);
    QCOMPARE(req.target.host, QStringLiteral("example.com"));
    QCOMPARE(req.target.port, 80);
    QCOMPARE(in, QByteArray("GET /"));
    QCOMPARE(out, QByteArray("\x05\x02\x01\x00", 4));

    // Wrong password fails cleanly.
    stage = Socks5Stage::Auth;
    in = QByteArray("\x01\x05" "alice" "\x03" "bad", 11);
    out.clear();
    QCOMPARE(advanceSocks5(&stage, &in, &out, auth).step, Socks5Step::Failed);
    QCOMPARE(stage, Socks5Stage::Failed);
    QCOMPARE(out, QByteArray("\x01\x01", 2));

    // No-auth IPv4 request + partial read handling.
    Socks5Config noAuth;
    stage = Socks5Stage::Greeting;
    in = QByteArray("\x05\x01", 2);
    out.clear();
    QCOMPARE(advanceSocks5(&stage, &in, &out, noAuth).step, Socks5Step::NeedMoreData);
    in.append('\x00');
    QCOMPARE(advanceSocks5(&stage, &in, &out, noAuth).step, Socks5Step::Continue);
    QCOMPARE(stage, Socks5Stage::Request);
    in = QByteArray("\x05\x01\x00\x01\x7f\x00\x00\x01\x01\xbb", 10);
    const Socks5Result ipv4 = advanceSocks5(&stage, &in, &out, noAuth);
    QCOMPARE(ipv4.step, Socks5Step::OpenChannel);
    QCOMPARE(ipv4.target.host, QStringLiteral("127.0.0.1"));
    QCOMPARE(ipv4.target.port, 443);

    // Unsupported command (BIND) returns 0x07 reply.
    stage = Socks5Stage::Request;
    in = QByteArray("\x05\x02\x00\x01\x7f\x00\x00\x01\x00\x50", 10);
    out.clear();
    QCOMPARE(advanceSocks5(&stage, &in, &out, noAuth).step, Socks5Step::Failed);
    QCOMPARE(out, socks5Reply(0x07));
}

void TestArchitecture::configRepositoryDomainSignalsAndEphemeral()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData initial;
    ConfigRepository repo(dir.path(), initial);

    SshProfile quick;
    quick.id = QStringLiteral("ephem-1");
    quick.host = QStringLiteral("quick.example");
    repo.registerEphemeralProfile(quick);
    QCOMPARE(repo.launchConfig().profiles.size(), 1);
    repo.pruneEphemeralProfiles({});
    QVERIFY(!repo.hasEphemeralProfiles());
    QVERIFY(repo.launchConfig().profiles.isEmpty());

    QSignalSpy appearanceSpy(&repo, &ConfigRepository::appearanceChanged);
    QSignalSpy profilesSpy(&repo, &ConfigRepository::profilesChanged);
    AppConfigData updated = repo.data();
    updated.appearance.themeId = QStringLiteral("nord");
    repo.applySettings(updated);
    QCOMPARE(appearanceSpy.count(), 1);
    QCOMPARE(profilesSpy.count(), 1);
    QCOMPARE(repo.data().appearance.themeId, QStringLiteral("nord"));
}

void TestArchitecture::sshPromptBrokerSerializesAndCancels()
{
    SshPromptBroker broker;
    int presented = 0;
    bool cancelledBeforeSecond = false;
    QStringList results;
    broker.setPresenter([&](const SshPromptRequest &req, SshPromptCancelledCallback) {
        ++presented;
        SshPromptResponse resp;
        resp.accepted = true;
        resp.secret = req.user;
        if (presented == 1) {
            // Enqueue another async prompt while the first is in flight.
            broker.handleAsync(
                req,
                [&](SshPromptResponse r) { results.append(r.secret); },
                [&]() { return cancelledBeforeSecond; });
        }
        return resp;
    });

    SshPromptRequest r1;
    r1.user = QStringLiteral("first");
    SshPromptRequest r2;
    r2.user = QStringLiteral("second");
    broker.handleAsync(r1, [&](SshPromptResponse r) { results.append(r.secret); });
    broker.handleAsync(r2, [&](SshPromptResponse r) { results.append(r.secret); });
    QTRY_COMPARE(results.size(), 3);
    QCOMPARE(results.at(0), QStringLiteral("first"));
    QCOMPARE(results.at(1), QStringLiteral("second"));
    QCOMPARE(results.at(2), QStringLiteral("first"));
    QVERIFY(!broker.isProcessing());

    bool secondCancelled = true;
    SshPromptResponse cancelledResp;
    cancelledResp.accepted = true;
    broker.handleAsync(
        r2,
        [&](SshPromptResponse r) { cancelledResp = r; },
        [&]() { return secondCancelled; });
    QVERIFY(!cancelledResp.accepted);

    broker.setBlocked(true);
    QVERIFY(broker.isBlocked());
    bool blockedRespAccepted = true;
    broker.handleAsync(r1, [&](SshPromptResponse r) { blockedRespAccepted = r.accepted; });
    QVERIFY(!blockedRespAccepted);
}

void TestArchitecture::applicationContextComposesServices()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    ApplicationContext ctx(dir.path(), config);
    QCOMPARE(ctx.configRepository().configDir(), QDir::cleanPath(dir.path()));
    QVERIFY(!ctx.vault().isUnlocked());
    QVERIFY(!ctx.promptBroker().isProcessing());
    QVERIFY(ctx.tunnelManager().activeTunnelIds().isEmpty());
}

void TestArchitecture::autoReconnectCoordinatorBackoffAndLimits()
{
    QCOMPARE(AutoReconnectCoordinator::backoffDelaySeconds(3, 1), 3);
    QCOMPARE(AutoReconnectCoordinator::backoffDelaySeconds(3, 2), 6);
    QCOMPARE(AutoReconnectCoordinator::backoffDelaySeconds(3, 3), 12);
    QCOMPARE(AutoReconnectCoordinator::backoffDelaySeconds(30, 3), 60);
    QCOMPARE(AutoReconnectCoordinator::backoffDelaySeconds(0, 1), 1);

    SessionSettings settings;
    settings.autoReconnectOnDisconnect = true;
    settings.reconnectInterval = 1;
    settings.reconnectAttempts = 2;
    QObject target;
    QStringList statuses;
    int cleared = 0;

    AutoReconnectCoordinator coordinator;
    coordinator.setCallbacks({
        []() { return false; },
        [&]() { return settings; },
        [&](QObject *, const QString &msg) { statuses.append(msg); },
        [&](QObject *) { ++cleared; },
        [](QObject *) { return false; },
    });

    // Unestablished disconnect when not tracking is ignored.
    coordinator.handleSessionEndedUnexpectedly(&target, false);
    QVERIFY(!coordinator.isTracking(&target));

    coordinator.handleSessionEndedUnexpectedly(&target, true);
    QVERIFY(coordinator.isTracking(&target));
    QCOMPARE(statuses.size(), 1);
    coordinator.schedule(&target);
    QCOMPARE(statuses.size(), 2);
    // Third schedule exceeds maxAttempts (2), reports stop message and clears tracking.
    coordinator.schedule(&target);
    QCOMPARE(statuses.size(), 3);
    QVERIFY(statuses.last().contains(QStringLiteral("已停止重试")));
    QVERIFY(!coordinator.isTracking(&target));

    coordinator.schedule(&target);
    QVERIFY(coordinator.isTracking(&target));
    coordinator.cancel(&target, true);
    QVERIFY(!coordinator.isTracking(&target));
    QCOMPARE(cleared, 1);

    // Object destruction cleans tracking automatically.
    auto *ephemeral = new QObject;
    coordinator.schedule(ephemeral);
    QVERIFY(coordinator.isTracking(ephemeral));
    delete ephemeral;
    QVERIFY(!coordinator.isTracking(ephemeral));
}

void TestArchitecture::tunnelCoordinatorTrackingAndCleanup()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData data;
    ConfigRepository repo(dir.path(), data);
    SshTunnelManager manager;
    TunnelCoordinator coordinator(&repo, &manager);

    // Safe no-op on unknown tunnel and clean tracking reset.
    coordinator.handleTunnelStateChanged(QStringLiteral("missing"));
    QVERIFY(coordinator.pendingAuthRetries().isEmpty());
    QVERIFY(coordinator.autoOpenedAuth().isEmpty());
    coordinator.retryPendingForProfile(QStringLiteral("p1"));
    coordinator.stopRemovedTunnels();
    coordinator.startAutoStartTunnels();
    coordinator.clearTracking();
}

void TestArchitecture::sftpRetryPolicyAndTerminalTransport()
{
    QCOMPARE(SftpRetryPolicy::maxAttempts(0), 1);
    QCOMPARE(SftpRetryPolicy::maxAttempts(5), 5);
    QCOMPARE(SftpRetryPolicy::backoffDelayMs(1000, 1), 1000);
    QCOMPARE(SftpRetryPolicy::backoffDelayMs(1000, 2), 2000);
    QCOMPARE(SftpRetryPolicy::backoffDelayMs(1000, 10), SftpRetryPolicy::kMaxBackoffMs);
    QCOMPARE(SftpRetryPolicy::backoffDelaySeconds(5, 3), 20);
    QVERIFY(SftpRetryPolicy::shouldScheduleReconnect(true, false, 0, 3));
    QVERIFY(!SftpRetryPolicy::shouldScheduleReconnect(false, false, 0, 3));
    QVERIFY(!SftpRetryPolicy::shouldScheduleReconnect(true, true, 0, 3));
    QVERIFY(!SftpRetryPolicy::shouldScheduleReconnect(true, false, 3, 3));
    QVERIFY(SftpRetryPolicy::isTransient(QStringLiteral("connection timed out")));
    QVERIFY(!SftpRetryPolicy::isTransient(QStringLiteral("Permission denied（SFTP 3）")));

    PtyProcess pty;
    ITerminalTransport *ptyTransport = &pty;
    QVERIFY(!ptyTransport->isAsyncWriteManaged());
    QVERIFY(!ptyTransport->isTransportRunning());
    QVERIFY(!ptyTransport->hasForegroundJob());

    BuiltinSshBackend ssh;
    ITerminalTransport *sshTransport = &ssh;
    QVERIFY(sshTransport->isAsyncWriteManaged());
    QVERIFY(!sshTransport->isTransportRunning());
    QCOMPARE(sshTransport->writeCapacity(), BuiltinSshBackend::maxInputBufferBytes());
}

void TestArchitecture::dnsResolverNumericAndCancellation()
{
    std::atomic<bool> cancel{false};
    std::vector<ResolvedAddress> addresses;
    QString error;
    QVERIFY2(resolveHostAddresses(QStringLiteral("127.0.0.1"), 2222, 1000,
                                  cancel, &addresses, &error),
             qPrintable(error));
    QVERIFY(!addresses.empty());
    QCOMPARE(addresses.front().family, AF_INET);
    QCOMPARE(addresses.front().socktype, SOCK_STREAM);
    QVERIFY(addresses.front().length > 0);

    cancel.store(true);
    addresses.clear();
    error.clear();
    QVERIFY(!resolveHostAddresses(QStringLiteral("localhost"), 22, 1000,
                                  cancel, &addresses, &error));
    QVERIFY(addresses.empty());
    QVERIFY(error.contains(QStringLiteral("取消")));
}

void TestArchitecture::credentialVaultKeyEncodeAndParse()
{
    QCOMPARE(CredentialVaultKey::profile(QStringLiteral("p1"),
                                         CredentialVaultKey::Kind::Password),
             QStringLiteral("profile:p1:password"));
    QCOMPARE(CredentialVaultKey::jump(QStringLiteral("j1"),
                                      CredentialVaultKey::Kind::Passphrase),
             QStringLiteral("jump:j1:passphrase"));
    QCOMPARE(CredentialVaultKey::tunnel(QStringLiteral("t1"),
                                        CredentialVaultKey::Kind::SocksPassword),
             QStringLiteral("tunnel:t1:socks-password"));

    CredentialVaultKey::Parts parts;
    QVERIFY(CredentialVaultKey::parse(QStringLiteral("profile:p1:password"), &parts));
    QCOMPARE(parts.owner, CredentialVaultKey::Owner::Profile);
    QCOMPARE(parts.id, QStringLiteral("p1"));
    QCOMPARE(parts.kind, CredentialVaultKey::Kind::Password);

    QVERIFY(CredentialVaultKey::parse(QStringLiteral("jump:j1:passphrase"), &parts));
    QCOMPARE(parts.owner, CredentialVaultKey::Owner::Jump);
    QCOMPARE(parts.kind, CredentialVaultKey::Kind::Passphrase);

    QVERIFY(CredentialVaultKey::parse(QStringLiteral("tunnel:t1:socks-password"), &parts));
    QCOMPARE(parts.owner, CredentialVaultKey::Owner::Tunnel);
    QCOMPARE(parts.kind, CredentialVaultKey::Kind::SocksPassword);

    QVERIFY(!CredentialVaultKey::parse(QStringLiteral("profile::password"), &parts));
    QVERIFY(!CredentialVaultKey::parse(QStringLiteral("profile:p1:unknown"), &parts));
    QVERIFY(!CredentialVaultKey::parse(QStringLiteral("unknown:p1:password"), &parts));
}

void TestArchitecture::loggingLevelConfiguration()
{
    struct ResetLoggingRules {
        ~ResetLoggingRules() { QLoggingCategory::setFilterRules(QString()); }
    } reset;
    QVERIFY(!configureLogLevel(QString()));
    QVERIFY(!configureLogLevel(QStringLiteral("bogus")));
    QVERIFY(configureLogLevel(QStringLiteral("debug")));
    QVERIFY(QLoggingCategory("zerminal.test").isDebugEnabled());
    QVERIFY(configureLogLevel(QStringLiteral("info")));
    QVERIFY(!QLoggingCategory("zerminal.test").isDebugEnabled());
    QVERIFY(QLoggingCategory("zerminal.test").isInfoEnabled());
    QVERIFY(configureLogLevel(QStringLiteral("warning")));
    QVERIFY(!QLoggingCategory("zerminal.test").isInfoEnabled());
    QVERIFY(QLoggingCategory("zerminal.test").isWarningEnabled());
    QVERIFY(configureLogLevel(QStringLiteral("error")));
    QVERIFY(!QLoggingCategory("zerminal.test").isWarningEnabled());
    QVERIFY(QLoggingCategory("zerminal.test").isCriticalEnabled());
}

void TestArchitecture::terminalSelectionStateAndTrim()
{
    TerminalSelection selection;
    QVERIFY(!selection.isActive());
    QVERIFY(!selection.isDragging());

    selection.beginDrag(QPoint(2, 3));
    QVERIFY(selection.isDragging());
    QVERIFY(!selection.isActive());
    selection.extendDrag(QPoint(5, 3));
    QVERIFY(selection.isActive());
    QVERIFY(selection.contains(3, 4));
    QVERIFY(!selection.contains(3, 1));
    QVERIFY(!selection.contains(2, 4));
    selection.finishDrag();
    QVERIFY(!selection.isDragging());
    QVERIFY(selection.isActive());

    selection.trimTop(2);
    QVERIFY(selection.isActive());
    QCOMPARE(selection.anchor(), QPoint(2, 1));
    QCOMPARE(selection.head(), QPoint(5, 1));
    selection.trimTop(2);
    QVERIFY(!selection.isActive());
    QVERIFY(!selection.isDragging());

    selection.setActiveRange(QPoint(4, 4), QPoint(1, 1));
    const TerminalSelection::Range range = selection.normalizedRange();
    QCOMPARE(range.first, QPoint(1, 1));
    QCOMPARE(range.second, QPoint(4, 4));
    QVERIFY(selection.contains(1, 2));
    QVERIFY(!selection.contains(1, 0));

    selection.beginDrag(QPoint(3, 2));
    selection.trimTop(3);
    QVERIFY(!selection.isActive());
    QVERIFY(!selection.isDragging());
}

QTEST_GUILESS_MAIN(TestArchitecture)
#include "test_architecture.moc"
