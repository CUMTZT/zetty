#include "PrivateFileCheck.h"
#include "TestShell.h"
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
#include "core/RemoteTempTracker.h"
#include "core/SecretBuffer.h"
#include "core/BuiltinSshBackend.h"
#include "core/ByteQueue.h"
#include "core/CredentialVaultKey.h"
#include "core/DnsResolver.h"
#include "core/ITerminalTransport.h"
#include "core/Result.h"
#include "core/SftpDeleteScan.h"
#include "core/SftpDirectoryDownloadScan.h"
#include "core/SftpEntryFormat.h"
#include "core/SftpEntryModel.h"
#include "core/SftpError.h"
#include "core/SftpOperationState.h"
#include "core/SessionLauncher.h"
#include "core/SftpPathUtils.h"
#include "core/SftpRetryPolicy.h"
#include "core/SftpSearchEngine.h"
#include "core/SftpTransferQueue.h"
#include "core/SftpTreeScanner.h"
#include "core/Socks5Protocol.h"
#include "core/SplitTreeModel.h"
#include "core/SshEndpointKey.h"
#include "core/SshTunnelManager.h"
#include "core/SshValidation.h"
#include "core/TerminalCompactCell.h"
#include "core/TerminalEmulator.h"
#include "core/TerminalSelection.h"
#include "core/UnixFd.h"

#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <atomic>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace zerminal;

class TestArchitecture : public QObject {
    Q_OBJECT

private slots:
    void resultValueAndVoid();
    void byteQueueRingWrapAndGrow();
    void uniqueFdClosesPipe();
    void sshEndpointKeyMatchesAndDigests();
    void sshValidationHelpers();
    void splitTreeModelHelpers();
    void sftpPathUtilsAndErrors();
    void sftpTransferQueueLifecycle();
    void sftpDeleteScanAndSearchEngine();
    void sftpDirectoryDownloadScanAndUploadPlanner();
    void remoteTempTrackerLifecycle();
    void secretBufferLifecycle();
    void sftpBfsQueueOrdering();
    void sftpEntryModelFormattingAndSorting();
    void sftpOperationCoordinatorStateTransitions();
    void promptDirectoryParserCases();
    void knownHostsStoreCreatesPrivateFile();
    void socks5ProtocolHandshakeAndAuth();
    void configRepositoryDomainSignalsAndEphemeral();
    void configRepositoryProfileMutations();
    void configRepositoryTunnelMutations();
    void sshPromptBrokerSerializesAndCancels();
    void applicationContextComposesServices();
    void autoReconnectCoordinatorBackoffAndLimits();
    void tunnelCoordinatorTrackingAndCleanup();
    void sshTunnelProxyAuthPromptLifecycle();
    void sftpRetryPolicyAndTerminalTransport();
    void dnsResolverNumericAndCancellation();
    void credentialVaultKeyEncodeAndParse();
    void loggingLevelConfiguration();
    void terminalCompactCellAndGlyphPool();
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

void TestArchitecture::byteQueueRingWrapAndGrow()
{
    ByteQueue queue(8);
    QVERIFY(queue.isEmpty());
    QCOMPARE(queue.size(), 0);
    QCOMPARE(queue.capacity(), 8);
    QCOMPARE(queue.contiguousSize(), 0);
    QVERIFY(queue.contiguousData() == nullptr);
    QVERIFY(queue.prefix(4).isEmpty());

    queue.append(QByteArray("abcd"));
    QCOMPARE(queue.size(), 4);
    QCOMPARE(queue.consume(2), 2);
    QCOMPARE(queue.prefix(10), QByteArray("cd"));
    QCOMPARE(QByteArray(queue.contiguousData(), queue.contiguousSize()),
             QByteArray("cd"));

    queue.append(QByteArray("efghi"));
    QCOMPARE(queue.size(), 7);
    QCOMPARE(queue.contiguousSize(), 6);
    QCOMPARE(QByteArray(queue.contiguousData(), queue.contiguousSize()),
             QByteArray("cdefgh"));
    QCOMPARE(queue.prefix(7), QByteArray("cdefghi"));
    QCOMPARE(queue.copyRange(3, 4), QByteArray("fghi"));
    QCOMPARE(queue.copyRange(5, 10), QByteArray("hi"));
    QVERIFY(queue.copyRange(7, 1).isEmpty());
    QCOMPARE(queue.consume(6), 6);
    QCOMPARE(queue.size(), 1);
    QCOMPARE(queue.contiguousSize(), 1);
    QCOMPARE(QByteArray(queue.contiguousData(), 1), QByteArray("i"));
    QCOMPARE(queue.consume(10), 1);
    QVERIFY(queue.isEmpty());
    QCOMPARE(queue.consume(1), 0);

    ByteQueue grow(4);
    const char raw[] = "ab";
    grow.append(raw, 2);
    grow.consume(1);
    grow.append(QByteArray("cdef"));
    QCOMPARE(grow.capacity(), 8);
    QCOMPARE(grow.prefix(10), QByteArray("bcdef"));
    grow.consume(3);
    grow.append(QByteArray("ghij"));
    QCOMPARE(grow.prefix(10), QByteArray("efghij"));
    QCOMPARE(grow.contiguousSize(), 5);
    QCOMPARE(QByteArray(grow.contiguousData(), grow.contiguousSize()),
             QByteArray("efghi"));

    ByteQueue alias(4);
    alias.append(QByteArray("abc"));
    alias.append(alias.contiguousData() + 1, 2);
    QCOMPARE(alias.capacity(), 8);
    QCOMPARE(alias.prefix(10), QByteArray("abcbc"));

    alias.consume(alias.size());
    QCOMPARE(alias.size(), 0);
    alias.shrinkIfEmpty();
    QCOMPARE(alias.capacity(), 8);

    ByteQueue large(128 * 1024);
    large.append(QByteArray("x"));
    large.consume(1);
    large.shrinkIfEmpty();
    QVERIFY(large.isEmpty());
    QCOMPARE(large.size(), 0);
    QCOMPARE(large.capacity(), 0);

    grow.clearAndCleanse();
    QVERIFY(grow.isEmpty());
    QCOMPARE(grow.size(), 0);
    QCOMPARE(grow.capacity(), 0);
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
    a.backend = SshBackend::OpenSsh;

    SshProfile b = a;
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

void TestArchitecture::sshValidationHelpers()
{
    QVERIFY(!sshTextHasControlOrSpace(QStringLiteral("example.com")));
    QVERIFY(sshTextHasControlOrSpace(QStringLiteral("bad host")));
    QVERIFY(sshTextHasControlOrSpace(QStringLiteral("bad\thost")));
    QVERIFY(sshTextHasControlOrSpace(QStringLiteral("host\n")));

    QVERIFY(isValidSshHost(QStringLiteral("example.com")));
    QVERIFY(isValidSshHost(QStringLiteral("2001:db8::1")));
    QVERIFY(!isValidSshHost(QString()));
    QVERIFY(!isValidSshHost(QStringLiteral("-option")));
    QVERIFY(!isValidSshHost(QStringLiteral("user@host")));
    QVERIFY(!isValidSshHost(QStringLiteral("bad host")));
    QVERIFY(!isValidSshHost(QStringLiteral("bad\thost")));

    QVERIFY(isValidSshUser(QString()));
    QVERIFY(isValidSshUser(QStringLiteral("root")));
    QVERIFY(isValidSshUser(QStringLiteral("deploy.user")));
    QVERIFY(!isValidSshUser(QStringLiteral("-root")));
    QVERIFY(!isValidSshUser(QStringLiteral("user@host")));
    QVERIFY(!isValidSshUser(QStringLiteral("bad user")));

    QVERIFY(isValidSshPath(QString()));
    QVERIFY(isValidSshPath(QStringLiteral("/home/user/.ssh/id_ed25519")));
    QVERIFY(!isValidSshPath(QStringLiteral("/home/user\nkey")));
    QVERIFY(!isValidSshPath(QStringLiteral("/home/user\rkey")));
    QVERIFY(!isValidSshPath(QStringLiteral("/home/user%1key").arg(QChar(0))));

    QVERIFY(isValidSshBindAddress(QString()));
    QVERIFY(isValidSshBindAddress(QStringLiteral("127.0.0.1")));
    QVERIFY(isValidSshBindAddress(QStringLiteral("::1")));
    QVERIFY(!isValidSshBindAddress(QStringLiteral("-bind")));
    QVERIFY(!isValidSshBindAddress(QStringLiteral("user@host")));
    QVERIFY(!isValidSshBindAddress(QStringLiteral("bad address")));

    QVERIFY(isValidSshPort(1));
    QVERIFY(isValidSshPort(22));
    QVERIFY(isValidSshPort(65535));
    QVERIFY(!isValidSshPort(0));
    QVERIFY(!isValidSshPort(-1));
    QVERIFY(!isValidSshPort(65536));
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

void TestArchitecture::remoteTempTrackerLifecycle()
{
    RemoteTempTracker tracker;
    QVERIFY(tracker.isEmpty());
    QVERIFY(!tracker.add(QString()));
    QVERIFY(tracker.add(QStringLiteral("/tmp/a")));
    QVERIFY(!tracker.add(QStringLiteral("/tmp/a")));
    QVERIFY(tracker.add(QStringLiteral("/tmp/b")));
    QCOMPARE(tracker.size(), 2);
    QVERIFY(tracker.contains(QStringLiteral("/tmp/a")));
    QCOMPARE(tracker.paths(), (QStringList{QStringLiteral("/tmp/a"), QStringLiteral("/tmp/b")}));

    QVERIFY(tracker.remove(QStringLiteral("/tmp/a")));
    QVERIFY(!tracker.remove(QStringLiteral("/tmp/a")));
    QCOMPARE(tracker.addAll({QStringLiteral("/tmp/b"), QStringLiteral("/tmp/c"),
                             QStringLiteral("/tmp/c")}),
             1);
    QCOMPARE(tracker.addAll({QStringLiteral("/tmp/c"), QStringLiteral("/tmp/b")}), 0);
    QCOMPARE(tracker.paths(), (QStringList{QStringLiteral("/tmp/b"), QStringLiteral("/tmp/c")}));
    QCOMPARE(tracker.removeAll({QStringLiteral("/tmp/b"), QStringLiteral("/tmp/missing")}), 1);
    QCOMPARE(tracker.paths(), QStringList{QStringLiteral("/tmp/c")});
    const QStringList taken = tracker.takeAll();
    QCOMPARE(taken, QStringList{QStringLiteral("/tmp/c")});
    QVERIFY(tracker.isEmpty());

    for (int i = 0; i < RemoteTempTracker::kMaxEntries + 2; ++i)
        QVERIFY(tracker.add(QStringLiteral("/tmp/item-%1").arg(i)));
    QCOMPARE(tracker.size(), RemoteTempTracker::kMaxEntries);
    QVERIFY(!tracker.contains(QStringLiteral("/tmp/item-0")));
    QVERIFY(!tracker.contains(QStringLiteral("/tmp/item-1")));
    QVERIFY(tracker.contains(QStringLiteral("/tmp/item-2")));
    tracker.clear();
    QVERIFY(tracker.isEmpty());
}

void TestArchitecture::secretBufferLifecycle()
{
    auto bytesOf = [](const SecretBuffer &buffer) {
        return buffer.isEmpty() ? QByteArray()
                                : QByteArray(buffer.constData(), buffer.size());
    };

    SecretBuffer empty;
    QVERIFY(empty.isEmpty());
    QCOMPARE(empty.size(), 0);

    QByteArray source("secret-value");
    SecretBuffer buffer(source);
    QCOMPARE(bytesOf(buffer), source);
    source[0] = 'X';
    QCOMPARE(bytesOf(buffer), QByteArray("secret-value"));

    SecretBuffer moved(std::move(buffer));
    QVERIFY(buffer.isEmpty());
    QCOMPARE(bytesOf(moved), QByteArray("secret-value"));
    SecretBuffer assigned;
    assigned = std::move(moved);
    QVERIFY(moved.isEmpty());
    QCOMPARE(bytesOf(assigned), QByteArray("secret-value"));

    assigned.assign(QByteArray("abcdef"));
    QCOMPARE(bytesOf(assigned), QByteArray("abcdef"));
    assigned.resize(3);
    QCOMPARE(bytesOf(assigned), QByteArray("abc"));
    assigned.resize(5);
    QCOMPARE(bytesOf(assigned), QByteArray("abc\0\0", 5));
    assigned.assign(assigned.constData() + 1, assigned.size() - 1);
    QCOMPARE(bytesOf(assigned), QByteArray("bc\0\0", 4));
    assigned.assign(assigned.constData(), assigned.size());
    QCOMPARE(bytesOf(assigned), QByteArray("bc\0\0", 4));
    assigned.resize(0);
    QVERIFY(assigned.isEmpty());
    assigned.assign(static_cast<const char *>(nullptr), 4);
    QVERIFY(assigned.isEmpty());
    assigned.assign(QByteArray("next"));
    assigned.clear();
    QVERIFY(assigned.isEmpty());
}

void TestArchitecture::sftpBfsQueueOrdering()
{
    SftpBfsQueue<QString> queue;
    QVERIFY(queue.isEmpty());
    QCOMPARE(queue.size(), 0);
    QVERIFY(queue.takeNext().isEmpty());

    queue.append(QStringLiteral("a"));
    queue.append(QStringLiteral("b"));
    queue.append(QStringLiteral("c"));
    QCOMPARE(queue.size(), 3);
    QVERIFY(!queue.isEmpty());
    QCOMPARE(queue.takeNext(), QStringLiteral("a"));
    QCOMPARE(queue.takeNext(), QStringLiteral("b"));
    QCOMPARE(queue.size(), 1);
    QCOMPARE(queue.takeNext(), QStringLiteral("c"));
    QVERIFY(queue.isEmpty());
    QVERIFY(queue.takeNext().isEmpty());

    queue.assign(QStringList{QStringLiteral("x"), QStringLiteral("y")});
    QCOMPARE(queue.size(), 2);
    QCOMPARE(queue.takeNext(), QStringLiteral("x"));
    QCOMPARE(queue.takeNext(), QStringLiteral("y"));
    queue.clear();
    QVERIFY(queue.isEmpty());
}

void TestArchitecture::sftpEntryModelFormattingAndSorting()
{
    QCOMPARE(sftpFormatSize(0), QStringLiteral("0 B"));
    QCOMPARE(sftpFormatSize(1023), QStringLiteral("1023 B"));
    QCOMPARE(sftpFormatSize(1024), QStringLiteral("1.0 KB"));
    QCOMPARE(sftpFormatSize(10 * 1024), QStringLiteral("10 KB"));
    QCOMPARE(sftpFormatDate(0), QStringLiteral("--"));
    QCOMPARE(sftpModeString(0640), QStringLiteral("-rw-r-----"));
    QCOMPARE(sftpModeString(04755), QStringLiteral("-rwsr-xr-x"));
    QCOMPARE(sftpModeString(04644), QStringLiteral("-rwSr--r--"));
    QCOMPARE(sftpModeString(02755), QStringLiteral("-rwxr-sr-x"));
#ifdef Q_OS_UNIX
    QCOMPARE(sftpModeString(S_IFDIR | 0755), QStringLiteral("drwxr-xr-x"));
    QCOMPARE(sftpModeString(S_IFLNK | 0777), QStringLiteral("lrwxrwxrwx"));
    QCOMPARE(sftpModeString(S_IFDIR | 01777), QStringLiteral("drwxrwxrwt"));
#endif

    auto makeEntry = [](const QString &name, bool directory, quint64 size,
                        quint32 mtime, quint32 mode) {
        SftpEntry entry;
        entry.name = name;
        entry.isDirectory = directory;
        entry.isRegularFile = !directory;
        entry.size = size;
        entry.mtime = mtime;
        entry.permissions = mode;
        return entry;
    };

    SftpEntryModel model;
    model.setRows({
        SftpEntryRow::parentRow(),
        SftpEntryRow::entryRow(QStringLiteral("alpha.txt"), QStringLiteral("/root/alpha.txt"),
                               makeEntry(QStringLiteral("alpha.txt"), false, 100, 200, 0644)),
        SftpEntryRow::entryRow(QStringLiteral("folder"), QStringLiteral("/root/folder"),
                               makeEntry(QStringLiteral("folder"), true, 0, 300, 0755)),
        SftpEntryRow::entryRow(QStringLiteral("beta.txt"), QStringLiteral("/root/beta.txt"),
                               makeEntry(QStringLiteral("beta.txt"), false, 2048, 100, 0640)),
        SftpEntryRow::entryRow(QStringLiteral("zeta"), QStringLiteral("/root/zeta"),
                               makeEntry(QStringLiteral("zeta"), true, 0, 400, 0755)),
    });
    QCOMPARE(model.rowCount(), 5);
    QCOMPARE(model.columnCount(), 4);
    QCOMPARE(model.index(0, 0).data().toString(), QStringLiteral("上一级"));
    QVERIFY(model.index(0, 0).data(sftp_entry_model::IsParentRole).toBool());
    QCOMPARE(model.index(3, 0).data().toString(), QStringLiteral("beta.txt"));
    QCOMPARE(model.index(3, 1).data().toString(), QStringLiteral("2.0 KB"));
    QCOMPARE(model.index(3, 3).data().toString(), QStringLiteral("-rw-r-----"));
    QCOMPARE(model.index(3, 0).data(sftp_entry_model::RemotePathRole).toString(),
             QStringLiteral("/root/beta.txt"));
    QCOMPARE(model.indexForRemotePath(QStringLiteral("/root/beta.txt")).row(), 3);
    QVERIFY(model.flags(model.index(3, 0)) & Qt::ItemIsSelectable);

    int changedCount = 0;
    int changedTopRow = -1;
    int changedBottomRow = -1;
    QVector<int> changedRoles;
    QObject::connect(
        &model, &QAbstractItemModel::dataChanged,
        [&](const QModelIndex &topLeft, const QModelIndex &bottomRight,
            const QVector<int> &roles) {
            ++changedCount;
            changedTopRow = topLeft.row();
            changedBottomRow = bottomRight.row();
            changedRoles = roles;
        });
    SftpEntry resolved = makeEntry(QStringLiteral("beta.txt"), true, 2048, 100, 0755);
    QVERIFY(model.updateEntry(QStringLiteral("/root/beta.txt"), resolved));
    QCOMPARE(changedCount, 1);
    QCOMPARE(changedTopRow, 3);
    QCOMPARE(changedBottomRow, 3);
    QVERIFY(changedRoles.contains(Qt::DisplayRole));
    QVERIFY(changedRoles.contains(sftp_entry_model::EntryModeRole));
    QVERIFY(!changedRoles.contains(Qt::ToolTipRole));
    QVERIFY(!changedRoles.contains(sftp_entry_model::RemotePathRole));
    QVERIFY(!changedRoles.contains(sftp_entry_model::DisplayNameRole));
    QVERIFY(model.indexForRemotePath(QStringLiteral("/root/beta.txt"))
                .data(sftp_entry_model::IsDirectoryRole)
                .toBool());
    QVERIFY(!model.updateEntry(QStringLiteral("/root/missing"), resolved));

    model.insertEntryRow(1, SftpEntryRow::entryRow(
                                QStringLiteral("new.txt"), QStringLiteral("/root/new.txt"),
                                makeEntry(QStringLiteral("new.txt"), false, 0, 0, 0644)));
    QCOMPARE(model.rowCount(), 6);
    QCOMPARE(model.indexForRemotePath(QStringLiteral("/root/new.txt")).row(), 1);
    QCOMPARE(model.indexForRemotePath(QStringLiteral("/root/beta.txt")).row(), 4);
    QVERIFY(model.removeEntryRow(1));
    QVERIFY(!model.removeEntryRow(-1));
    QCOMPARE(model.rowCount(), 5);
    QVERIFY(!model.indexForRemotePath(QStringLiteral("/root/new.txt")).isValid());
    QCOMPARE(model.rowForRemotePath(QStringLiteral("/root/new.txt")), -1);
    QCOMPARE(model.indexForRemotePath(QStringLiteral("/root/beta.txt")).row(), 3);

    SftpSortFilterProxyModel proxy;
    proxy.setSourceModel(&model);
    proxy.setSortPreferences(SftpSortField::Name, true, true);
    QCOMPARE(proxy.rowCount(), 5);
    QCOMPARE(proxy.index(0, 0).data().toString(), QStringLiteral("上一级"));
    QCOMPARE(proxy.index(1, 0).data().toString(), QStringLiteral("beta.txt"));
    QCOMPARE(proxy.index(2, 0).data().toString(), QStringLiteral("folder"));
    QCOMPARE(proxy.index(3, 0).data().toString(), QStringLiteral("zeta"));
    QCOMPARE(proxy.index(4, 0).data().toString(), QStringLiteral("alpha.txt"));

    // Changing only directoriesFirst_ keeps the same sort column/order and
    // must still trigger a re-sort.
    proxy.setSortPreferences(SftpSortField::Name, true, false);
    QCOMPARE(proxy.index(0, 0).data().toString(), QStringLiteral("上一级"));
    QCOMPARE(proxy.index(1, 0).data().toString(), QStringLiteral("alpha.txt"));
    QCOMPARE(proxy.index(2, 0).data().toString(), QStringLiteral("beta.txt"));
    QCOMPARE(proxy.index(3, 0).data().toString(), QStringLiteral("folder"));
    QCOMPARE(proxy.index(4, 0).data().toString(), QStringLiteral("zeta"));
    proxy.setSortPreferences(SftpSortField::Name, true, true);
    QCOMPARE(proxy.index(1, 0).data().toString(), QStringLiteral("beta.txt"));

    proxy.setFilterText(QStringLiteral(" ALPHA "));
    QCOMPARE(proxy.rowCount(), 1);
    QCOMPARE(proxy.index(0, 0).data().toString(), QStringLiteral("alpha.txt"));
    proxy.setFilterText(QString());
    proxy.setShowParentRow(false);
    QCOMPARE(proxy.rowCount(), 4);

    proxy.setSortPreferences(SftpSortField::Name, false, true);
    QCOMPARE(proxy.index(0, 0).data().toString(), QStringLiteral("zeta"));
    QCOMPARE(proxy.index(1, 0).data().toString(), QStringLiteral("folder"));
    QCOMPARE(proxy.index(2, 0).data().toString(), QStringLiteral("beta.txt"));
    QCOMPARE(proxy.index(3, 0).data().toString(), QStringLiteral("alpha.txt"));

    proxy.setSortPreferences(SftpSortField::Name, true, false);
    QCOMPARE(proxy.index(0, 0).data().toString(), QStringLiteral("alpha.txt"));
    QCOMPARE(proxy.index(1, 0).data().toString(), QStringLiteral("beta.txt"));
    QCOMPARE(proxy.index(2, 0).data().toString(), QStringLiteral("folder"));
    QCOMPARE(proxy.index(3, 0).data().toString(), QStringLiteral("zeta"));

    // beta.txt was resolved to a directory above, so size/modified sorting
    // places it with the directories.
    proxy.setSortPreferences(SftpSortField::Size, true, true);
    QCOMPARE(proxy.index(0, 0).data().toString(), QStringLiteral("folder"));
    QCOMPARE(proxy.index(1, 0).data().toString(), QStringLiteral("zeta"));
    QCOMPARE(proxy.index(2, 0).data().toString(), QStringLiteral("beta.txt"));
    QCOMPARE(proxy.index(3, 0).data().toString(), QStringLiteral("alpha.txt"));

    proxy.sort(SftpEntryModel::SizeColumn, Qt::DescendingOrder);
    QCOMPARE(proxy.sortOrder(), Qt::DescendingOrder);
    QCOMPARE(proxy.index(0, 0).data().toString(), QStringLiteral("beta.txt"));
    QCOMPARE(proxy.index(1, 0).data().toString(), QStringLiteral("zeta"));
    QCOMPARE(proxy.index(2, 0).data().toString(), QStringLiteral("folder"));
    QCOMPARE(proxy.index(3, 0).data().toString(), QStringLiteral("alpha.txt"));

    // The permissions column has no sort mode; sorting it is a no-op.
    proxy.sort(SftpEntryModel::ModeColumn, Qt::AscendingOrder);
    QCOMPARE(proxy.sortOrder(), Qt::DescendingOrder);
    QCOMPARE(proxy.index(0, 0).data().toString(), QStringLiteral("beta.txt"));

    model.appendEntryRow(
        SftpEntryRow::placeholderRow(QStringLiteral("new-dir"), true));
    proxy.setShowParentRow(true);
    proxy.setSortPreferences(SftpSortField::Name, true, true);
    QCOMPARE(proxy.index(0, 0).data().toString(), QStringLiteral("上一级"));
    QCOMPARE(proxy.index(1, 0).data().toString(), QStringLiteral("new-dir"));
    QCOMPARE(proxy.index(2, 0).data().toString(), QStringLiteral("beta.txt"));
    proxy.setSortPreferences(SftpSortField::Name, false, true);
    QCOMPARE(proxy.index(0, 0).data().toString(), QStringLiteral("上一级"));
    QCOMPARE(proxy.index(1, 0).data().toString(), QStringLiteral("new-dir"));
    QCOMPARE(proxy.index(2, 0).data().toString(), QStringLiteral("zeta"));
    QVERIFY(model.removeEntryRow(model.rowCount() - 1));

    model.clear();
    QCOMPARE(model.rowCount(), 0);
    QCOMPARE(model.rowForRemotePath(QStringLiteral("/root/beta.txt")), -1);
    QVERIFY(!model.indexForRemotePath(QStringLiteral("/root/beta.txt")).isValid());

    SftpEntryModel caseModel;
    caseModel.setRows({
        SftpEntryRow::entryRow(QStringLiteral("Alpha"), QStringLiteral("/root/Alpha"),
                               makeEntry(QStringLiteral("Alpha"), false, 1, 1, 0644)),
        SftpEntryRow::entryRow(QStringLiteral("alpha"), QStringLiteral("/root/alpha"),
                               makeEntry(QStringLiteral("alpha"), false, 1, 1, 0644)),
    });
    SftpSortFilterProxyModel caseProxy;
    caseProxy.setSourceModel(&caseModel);
    caseProxy.setSortPreferences(SftpSortField::Name, true, false);
    QCOMPARE(caseProxy.rowCount(), 2);
    QCOMPARE(caseProxy.index(0, 0).data().toString(), QStringLiteral("Alpha"));
    QCOMPARE(caseProxy.index(1, 0).data().toString(), QStringLiteral("alpha"));
    caseProxy.setSortPreferences(SftpSortField::Name, false, false);
    QCOMPARE(caseProxy.index(0, 0).data().toString(), QStringLiteral("alpha"));
    QCOMPARE(caseProxy.index(1, 0).data().toString(), QStringLiteral("Alpha"));

    SftpEntryModel duplicateModel;
    duplicateModel.setRows({
        SftpEntryRow::entryRow(QStringLiteral("first"), QStringLiteral("/root/dup"),
                               makeEntry(QStringLiteral("first"), false, 1, 1, 0644)),
        SftpEntryRow::entryRow(QStringLiteral("middle"), QStringLiteral("/root/middle"),
                               makeEntry(QStringLiteral("middle"), false, 1, 1, 0644)),
        SftpEntryRow::entryRow(QStringLiteral("second"), QStringLiteral("/root/dup"),
                               makeEntry(QStringLiteral("second"), false, 1, 1, 0644)),
    });
    QCOMPARE(duplicateModel.rowForRemotePath(QStringLiteral("/root/dup")), 0);
    QVERIFY(duplicateModel.removeEntryRow(0));
    QCOMPARE(duplicateModel.rowForRemotePath(QStringLiteral("/root/dup")), 1);
}

void TestArchitecture::sftpOperationCoordinatorStateTransitions()
{
    SftpOperationCoordinator coordinator;
    QCOMPARE(coordinator.connectionState(), SftpConnectionState::Disconnected);
    QVERIFY(coordinator.isIdle());
    QVERIFY(!coordinator.hasActiveWork());
    QVERIFY(!coordinator.isBusy());
    QVERIFY(!coordinator.canStartOperation());
    QVERIFY(coordinator.workAs<SftpNavigatingWork>() == nullptr);
    QVERIFY(coordinator.beginWork(SftpNavigatingWork{QStringLiteral("/nope")})
            == nullptr);

    coordinator.setConnectionState(SftpConnectionState::Connecting);
    QVERIFY(coordinator.isConnecting());
    QVERIFY(coordinator.isBusy());
    QVERIFY(!coordinator.canStartOperation());
    QVERIFY(coordinator.beginWork(SftpNavigatingWork{QStringLiteral("/nope")})
            == nullptr);

    coordinator.setConnectionState(SftpConnectionState::Ready);
    QVERIFY(coordinator.isConnected());
    QVERIFY(!coordinator.isBusy());
    QVERIFY(coordinator.canStartOperation());

    // Display refresh can acquire/release busy independently from active work.
    QVERIFY(coordinator.beginDisplayRefresh(false, false));
    QVERIFY(coordinator.displayRefreshActive());
    QVERIFY(coordinator.displayRefreshOwnsBusy());
    QVERIFY(coordinator.displayRefreshReleasesBusy());
    QVERIFY(coordinator.finishDisplayRefresh());
    QVERIFY(!coordinator.displayRefreshActive());
    QVERIFY(!coordinator.displayRefreshOwnsBusy());
    QVERIFY(!coordinator.beginDisplayRefresh(true, true));
    QVERIFY(!coordinator.displayRefreshOwnsBusy());
    QVERIFY(coordinator.displayRefreshReleasesBusy());
    QVERIFY(coordinator.finishDisplayRefresh());
    QVERIFY(!coordinator.beginDisplayRefresh(false, true));
    QVERIFY(!coordinator.displayRefreshReleasesBusy());
    coordinator.clearDisplayRefresh();

    SftpNavigatingWork *navigating = coordinator.beginWork(
        SftpNavigatingWork{QStringLiteral("/srv/data"), 41});
    QVERIFY(navigating != nullptr);
    QVERIFY(coordinator.is<SftpNavigatingWork>());
    QVERIFY(coordinator.hasActiveWork());
    QVERIFY(coordinator.isBusy());
    QVERIFY(!coordinator.canStartOperation());
    QCOMPARE(navigating->requestedPath, QStringLiteral("/srv/data"));
    QCOMPARE(navigating->requestId, SftpRequestId(41));
    QVERIFY(coordinator.beginWork(SftpSearchingWork{QStringLiteral("*.log")})
            == nullptr);
    const SftpOperationCoordinator &constCoordinator = coordinator;
    const SftpNavigatingWork *navigatingConst =
        constCoordinator.workAs<SftpNavigatingWork>();
    QVERIFY(navigatingConst != nullptr);
    QCOMPARE(navigatingConst->requestedPath, QStringLiteral("/srv/data"));
    QVERIFY(constCoordinator.workAs<SftpSearchingWork>() == nullptr);

    coordinator.finishWork();
    SftpSearchingWork *searching = coordinator.beginWork(
        SftpSearchingWork{QStringLiteral("*.log"), SftpSearchMode::Glob, true, 42});
    QVERIFY(searching != nullptr);
    QVERIFY(coordinator.is<SftpSearchingWork>());
    QCOMPARE(searching->pattern, QStringLiteral("*.log"));
    QCOMPARE(searching->mode, SftpSearchMode::Glob);
    QCOMPARE(searching->requestId, SftpRequestId(42));

    coordinator.finishWork();
    SftpCopyWork *copy = coordinator.beginWork(SftpCopyWork{3});
    QVERIFY(copy != nullptr);
    QVERIFY(coordinator.is<SftpCopyWork>());
    QCOMPARE(copy->sourceCount, 3);

    coordinator.finishWork();
    SftpDirectoryDownloadWork *download = coordinator.beginWork(
        SftpDirectoryDownloadWork{QStringLiteral("/remote/dir"),
                                  QStringLiteral("/tmp/dir"), 2, 43});
    QVERIFY(download != nullptr);
    QVERIFY(coordinator.is<SftpDirectoryDownloadWork>());
    QCOMPARE(download->skipped, 2);
    QCOMPARE(download->requestId, SftpRequestId(43));

    coordinator.finishWork();
    SftpDirectoryUploadWork *upload = coordinator.beginWork(
        SftpDirectoryUploadWork{QStringLiteral("/tmp/upload"),
                                QStringLiteral("/remote/upload"), true, 1, 44});
    QVERIFY(upload != nullptr);
    QVERIFY(coordinator.is<SftpDirectoryUploadWork>());
    QVERIFY(upload->scanning);
    QCOMPARE(upload->requestId, SftpRequestId(44));

    coordinator.finishWork();
    SftpDeleteWork *deleting = coordinator.beginWork(SftpDeleteWork{5, 3, false});
    QVERIFY(deleting != nullptr);
    QVERIFY(coordinator.is<SftpDeleteWork>());
    QCOMPARE(deleting->remaining, 3);
    deleting->phase = SftpDeleteWork::Phase::Batch;
    deleting->scanRequestId = 45;
    deleting->requestIds.insert(46);
    QCOMPARE(coordinator.workAs<SftpDeleteWork>()->phase,
             SftpDeleteWork::Phase::Batch);
    QCOMPARE(coordinator.workAs<SftpDeleteWork>()->scanRequestId, SftpRequestId(45));
    QVERIFY(coordinator.workAs<SftpDeleteWork>()->requestIds.contains(46));

    coordinator.finishWork();
    SftpPermissionWork *permission =
        coordinator.beginWork(SftpPermissionWork{4, 2, true});
    QVERIFY(permission != nullptr);
    QVERIFY(coordinator.is<SftpPermissionWork>());
    QVERIFY(permission->setupComplete);
    permission->requestIds.insert(47);
    permission->skippedSymlinks = 2;
    QVERIFY(coordinator.workAs<SftpPermissionWork>()->requestIds.contains(47));
    QCOMPARE(coordinator.workAs<SftpPermissionWork>()->skippedSymlinks, 2);

    coordinator.finishWork();
    SftpTransferWork *transfer =
        coordinator.beginWork(SftpTransferWork{4, 2, true, false, 99});
    QVERIFY(transfer != nullptr);
    QVERIFY(coordinator.is<SftpTransferWork>());
    QCOMPARE(transfer->requestId, SftpRequestId(99));
    transfer->batchKind = SftpTransferWork::BatchKind::DirectoryUpload;
    transfer->skipped = 3;
    transfer->succeeded = 1;
    transfer->removedCount = 1;
    transfer->paused = true;
    transfer->error = QStringLiteral("boom");
    transfer->successStatus = QStringLiteral("done");
    QVERIFY(coordinator.is<SftpTransferWork>());
    QCOMPARE(coordinator.workAs<SftpTransferWork>()->batchKind,
             SftpTransferWork::BatchKind::DirectoryUpload);
    QCOMPARE(coordinator.workAs<SftpTransferWork>()->skipped, 3);

    coordinator.setConnectionState(SftpConnectionState::Reconnecting);
    QVERIFY(coordinator.isReconnecting());
    QVERIFY(coordinator.isBusy());
    QVERIFY(coordinator.hasActiveWork());
    QVERIFY(coordinator.is<SftpTransferWork>());
    QVERIFY(!coordinator.canStartOperation());

    coordinator.setConnectionState(SftpConnectionState::Ready);
    coordinator.finishWork();
    QVERIFY(coordinator.isIdle());
    QVERIFY(!coordinator.hasActiveWork());
    QVERIFY(!coordinator.isBusy());
    QVERIFY(coordinator.canStartOperation());

    QVERIFY(coordinator.beginWork(
                SftpResolvingLinkWork{QStringLiteral("/remote/link"), 7})
            != nullptr);
    QVERIFY(coordinator.is<SftpResolvingLinkWork>());
    QCOMPARE(coordinator.workAs<SftpResolvingLinkWork>()->remotePath,
             QStringLiteral("/remote/link"));

    coordinator.finishWork();
    QVERIFY(coordinator.beginWork(SftpMovingWork{QStringLiteral("/remote/source"),
                                                 QStringLiteral("/remote/target"), 8})
            != nullptr);
    QVERIFY(coordinator.is<SftpMovingWork>());
    QCOMPARE(coordinator.workAs<SftpMovingWork>()->destinationPath,
             QStringLiteral("/remote/target"));

    coordinator.finishWork();
    QVERIFY(coordinator.beginWork(SftpFileOperationWork{
                QStringLiteral("mkdir"), QStringLiteral("/remote/new"), 9})
            != nullptr);
    QVERIFY(coordinator.is<SftpFileOperationWork>());
    QCOMPARE(coordinator.workAs<SftpFileOperationWork>()->action,
             QStringLiteral("mkdir"));
    QCOMPARE(coordinator.workAs<SftpFileOperationWork>()->requestId,
             SftpRequestId(9));

    // Closing the connection invalidates active work and display refresh.
    QVERIFY(coordinator.beginDisplayRefresh(false, false));
    coordinator.setConnectionState(SftpConnectionState::Closed);
    QVERIFY(coordinator.isClosed());
    QVERIFY(coordinator.isIdle());
    QVERIFY(!coordinator.hasActiveWork());
    QVERIFY(!coordinator.displayRefreshActive());
    QVERIFY(coordinator.beginWork(SftpMovingWork{
                QStringLiteral("/remote/source"), QStringLiteral("/remote/target")})
            == nullptr);
    coordinator.reset();
    QCOMPARE(coordinator.connectionState(), SftpConnectionState::Disconnected);
    QVERIFY(coordinator.isIdle());
    QVERIFY(!coordinator.hasActiveWork());
    QVERIFY(!coordinator.isClosed());
}

void TestArchitecture::promptDirectoryParserCases()
{
    QCOMPARE(PromptDirectoryParser::extractFromLine(
                 QStringLiteral("root@host:/var/log# "), false),
             QStringLiteral("/var/log"));
    QCOMPARE(PromptDirectoryParser::extractFromLine(
                 QStringLiteral("[user@host ~/my dir]$ ls"), false),
             QStringLiteral("~/my dir"));
    const auto rootLocation = PromptDirectoryParser::extractLocationFromLine(
        QStringLiteral("root@DESKTOP-FNTTMRN:~/zhangteng# "), false);
    QCOMPARE(rootLocation.user, QStringLiteral("root"));
    QCOMPARE(rootLocation.directory, QStringLiteral("~/zhangteng"));
    const auto bracketedLocation = PromptDirectoryParser::extractLocationFromLine(
        QStringLiteral("[user@host ~/my dir]$ ls"), false);
    QCOMPARE(bracketedLocation.user, QStringLiteral("user"));
    QCOMPARE(bracketedLocation.directory, QStringLiteral("~/my dir"));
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
    JumpHost savedJump;
    savedJump.id = QStringLiteral("jump-1");
    savedJump.name = QStringLiteral("Saved Jump");
    savedJump.host = QStringLiteral("jump.example");
    savedJump.user = QStringLiteral("ops");
    initial.jumpHosts.append(savedJump);
    SshProfile savedProfile;
    savedProfile.id = QStringLiteral("saved-1");
    savedProfile.name = QStringLiteral("Saved");
    savedProfile.host = QStringLiteral("saved.example");
    savedProfile.user = QStringLiteral("alice");
    savedProfile.backend = SshBackend::Builtin;
    savedProfile.authMethod = SshAuthMethod::Auto;
    initial.profiles.append(savedProfile);
    ConfigRepository repo(dir.path(), initial);

    QVERIFY(&repo.terminalSettings() == &repo.data().terminal);
    QVERIFY(&repo.sshSettings() == &repo.data().ssh);
    QVERIFY(repo.findProfile(QStringLiteral("saved-1")) != nullptr);
    QCOMPARE(repo.findProfile(QStringLiteral("saved-1"))->host,
             QStringLiteral("saved.example"));
    QVERIFY(repo.findJumpHost(QStringLiteral("jump-1")) != nullptr);
    QCOMPARE(repo.findJumpHost(QStringLiteral("jump-1"))->host,
             QStringLiteral("jump.example"));
    QVERIFY(repo.findProfile(QStringLiteral("missing")) == nullptr);
    QVERIFY(repo.findJumpHost(QStringLiteral("missing")) == nullptr);

    SshProfile quick;
    quick.id = QStringLiteral("ephem-1");
    quick.name = QStringLiteral("Quick");
    quick.host = QStringLiteral("quick.example");
    quick.user = QStringLiteral("alice");
    quick.backend = SshBackend::Builtin;
    quick.authMethod = SshAuthMethod::Auto;
    repo.registerEphemeralProfile(quick);
    const SshProfile *resolvedQuick = repo.findProfile(quick.id);
    QVERIFY(resolvedQuick != nullptr);
    QCOMPARE(resolvedQuick->host, QStringLiteral("quick.example"));
    const LaunchResult launch = SessionLauncher::create(
        SessionRequest::ssh(quick.id), repo, QStringLiteral("0.1.0"));
    QVERIFY2(launch.ok, qPrintable(launch.error));
    QCOMPARE(launch.spec.sshProfile.host, QStringLiteral("quick.example"));

    SshProfile duplicateSaved = quick;
    duplicateSaved.id = savedProfile.id;
    duplicateSaved.host = QStringLiteral("ephemeral-shadow.example");
    repo.registerEphemeralProfile(duplicateSaved);
    QCOMPARE(repo.findProfile(savedProfile.id)->host, QStringLiteral("saved.example"));

    repo.pruneEphemeralProfiles({});
    QVERIFY(!repo.hasEphemeralProfiles());
    QVERIFY(repo.findProfile(quick.id) == nullptr);
    const LaunchResult missingLaunch = SessionLauncher::create(
        SessionRequest::ssh(quick.id), repo, QStringLiteral("0.1.0"));
    QVERIFY(!missingLaunch.ok);

    QSignalSpy appearanceSpy(&repo, &ConfigRepository::appearanceChanged);
    QSignalSpy profilesSpy(&repo, &ConfigRepository::profilesChanged);
    AppConfigData updated = repo.data();
    updated.appearance.themeId = QStringLiteral("nord");
    repo.applySettings(updated);
    QCOMPARE(appearanceSpy.count(), 1);
    QCOMPARE(profilesSpy.count(), 1);
    QCOMPARE(repo.data().appearance.themeId, QStringLiteral("nord"));
}

void TestArchitecture::configRepositoryProfileMutations()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData initial;
    SshProfile deep;
    deep.id = QStringLiteral("deep");
    deep.name = QStringLiteral("Deep");
    deep.host = QStringLiteral("deep.example");
    deep.user = QStringLiteral("ops");
    deep.group = QStringLiteral("A/B/C/D/E/F/G/H");
    initial.profiles.append(deep);
    SshProfile longTail;
    longTail.id = QStringLiteral("tail");
    longTail.name = QStringLiteral("Tail");
    longTail.host = QStringLiteral("tail.example");
    longTail.user = QStringLiteral("ops");
    longTail.group = QStringLiteral("A/") + QString(40, QLatin1Char('x'))
        + QLatin1Char('/') + QString(40, QLatin1Char('y'))
        + QLatin1Char('/') + QString(40, QLatin1Char('z'));
    initial.profiles.append(longTail);
    SshProfile caseProfile;
    caseProfile.id = QStringLiteral("case");
    caseProfile.name = QStringLiteral("Case");
    caseProfile.host = QStringLiteral("case.example");
    caseProfile.user = QStringLiteral("ops");
    caseProfile.group = QStringLiteral("prod/region");
    initial.profiles.append(caseProfile);

    ConfigRepository repo(dir.path(), initial);
    QSignalSpy profilesSpy(&repo, &ConfigRepository::profilesChanged);
    QSignalSpy recentSpy(&repo, &ConfigRepository::recentProfilesChanged);

    SshProfile duplicateId = caseProfile;
    duplicateId.host = QStringLiteral("other.example");
    QVERIFY(!repo.addProfile(duplicateId));
    QCOMPARE(profilesSpy.count(), 0);

    SshProfile added;
    added.id = QStringLiteral("added");
    added.name = QStringLiteral("Added");
    added.host = QStringLiteral("added.example");
    added.user = QStringLiteral("ops");
    added.group = QStringLiteral("prod/region");
    QVERIFY(repo.addProfile(added));
    QCOMPARE(profilesSpy.count(), 1);
    QVERIFY(repo.findProfile(QStringLiteral("added")) != nullptr);

    SshProfile updated = *repo.findProfile(QStringLiteral("added"));
    updated.name = QStringLiteral("Added 2");
    updated.group = QStringLiteral("prod/region");
    QVERIFY(repo.updateProfile(QStringLiteral("added"), updated));
    QCOMPARE(profilesSpy.count(), 2);
    QCOMPARE(repo.findProfile(QStringLiteral("added"))->name, QStringLiteral("Added 2"));

    QString error;
    QVERIFY(!repo.renameProfileGroup(
        QStringLiteral("A"),
        QStringLiteral("1/2/3/4/5/6/7/8"), &error));
    QVERIFY(error.contains(QStringLiteral("8 层")));
    QCOMPARE(repo.findProfile(QStringLiteral("deep"))->group,
             QStringLiteral("A/B/C/D/E/F/G/H"));
    QCOMPARE(repo.findProfile(QStringLiteral("tail"))->group, longTail.group);
    QCOMPARE(profilesSpy.count(), 2);

    error.clear();
    QVERIFY(!repo.renameProfileGroup(
        QStringLiteral("A"),
        QString(6, QLatin1Char('T')), &error));
    QVERIFY(error.contains(QStringLiteral("128")));
    QCOMPARE(repo.findProfile(QStringLiteral("deep"))->group,
             QStringLiteral("A/B/C/D/E/F/G/H"));
    QCOMPARE(profilesSpy.count(), 2);

    QVERIFY(repo.renameProfileGroup(QStringLiteral("prod"), QStringLiteral("Prod")));
    QCOMPARE(repo.findProfile(QStringLiteral("case"))->group,
             QStringLiteral("Prod/region"));
    QCOMPARE(repo.findProfile(QStringLiteral("added"))->group,
             QStringLiteral("Prod/region"));
    QCOMPARE(profilesSpy.count(), 3);

    repo.rememberRecentProfile(QStringLiteral("added"));
    QCOMPARE(recentSpy.count(), 1);
    QCOMPARE(repo.data().recentProfileIds.first(), QStringLiteral("added"));
    repo.rememberRecentProfile(QStringLiteral("added"));
    QCOMPARE(recentSpy.count(), 1);
    repo.clearRecentProfiles();
    QCOMPARE(recentSpy.count(), 2);
    QVERIFY(repo.data().recentProfileIds.isEmpty());

    SshTunnel tunnel;
    tunnel.id = QStringLiteral("t-ref");
    tunnel.name = QStringLiteral("Ref");
    tunnel.profileId = QStringLiteral("added");
    tunnel.type = TunnelType::Local;
    tunnel.listenAddress = QStringLiteral("127.0.0.1");
    tunnel.listenPort = 15432;
    tunnel.targetHost = QStringLiteral("db.internal");
    tunnel.targetPort = 5432;
    QVERIFY(repo.addTunnel(tunnel));
    QVERIFY(repo.removeProfile(QStringLiteral("added")));
    QVERIFY(repo.findProfile(QStringLiteral("added")) == nullptr);
    QVERIFY(repo.findTunnel(QStringLiteral("t-ref")) == nullptr);
}

void TestArchitecture::configRepositoryTunnelMutations()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData initial;
    SshProfile profile;
    profile.id = QStringLiteral("prod");
    profile.name = QStringLiteral("Prod");
    profile.host = QStringLiteral("prod.example");
    profile.user = QStringLiteral("alice");
    initial.profiles.append(profile);
    ConfigRepository repo(dir.path(), initial);
    QSignalSpy tunnelsSpy(&repo, &ConfigRepository::tunnelsChanged);

    SshTunnel first;
    first.id = QStringLiteral("t1");
    first.name = QStringLiteral("Database");
    first.profileId = profile.id;
    first.type = TunnelType::Local;
    first.listenAddress = QStringLiteral("127.0.0.1");
    first.listenPort = 15432;
    first.targetHost = QStringLiteral("db.internal");
    first.targetPort = 5432;
    QVERIFY(repo.addTunnel(first));
    QCOMPARE(tunnelsSpy.count(), 1);
    QVERIFY(repo.findTunnel(first.id) != nullptr);
    QCOMPARE(repo.findTunnel(first.id)->targetPort, 5432);

    QVERIFY(!repo.addTunnel(first));
    QCOMPARE(tunnelsSpy.count(), 1);
    QCOMPARE(repo.data().tunnels.size(), 1);

    SshTunnel invalid = first;
    invalid.id.clear();
    QVERIFY(!repo.addTunnel(invalid));
    invalid.id = QStringLiteral("invalid-type");
    invalid.type = TunnelType::Unknown;
    QVERIFY(!repo.addTunnel(invalid));
    invalid.type = TunnelType::Local;
    invalid.targetPort = 0;
    QVERIFY(!repo.addTunnel(invalid));
    QVERIFY(repo.findTunnel(invalid.id) == nullptr);
    QCOMPARE(tunnelsSpy.count(), 1);

    SshTunnel updated = first;
    updated.id = QStringLiteral("renamed-id");
    updated.name = QStringLiteral("Database 2");
    updated.socksUsername = QStringLiteral("ignored-for-local");
    QVERIFY(repo.updateTunnel(first.id, updated));
    QCOMPARE(tunnelsSpy.count(), 2);
    QCOMPARE(repo.findTunnel(first.id)->name, QStringLiteral("Database 2"));
    QCOMPARE(repo.findTunnel(first.id)->id, first.id);
    QVERIFY(repo.findTunnel(updated.id) == nullptr);
    QVERIFY(repo.findTunnel(first.id)->socksUsername.isEmpty());

    SshTunnel invalidUpdate = first;
    invalidUpdate.name = QStringLiteral("Should Not Apply");
    invalidUpdate.targetHost.clear();
    QVERIFY(!repo.updateTunnel(first.id, invalidUpdate));
    QCOMPARE(tunnelsSpy.count(), 2);
    QCOMPARE(repo.findTunnel(first.id)->name, QStringLiteral("Database 2"));
    QCOMPARE(repo.findTunnel(first.id)->targetHost, QStringLiteral("db.internal"));

    QVERIFY(!repo.updateTunnel(QStringLiteral("missing"), updated));
    QVERIFY(!repo.removeTunnel(QStringLiteral("missing")));
    QVERIFY(repo.removeTunnel(first.id));
    QCOMPARE(tunnelsSpy.count(), 3);
    QVERIFY(repo.findTunnel(first.id) == nullptr);
    QVERIFY(repo.data().tunnels.isEmpty());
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

void TestArchitecture::sshTunnelProxyAuthPromptLifecycle()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString argsLog = dir.filePath(QStringLiteral("ssh-args.log"));
#ifdef Q_OS_WIN
    QVERIFY(QFile::copy(testShellFixture(), dir.filePath(QStringLiteral("ssh.exe"))));
#else
    const QString fakeSsh = dir.filePath(QStringLiteral("ssh"));
    {
        QFile script(fakeSsh);
        QVERIFY(script.open(QIODevice::WriteOnly | QIODevice::Truncate));
        script.write(R"SCRIPT(#!/bin/sh
if [ -n "$ZERMINAL_TEST_SSH_ARGS_FILE" ]; then
    : > "$ZERMINAL_TEST_SSH_ARGS_FILE"
    for arg in "$@"; do
        printf '%s\n' "$arg" >> "$ZERMINAL_TEST_SSH_ARGS_FILE"
    done
fi
sleep 10
)SCRIPT");
        script.close();
        QVERIFY(QFile::setPermissions(
            fakeSsh, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                         | QFileDevice::ExeOwner));
    }
#endif
    const bool hadPath = qEnvironmentVariableIsSet("PATH");
    const QByteArray oldPath = qgetenv("PATH");
    const bool hadArgsFile = qEnvironmentVariableIsSet("ZERMINAL_TEST_SSH_ARGS_FILE");
    const QByteArray oldArgsFile = qgetenv("ZERMINAL_TEST_SSH_ARGS_FILE");
    const auto restoreEnv = qScopeGuard([&]() {
        if (hadPath)
            qputenv("PATH", oldPath);
        else
            qunsetenv("PATH");
        if (hadArgsFile)
            qputenv("ZERMINAL_TEST_SSH_ARGS_FILE", oldArgsFile);
        else
            qunsetenv("ZERMINAL_TEST_SSH_ARGS_FILE");
    });
    qputenv("PATH", QFile::encodeName(dir.path()) + QDir::listSeparator().toLatin1() + oldPath);
    qputenv("ZERMINAL_TEST_SSH_ARGS_FILE", QFile::encodeName(argsLog));
    QVERIFY(!QFileInfo::exists(argsLog));

    SshProfile profile;
    profile.id = QStringLiteral("proxy-tunnel-profile");
    profile.name = QStringLiteral("Proxy Tunnel");
    profile.host = QStringLiteral("127.0.0.1");
    profile.user = QStringLiteral("alice");
    profile.port = 22;
    profile.backend = SshBackend::OpenSsh;
    profile.proxy.type = ProxyType::Socks5;
    profile.proxy.host = QStringLiteral("127.0.0.1");
    profile.proxy.port = 1080;
    profile.proxy.authEnabled = true;
    profile.proxy.username = QStringLiteral("proxy-user");
    SshSettings settings;
    settings.connectTimeout = 5;
    settings.keepAlive = false;

    SshTunnel tunnel;
    tunnel.id = QStringLiteral("proxy-tunnel");
    tunnel.name = QStringLiteral("Proxy Tunnel");
    tunnel.profileId = profile.id;
    tunnel.type = TunnelType::Local;
    tunnel.listenAddress = QStringLiteral("127.0.0.1");
    tunnel.listenPort = 18080;
    tunnel.targetHost = QStringLiteral("127.0.0.1");
    tunnel.targetPort = 22;

    SshTunnelManager manager;
    manager.setPromptHandler([](const SshPromptRequest &request) {
        Q_UNUSED(request);
        return SshPromptResponse();
    });
    QString error;
    QVERIFY(!manager.startTunnel(tunnel, profile, {}, settings, &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(manager.state(tunnel.id), SshTunnelManager::State::Failed);

    const QString emitCancelId = QStringLiteral("proxy-tunnel-emit-cancel");
    SshTunnel emitCancelTunnel = tunnel;
    emitCancelTunnel.id = emitCancelId;
    const QMetaObject::Connection stopOnStart =
        QObject::connect(&manager, &SshTunnelManager::tunnelStateChanged, &manager,
                         [&](const QString &changedId) {
                             if (changedId == emitCancelId
                                 && manager.state(emitCancelId)
                                     == SshTunnelManager::State::Starting) {
                                 manager.stopTunnel(emitCancelId);
                             }
                         });
    error.clear();
    QVERIFY(!manager.startTunnel(emitCancelTunnel, profile, {}, settings, &error));
    QObject::disconnect(stopOnStart);
    QVERIFY(!error.isEmpty());
    QCOMPARE(manager.state(emitCancelId), SshTunnelManager::State::Stopped);

    SshPromptRequest seenPrompt;
    SshPromptResponseCallback pendingCallback;
    SshPromptCancelledCallback pendingCancelled;
    manager.setPromptHandler([&](const SshPromptRequest &request,
                                 SshPromptResponseCallback callback,
                                 SshPromptCancelledCallback isCancelled) {
        seenPrompt = request;
        pendingCallback = std::move(callback);
        pendingCancelled = std::move(isCancelled);
    });

    const QString cancelId = QStringLiteral("proxy-tunnel-cancel");
    SshTunnel cancelTunnel = tunnel;
    cancelTunnel.id = cancelId;
    error.clear();
    QVERIFY2(manager.startTunnel(cancelTunnel, profile, {}, settings, &error),
             qPrintable(error));
    QCOMPARE(manager.state(cancelId), SshTunnelManager::State::Starting);
    QCOMPARE(seenPrompt.type, SshPromptRequest::Type::ProxyPassword);
    QCOMPARE(seenPrompt.vaultKey,
             CredentialVaultKey::profile(profile.id,
                                         CredentialVaultKey::Kind::ProxyPassword));
    QCOMPARE(seenPrompt.host, profile.proxy.host);
    QCOMPARE(seenPrompt.port, profile.proxy.port);
    QCOMPARE(seenPrompt.user, profile.proxy.username);
    QVERIFY(pendingCallback);
    QVERIFY(!pendingCancelled || !pendingCancelled());
    SshPromptResponseCallback staleCallback = std::move(pendingCallback);

    manager.stopTunnel(cancelId);
    QCOMPARE(manager.state(cancelId), SshTunnelManager::State::Stopped);
    QVERIFY2(manager.startTunnel(cancelTunnel, profile, {}, settings, &error),
             qPrintable(error));
    QCOMPARE(manager.state(cancelId), SshTunnelManager::State::Starting);
    QVERIFY(pendingCallback);
    SshPromptResponse staleResponse;
    staleResponse.accepted = true;
    staleResponse.secret = QStringLiteral("stale-secret");
    staleCallback(std::move(staleResponse));
    QTest::qWait(50);
    QCOMPARE(manager.state(cancelId), SshTunnelManager::State::Starting);
    QVERIFY(!QFileInfo::exists(argsLog));
    manager.stopTunnel(cancelId);
    QCOMPARE(manager.state(cancelId), SshTunnelManager::State::Stopped);

    pendingCallback = {};
    seenPrompt = SshPromptRequest();
    const QString activeId = QStringLiteral("proxy-tunnel-active");
    SshTunnel activeTunnel = tunnel;
    activeTunnel.id = activeId;
    error.clear();
    QVERIFY2(manager.startTunnel(activeTunnel, profile, {}, settings, &error),
             qPrintable(error));
    QCOMPARE(manager.state(activeId), SshTunnelManager::State::Starting);
    QVERIFY(pendingCallback);
    SshPromptResponse response;
    response.accepted = true;
    response.secret = QStringLiteral("proxy-secret");
    pendingCallback(std::move(response));
    QTRY_VERIFY_WITH_TIMEOUT(
        manager.state(activeId) == SshTunnelManager::State::Running, 5000);

    QFile argsFile(argsLog);
    QVERIFY(argsFile.open(QIODevice::ReadOnly));
    const QString argsText = QString::fromUtf8(argsFile.readAll());
    argsFile.close();
    const QRegularExpression authRegex(QStringLiteral("--auth-file ['\"]([^'\"]+)['\"]"));
    const QRegularExpressionMatch authMatch = authRegex.match(argsText);
    QVERIFY2(authMatch.hasMatch(), qPrintable(argsText));
    const QString authPath = authMatch.captured(1);
    QVERIFY2(QFileInfo::exists(authPath), qPrintable(authPath));
#ifdef Q_OS_WIN
    QVERIFY(ownerOnly(authPath));
#else
    const QFile::Permissions permissions = QFile::permissions(authPath);
    QVERIFY(permissions.testFlag(QFileDevice::ReadOwner));
    QVERIFY((permissions & (QFileDevice::ReadGroup | QFileDevice::WriteGroup
                            | QFileDevice::ReadOther | QFileDevice::WriteOther
                            | QFileDevice::ExeOwner | QFileDevice::ExeGroup
                            | QFileDevice::ExeOther))
            == QFile::Permissions());
#endif
    manager.stopTunnel(activeId);
    QCOMPARE(manager.state(activeId), SshTunnelManager::State::Stopped);
    QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(authPath), 2000);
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

void TestArchitecture::terminalCompactCellAndGlyphPool()
{
    QCOMPARE(sizeof(CompactCell), size_t(16));

    TerminalGlyphPool pool;
    CompactCell blank = CompactCell::blank();
    QCOMPARE(blank.glyph(pool), QStringLiteral(" "));
    QCOMPARE(blank.width(), 1);
    QCOMPARE(blank.foreground().kind, TermColor::Default);
    QCOMPARE(blank.background().kind, TermColor::Default);
    QVERIFY(!blank.attributes().bold);
    QVERIFY(!blank.glyphInPool());

    CompactCell ascii;
    QVERIFY(ascii.setGlyph(QStringLiteral("A"), &pool));
    QVERIFY(!ascii.glyphInPool());
    QCOMPARE(ascii.glyph(pool), QStringLiteral("A"));

    CompactCell cjk;
    QVERIFY(cjk.setGlyph(QStringLiteral("中"), &pool));
    QVERIFY(!cjk.glyphInPool());
    QCOMPARE(cjk.glyph(pool), QStringLiteral("中"));

    const char32_t emojiCp = 0x1f600;
    const QString emoji = QString::fromUcs4(&emojiCp, 1);
    CompactCell emojiCell;
    QVERIFY(emojiCell.setGlyph(emoji, &pool));
    QVERIFY(!emojiCell.glyphInPool());
    QCOMPARE(emojiCell.glyph(pool), emoji);

    const QString cluster = QStringLiteral("e") + QChar(0x0301);
    CompactCell clusterCell;
    QVERIFY(clusterCell.setGlyph(cluster, &pool));
    QVERIFY(clusterCell.glyphInPool());
    QCOMPARE(pool.size(), 1);
    QCOMPARE(clusterCell.glyph(pool), cluster);
    CompactCell sameCluster;
    QVERIFY(sameCluster.setGlyph(cluster, &pool));
    QCOMPARE(pool.size(), 1);
    QCOMPARE(sameCluster.rawGlyph(), clusterCell.rawGlyph());
    CompactCell missingPool;
    QVERIFY(!missingPool.setGlyph(cluster, nullptr));

    TerminalGlyphPool limitedPool(1);
    const QString cluster2 = QStringLiteral("o") + QChar(0x0302);
    CompactCell limitedCell;
    QVERIFY(limitedCell.setGlyph(cluster, &limitedPool));
    QCOMPARE(limitedPool.size(), 1);
    QCOMPARE(limitedPool.intern(cluster2), TerminalGlyphPool::kInvalidIndex);
    QVERIFY(!limitedCell.setGlyph(cluster2, &limitedPool));
    QCOMPARE(limitedCell.glyph(limitedPool), cluster);
    QCOMPARE(limitedPool.size(), 1);
    QVERIFY(limitedCell.setGlyph(QStringLiteral("Z"), &limitedPool));
    QCOMPARE(limitedCell.glyph(limitedPool), QStringLiteral("Z"));

    QVERIFY(ascii.setGlyph(QString(), &pool));
    QVERIFY(!ascii.glyphInPool());
    QVERIFY(ascii.glyph(pool).isEmpty());

    CompactCell styled;
    styled.setForeground(TermColor::indexed(200));
    styled.setBackground(TermColor::rgb(0x12, 0x34, 0x56));
    const TermColor fg = styled.foreground();
    const TermColor bg = styled.background();
    QCOMPARE(fg.kind, TermColor::Indexed);
    QCOMPARE(fg.value, 200u);
    QCOMPARE(bg.kind, TermColor::Rgb);
    QCOMPARE(bg.value, 0x123456u);
    styled.setForeground(TermColor::defaultColor());
    QCOMPARE(styled.foreground().kind, TermColor::Default);

    CellAttributes attrs;
    attrs.bold = true;
    attrs.dim = true;
    attrs.italic = true;
    attrs.underline = true;
    attrs.blink = true;
    attrs.reverse = true;
    attrs.hidden = true;
    attrs.strikethrough = true;
    styled.setAttributes(attrs);
    QVERIFY(styled.attributes() == attrs);
    styled.setWidth(2);
    QCOMPARE(styled.width(), 2);
    QVERIFY(styled.attributes() == attrs);
    CellAttributes plain;
    styled.setAttributes(plain);
    QVERIFY(styled.attributes() == plain);
    QCOMPARE(styled.width(), 2);
    styled.setWidth(-1);
    QCOMPARE(styled.width(), 0);
    styled.setWidth(99);
    QCOMPARE(styled.width(), 2);

    pool.clear();
    QCOMPARE(pool.size(), 0);
    QVERIFY(pool.glyph(0).isEmpty());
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
