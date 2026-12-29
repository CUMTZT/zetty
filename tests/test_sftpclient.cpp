#include "core/SftpClient.h"
#include "core/SshConfigResolver.h"
#include "core/SftpCopyJob.h"
#include "core/LocalStage.h"
#include "PrivateFileCheck.h"
#include "core/SftpTransfer.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

#include <algorithm>
#include <cstdio>

#include <sys/stat.h>

using namespace zerminal;

class TestSftpClient : public QObject {
    Q_OBJECT

private slots:
    void transientSftpErrorClassifierBoundaries();
    void interactiveLoginRequiresMatchingEndpoint();
    void systemDirectoryListing();
#ifdef Q_OS_UNIX
    void systemReconnectsAfterTransientListFailure();
    void systemMkdirResumesAfterReconnect();
    void systemCleansRemoteTempAfterReconnect();
    void systemDoesNotReconnectOnHardFailure();
    void systemDoesNotReconnectWhenDisabled();
    void systemChmodCommand();
    void systemRenameChecksTargetAndRenames();
    void systemTransferFailurePreservesTarget();
    void systemUploadRetriesWithResume();
    void systemUploadResumesAfterReconnect();
    void systemDownloadRetriesWithResume();
    void systemStopCleansRemoteTemp();
    void systemCleanupFailureDoesNotUndoCommit();
    void systemNonRegularSourceIsRejected();
    void systemUnlistedTargetIsNotOverwritten();
#endif

    void localStageBinaryAndUnicode();
    void localStageDoesNotDeleteExistingTarget();
    void localStageCancelledDoesNotCreateTarget();
    void localTransferCommit();
    void localCommitRejectsNonRegularTargets();
#ifdef Q_OS_UNIX
    void systemCancelDownloadDuringStart();
    void systemCancelDownloadOnFinalProgress();
    void systemDownloadRejectsSymlinkTarget();
    void systemEnqueueDuringProgressKeepsCurrentJob();
    void systemCancelTransfersKeepsConnection();
    void systemCompletedDownloadDoesNotDeleteReusedTempPath();
    void systemCancelDownloadAfterPartialWrite();
#endif

    void copyJobCopiesFilesAndDirectories();
    void copyJobReportsUploadFailure();
    void copyJobRollsBackUploadFailure();
    void copyJobRollsBackMkdirFailure();
    void copyJobReportsCleanupFailure();
    void copyJobCancelRollsBackUploads();
    void copyJobCancelDuringScan();
    void copyNameUsesSuffixes();
};

void TestSftpClient::transientSftpErrorClassifierBoundaries()
{
    QVERIFY(!isTransientSftpConnectionError(
        QStringLiteral("remote open \"/tmp/socket/file\": No such file or directory（SFTP 2）")));
    QVERIFY(!isTransientSftpConnectionError(
        QStringLiteral("remote open \"/tmp/file\": failure（SFTP 60）")));
    QVERIFY(!isTransientSftpConnectionError(QStringLiteral("sftp 60")));
    QVERIFY(!isTransientSftpConnectionError(
        QStringLiteral("Permission denied（SFTP 6）")));
    QVERIFY(isTransientSftpConnectionError(QStringLiteral("连接已断开（SFTP 6）")));
    QVERIFY(isTransientSftpConnectionError(QStringLiteral("连接丢失（SFTP 7）")));
    QVERIFY(isTransientSftpConnectionError(QStringLiteral("Socket error: connection reset")));
    QVERIFY(isTransientSftpConnectionError(QStringLiteral("sftp 6")));
    QVERIFY(!isTransientSftpConnectionError(QStringLiteral("mysftp 6")));
    QVERIFY(!isTransientSftpConnectionError(
        QStringLiteral("remote open \"/tmp/connection reset\": failure（SFTP 2）")));
    QVERIFY(!isTransientSftpConnectionError(
        QStringLiteral("remote open \"/tmp/sftp 6\": failure（SFTP 2）")));
    QVERIFY(!isTransientSftpConnectionError(QStringLiteral("bad socket")));
    QVERIFY(!isTransientSftpConnectionError(QStringLiteral("not a socket")));
    QVERIFY(isTransientSftpConnectionError(QStringLiteral("Socket error（SFTP 2）")));
    QVERIFY(!isTransientSftpConnectionError(
        QStringLiteral("remote open \"/tmp/a\\\"connection reset\": failure（SFTP 2）")));
}

static bool hasTransferTempFiles(const QString &path)
{
    const QStringList entries = QDir(path).entryList(
        QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot);
    for (const QString &entry : entries) {
        if (entry.startsWith(QStringLiteral(".zerminal-part-")))
            return true;
    }
    return false;
}

static QByteArray fileContents(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QByteArray();
    return file.readAll();
}

class FakeSftpClient : public SftpClient {
public:
    QString failUploadPath;
    QString failDirectoryPath;
    bool failRemovals = false;

    bool start(QString *) override { return true; }
    void stop() override {}
    bool reconnect(QString *error) override { return start(error); }
    void updateLaunchSpec(const SftpLaunchSpec &) override {}
    void cancelTransfers() override {}

    SftpRequestId listDirectory(const QString &path,
                                bool resolveSymlinks = true) override
    {
        Q_UNUSED(resolveSymlinks);
        const SftpRequestId requestId = nextRequestId();
        QTimer::singleShot(0, this, [this, path, requestId]() {
            const QDir directory(path);
            if (!directory.exists()) {
                emit directoryListed(path, {}, QStringLiteral("源目录不存在"),
                                     requestId);
                return;
            }
            QVector<SftpEntry> entries;
            const QFileInfoList infos = directory.entryInfoList(
                QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
            for (const QFileInfo &info : infos) {
                SftpEntry entry;
                entry.name = info.fileName();
                entry.size = static_cast<quint64>(qMax<qint64>(0, info.size()));
                entry.isSymlink = info.isSymLink();
                entry.isDirectory = info.isDir();
                entry.isRegularFile = info.isFile() && !info.isSymLink();
                entries.append(entry);
            }
            emit directoryListed(path, entries, QString(), requestId);
        });
        return requestId;
    }

    SftpRequestId resolveSymlink(const QString &path) override
    {
        const SftpRequestId requestId = nextRequestId();
        QTimer::singleShot(0, this, [this, path, requestId]() {
            const QFileInfo info(path);
            if (!info.exists()) {
                emit symlinkResolved(path, false,
                                     QStringLiteral("符号链接目标不存在"), requestId);
            } else {
                emit symlinkResolved(path, info.isDir(), QString(), requestId);
            }
        });
        return requestId;
    }

    SftpRequestId downloadFile(const QString &remotePath, const QString &localPath,
                               qint64, bool allowOverwrite) override
    {
        const SftpRequestId requestId = nextRequestId();
        QTimer::singleShot(0, this,
                           [this, remotePath, localPath, allowOverwrite, requestId]() {
            if (!QFileInfo::exists(remotePath)) {
                emit transferFinished(false, localPath, remotePath,
                                      QStringLiteral("源文件不存在"), requestId);
                return;
            }
            if (!allowOverwrite && QFileInfo::exists(localPath)) {
                emit transferFinished(false, localPath, remotePath,
                                      QStringLiteral("本地文件已存在"), requestId);
                return;
            }
            QFile::remove(localPath);
            if (!QFile::copy(remotePath, localPath)) {
                emit transferFinished(false, localPath, remotePath,
                                      QStringLiteral("模拟下载失败"), requestId);
                return;
            }
            const qint64 size = QFileInfo(localPath).size();
            emit transferProgress(localPath, remotePath, size, size, requestId);
            emit transferFinished(true, localPath, remotePath, QString(), requestId);
        });
        return requestId;
    }

    SftpRequestId uploadFile(const QString &localPath, const QString &remotePath,
                             bool allowOverwrite) override
    {
        const SftpRequestId requestId = nextRequestId();
        QTimer::singleShot(0, this,
                           [this, localPath, remotePath, allowOverwrite, requestId]() {
            if (remotePath == failUploadPath) {
                emit transferFinished(false, localPath, remotePath,
                                      QStringLiteral("模拟上传失败"), requestId);
                return;
            }
            if (!allowOverwrite && QFileInfo::exists(remotePath)) {
                emit transferFinished(false, localPath, remotePath,
                                      QStringLiteral("远端文件已存在"), requestId);
                return;
            }
            if (!QFileInfo(remotePath).dir().exists()) {
                emit transferFinished(false, localPath, remotePath,
                                      QStringLiteral("目标目录不存在"), requestId);
                return;
            }
            QFile::remove(remotePath);
            if (!QFile::copy(localPath, remotePath)) {
                emit transferFinished(false, localPath, remotePath,
                                      QStringLiteral("模拟写入失败"), requestId);
                return;
            }
            const qint64 size = QFileInfo(localPath).size();
            emit transferProgress(localPath, remotePath, size, size, requestId);
            emit transferFinished(true, localPath, remotePath, QString(), requestId);
        });
        return requestId;
    }

    SftpRequestId createDirectory(const QString &path) override
    {
        const SftpRequestId requestId = nextRequestId();
        QTimer::singleShot(0, this, [this, path, requestId]() {
            if (path == failDirectoryPath) {
                emit operationFinished(QStringLiteral("mkdir"), false, path,
                                       QStringLiteral("模拟创建目录失败"), requestId);
                return;
            }
            const bool ok = QDir().mkpath(path);
            emit operationFinished(QStringLiteral("mkdir"), ok, path,
                                   ok ? QString() : QStringLiteral("模拟创建目录失败"),
                                   requestId);
        });
        return requestId;
    }

    SftpRequestId removeFile(const QString &path) override
    {
        const SftpRequestId requestId = nextRequestId();
        QTimer::singleShot(0, this, [this, path, requestId]() {
            if (failRemovals) {
                emit operationFinished(QStringLiteral("unlink"), false, path,
                                       QStringLiteral("模拟删除文件失败"), requestId);
                return;
            }
            const bool ok = QFile::remove(path);
            emit operationFinished(QStringLiteral("unlink"), ok, path,
                                   ok ? QString() : QStringLiteral("模拟删除文件失败"),
                                   requestId);
        });
        return requestId;
    }

    SftpRequestId removeDirectory(const QString &path) override
    {
        const SftpRequestId requestId = nextRequestId();
        QTimer::singleShot(0, this, [this, path, requestId]() {
            if (failRemovals) {
                emit operationFinished(QStringLiteral("rmdir"), false, path,
                                       QStringLiteral("模拟删除目录失败"), requestId);
                return;
            }
            const bool ok = QDir().rmdir(path);
            emit operationFinished(QStringLiteral("rmdir"), ok, path,
                                   ok ? QString() : QStringLiteral("模拟删除目录失败"),
                                   requestId);
        });
        return requestId;
    }

    SftpRequestId renamePath(const QString &, const QString &) override
    {
        return nextRequestId();
    }

    SftpRequestId chmodPath(const QString &path, quint32 mode) override
    {
        const SftpRequestId requestId = nextRequestId();
        QTimer::singleShot(0, this, [this, path, mode, requestId]() {
            const bool ok = QFile::setPermissions(
                path, static_cast<QFileDevice::Permissions>(mode & 07777));
            emit operationFinished(QStringLiteral("chmod"), ok, path,
                                   ok ? QString() : QStringLiteral("模拟修改权限失败"),
                                   requestId);
        });
        return requestId;
    }
};

class CancelableCopySftpClient : public FakeSftpClient {
public:
    SftpRequestId uploadFile(const QString &localPath, const QString &remotePath,
                             bool allowOverwrite) override
    {
        const SftpRequestId requestId = nextRequestId();
        pendingUploads_.append(Upload{localPath, remotePath, allowOverwrite,
                                      requestId});
        startNextUpload();
        return requestId;
    }

    void cancelTransfers() override
    {
        canceled_ = true;
        while (!pendingUploads_.isEmpty()) {
            const Upload upload = pendingUploads_.takeFirst();
            emit transferFinished(false, upload.localPath, upload.remotePath,
                                  QStringLiteral("传输已取消"), upload.requestId);
        }
    }

private:
    struct Upload {
        QString localPath;
        QString remotePath;
        bool allowOverwrite = false;
        SftpRequestId requestId = kInvalidSftpRequestId;
    };

    void startNextUpload()
    {
        if (canceled_ || uploadTimerRunning_ || pendingUploads_.isEmpty())
            return;
        uploadTimerRunning_ = true;
        QTimer::singleShot(20, this, [this]() {
            uploadTimerRunning_ = false;
            if (canceled_ || pendingUploads_.isEmpty())
                return;
            const Upload upload = pendingUploads_.takeFirst();
            if (!upload.allowOverwrite && QFileInfo::exists(upload.remotePath)) {
                emit transferFinished(false, upload.localPath, upload.remotePath,
                                      QStringLiteral("远端文件已存在"),
                                      upload.requestId);
                startNextUpload();
                return;
            }
            QFile::remove(upload.remotePath);
            if (!QFile::copy(upload.localPath, upload.remotePath)) {
                emit transferFinished(false, upload.localPath, upload.remotePath,
                                      QStringLiteral("模拟写入失败"),
                                      upload.requestId);
                startNextUpload();
                return;
            }
            emit transferFinished(true, upload.localPath, upload.remotePath,
                                  QString(), upload.requestId);
            startNextUpload();
        });
    }

    QVector<Upload> pendingUploads_;
    bool uploadTimerRunning_ = false;
    bool canceled_ = false;
};

static void connectCopyJob(SftpCopyJob &job, SftpClient &client)
{
    QObject::connect(&client, &SftpClient::directoryListed,
                     &job, &SftpCopyJob::handleDirectoryListed);
    QObject::connect(&client, &SftpClient::transferProgress,
                     &job, &SftpCopyJob::handleTransferProgress);
    QObject::connect(&client, &SftpClient::transferFinished,
                     &job, &SftpCopyJob::handleTransferFinished);
    QObject::connect(&client, &SftpClient::operationFinished,
                     &job, &SftpCopyJob::handleOperationFinished);
}

static bool writeTextFile(const QString &path, const QByteArray &contents)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    return file.write(contents) == contents.size();
}

// Run this executable as a portable sftp -b - fixture. Include both date
// orders observed in real OpenSSH listings, including filenames with spaces.
static int listingFixture()
{
    char input[1024];
    if (!std::fgets(input, sizeof(input), stdin))
        return 1;
    const QByteArray command(input);
    if (command.startsWith("pwd"))
        std::puts("Remote working directory: /home/user");
    else if (command.startsWith("ls -la") && command.contains("link"))
        std::puts("drwxr-xr-x    1 user  staff    12 Dec 15 21:57 /my files/link");
    else if (command.startsWith("ls -la"))
        std::puts(R"(drwxr-xr-x    ? user  staff    64 Dec 15 21:56 /my files/.
drwxr-xr-x    ? user  staff    64 Dec 15 21:56 /my files/..
-rw-r--r--    ? user  staff    26 Dec 15 21:56 /my files/my report.txt
-rw-r--r--    ? user  staff    12 Dec 15 21:56 /my files/.hidden report.txt
drwxr-xr-x    2 user  staff    64 Dec 15 21:56 /my files/.hidden dir
drwxr-xr-x    2 user  staff   128 Dec 15  2025 relative dir
lrwxr-xr-x    1 user  staff    12 Dec 15 21:57 /my files/link -> /other/target
-rw-rw-rw-   1 0        0               6 20 Dec 23:14 windows file.txt)");
    else
        return 1;
    return 0;
}

void TestSftpClient::interactiveLoginRequiresMatchingEndpoint()
{
    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.id = QStringLiteral("test-server");
    spec.profile.host = QStringLiteral("127.0.0.1");
    spec.profile.user = QStringLiteral("test");
    spec.profile.port = 2200;
    spec.knownHostsPath = QStringLiteral("/tmp/test-known-hosts");
    spec.sshSettings.connectTimeout = 7;
    SshResolvedConfig resolved;
    resolved.ok = true;
    resolved.hostName = spec.profile.host;
    resolved.user = spec.profile.user;
    resolved.port = spec.profile.port;
    resolved.interactiveAuthMethods = QStringList{QStringLiteral("password"),
                                                  QStringLiteral("keyboard-interactive")};
    const QString failure = QStringLiteral(
        "test@127.0.0.1: Permission denied (publickey,password).\r\nConnection closed\r\n");
    const auto plan = interactiveSftpPlan(spec, failure, resolved);
    QVERIFY(plan);
    QCOMPARE(plan->target.id, spec.profile.id);
    QCOMPARE(plan->target.host, spec.profile.host);
    QCOMPARE(plan->target.user, spec.profile.user);
    QCOMPARE(plan->target.port, spec.profile.port);
    QCOMPARE(plan->target.authMethod, SshAuthMethod::Password);
    QCOMPARE(plan->connectTimeout, 7);
    QCOMPARE(plan->knownHostsPath, spec.knownHostsPath);
    const auto keyboard = interactiveSftpPlan(spec, QStringLiteral(
        "test@127.0.0.1: Permission denied (keyboard-interactive)."), resolved);
    QVERIFY(keyboard);
    QCOMPARE(keyboard->target.authMethod, SshAuthMethod::KeyboardInteractive);

    QVERIFY(!interactiveSftpPlan(spec, QStringLiteral("open /file: Permission denied"), resolved));
    QVERIFY(!interactiveSftpPlan(spec, QStringLiteral(
        "test@127.0.0.1: Permission denied (publickey)."), resolved));
    QVERIFY(!interactiveSftpPlan(spec, QStringLiteral(
        "Host key verification failed.\n") + failure, resolved));
    QVERIFY(!interactiveSftpPlan(spec, QStringLiteral("other@127.0.0.1: Permission denied (password)."),
                                 resolved));
    auto config = resolved;
    config.interactiveAuthMethods.clear();
    QVERIFY(!interactiveSftpPlan(spec, failure, config));
    config = resolved;
    config.proxyJump = QStringLiteral("bastion");
    QVERIFY(!interactiveSftpPlan(spec, failure, config));
    config = resolved;
    config.hostName = QStringLiteral("different.example");
    QVERIFY(!interactiveSftpPlan(spec, failure, config));
    config = resolved;
    config.port = 22;
    QVERIFY(!interactiveSftpPlan(spec, failure, config));
    auto custom = spec;
    custom.profile.proxy.type = ProxyType::Socks5;
    custom.profile.proxy.host = QStringLiteral("127.0.0.1");
    custom.profile.proxy.port = 1080;
    QVERIFY(!interactiveSftpPlan(custom, failure, resolved));
    custom = spec;
    custom.profile.extraArgs = QStringLiteral("-F custom.conf");
    QVERIFY(!interactiveSftpPlan(custom, failure, resolved));
    custom = spec;
    custom.controlPath = QStringLiteral("/tmp/ssh-socket");
    QVERIFY(!interactiveSftpPlan(custom, failure, resolved));
    custom = spec;
    custom.knownHostsPath.clear();
    config = resolved;
    config.userKnownHostsFiles = QStringLiteral("/tmp/other-known-hosts");
    QVERIFY(!interactiveSftpPlan(custom, failure, config));
}

void TestSftpClient::systemDirectoryListing()
{
    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.profile.extraArgs = QStringLiteral("--listing-fixture");
    spec.sftpProgram = QCoreApplication::applicationFilePath();
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy listed(client.get(), &SftpClient::directoryListed);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE(ready.count(), 1);
    const SftpRequestId listId = client->listDirectory(QStringLiteral("/my files"));
    QVERIFY(listId != kInvalidSftpRequestId);
    QTRY_COMPARE(listed.count(), 1);
    QCOMPARE(listed.first().at(3).toULongLong(),
             static_cast<qulonglong>(listId));
    const auto entries = listed.first().at(1).value<SftpEntryList>();
    QCOMPARE(entries.size(), 6);
    QCOMPARE(entries.at(0).name, QStringLiteral("my report.txt"));
    QCOMPARE(entries.at(0).size, quint64(26));
    QCOMPARE(entries.at(1).name, QStringLiteral(".hidden report.txt"));
    QCOMPARE(entries.at(2).name, QStringLiteral(".hidden dir"));
    QVERIFY(entries.at(2).isDirectory);
    QCOMPARE(entries.at(3).name, QStringLiteral("relative dir"));
    QVERIFY(entries.at(3).isDirectory);
    QCOMPARE(entries.at(4).name, QStringLiteral("link"));
    QVERIFY(entries.at(4).isSymlink);
    QVERIFY(entries.at(4).isDirectory);
    QCOMPARE(entries.at(5).name, QStringLiteral("windows file.txt"));
    QCOMPARE(entries.at(5).size, quint64(6));
    QVERIFY(entries.at(5).mtime > 0);

    QSignalSpy resolved(client.get(), &SftpClient::symlinkResolved);
    const SftpRequestId resolveId =
        client->resolveSymlink(QStringLiteral("/my files/link"));
    QVERIFY(resolveId != kInvalidSftpRequestId);
    QTRY_COMPARE(resolved.count(), 1);
    QCOMPARE(resolved.at(0).at(0).toString(), QStringLiteral("/my files/link"));
    QVERIFY(resolved.at(0).at(1).toBool());
    QVERIFY(resolved.at(0).at(2).toString().isEmpty());
    QCOMPARE(resolved.at(0).at(3).toULongLong(),
             static_cast<qulonglong>(resolveId));
}

#ifdef Q_OS_UNIX
void TestSftpClient::systemReconnectsAfterTransientListFailure()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString marker = dir.filePath(QStringLiteral("list-count"));
    const QString programPath = dir.filePath(QStringLiteral("fake-sftp-reconnect"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
while IFS= read -r command; do
    case "$command" in
        pwd)
            echo 'Remote working directory: /home/user'
            ;;
        ls\ -la*)
            count=0
            if [ -f '@MARKER@' ]; then
                count=$(cat '@MARKER@')
            fi
            count=$((count + 1))
            printf '%s\n' "$count" > '@MARKER@'
            if [ "$count" -lt 2 ]; then
                echo 'Connection closed' >&2
                exit 255
            fi
            echo '-rw-r--r-- 1 user staff 4 Dec 15 21:56 /home/user/alpha.txt'
            ;;
        *)
            exit 1
            ;;
    esac
done
)SCRIPT");
    script.replace(QStringLiteral("@MARKER@"), marker);
    program.write(script.toUtf8());
    program.close();
    QVERIFY(program.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                   | QFileDevice::ExeOwner));

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = programPath;
    spec.autoReconnect = true;
    spec.reconnectMaxAttempts = 3;
    spec.reconnectIntervalMs = 20;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy lost(client.get(), &SftpClient::connectionLost);
    QSignalSpy scheduled(client.get(), &SftpClient::reconnectScheduled);
    QSignalSpy recovered(client.get(), &SftpClient::connectionRecovered);
    QSignalSpy listed(client.get(), &SftpClient::directoryListed);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 5000);

    client->listDirectory(QStringLiteral("/home/user"), false);
    QTRY_COMPARE_WITH_TIMEOUT(listed.count(), 1, 5000);
    QVERIFY(listed.at(0).at(2).toString().isEmpty());
    const SftpEntryList entries = listed.at(0).at(1).value<SftpEntryList>();
    QCOMPARE(entries.size(), 1);
    QCOMPARE(entries.first().name, QStringLiteral("alpha.txt"));
    QCOMPARE(lost.count(), 1);
    QCOMPARE(scheduled.count(), 1);
    QCOMPARE(scheduled.at(0).at(0).toInt(), 1);
    QCOMPARE(scheduled.at(0).at(1).toInt(), 3);
    QCOMPARE(recovered.count(), 1);
    client->stop();
}

void TestSftpClient::systemMkdirResumesAfterReconnect()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString remoteRoot = dir.filePath(QStringLiteral("remote"));
    QVERIFY(QDir().mkpath(remoteRoot));
    const QString target = remoteRoot + QStringLiteral("/created");
    const QString mkdirLog = dir.filePath(QStringLiteral("mkdir.log"));
    const QString programPath = dir.filePath(QStringLiteral("fake-sftp-mkdir-reconnect"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
remote='@REMOTE@'
mkdirlog='@MKDIRLOG@'
while IFS= read -r command; do
    case "$command" in
        pwd)
            echo "Remote working directory: $remote"
            ;;
        ls\ -la\ *)
            path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)"$/\1/')
            /bin/ls -la "$path"
            ;;
        mkdir\ *)
            printf '%s\n' "$command" >> "$mkdirlog"
            path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)"$/\1/')
            mkdir -p "$path"
            echo 'Connection closed' >&2
            exit 255
            ;;
        *)
            exit 1
            ;;
    esac
done
)SCRIPT");
    script.replace(QStringLiteral("@REMOTE@"), remoteRoot);
    script.replace(QStringLiteral("@MKDIRLOG@"), mkdirLog);
    program.write(script.toUtf8());
    program.close();
    QVERIFY(program.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                   | QFileDevice::ExeOwner));

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = programPath;
    spec.autoReconnect = true;
    spec.reconnectMaxAttempts = 3;
    spec.reconnectIntervalMs = 50;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy lost(client.get(), &SftpClient::connectionLost);
    QSignalSpy recovered(client.get(), &SftpClient::connectionRecovered);
    QSignalSpy scheduled(client.get(), &SftpClient::reconnectScheduled);
    QSignalSpy operations(client.get(), &SftpClient::operationFinished);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 5000);

    client->createDirectory(target);
    QTRY_COMPARE_WITH_TIMEOUT(operations.count(), 1, 5000);
    QCOMPARE(operations.at(0).at(0).toString(), QStringLiteral("mkdir"));
    QVERIFY(operations.at(0).at(1).toBool());
    QCOMPARE(operations.at(0).at(2).toString(), target);
    QVERIFY(QFileInfo(target).isDir());
    QCOMPARE(lost.count(), 1);
    QCOMPARE(recovered.count(), 1);
    QVERIFY(scheduled.count() >= 1);
    QFile log(mkdirLog);
    QVERIFY(log.open(QIODevice::ReadOnly));
    QCOMPARE(log.readAll().trimmed().count('\n') + 1, 1);
    client->stop();
}

void TestSftpClient::systemCleansRemoteTempAfterReconnect()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString remoteRoot = dir.filePath(QStringLiteral("remote"));
    QVERIFY(QDir().mkpath(remoteRoot));
    const QString downMarker = dir.filePath(QStringLiteral("connection-down"));
    const QString source = dir.filePath(QStringLiteral("source.txt"));
    const QString target = remoteRoot + QStringLiteral("/target.txt");
    {
        QFile file(source);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QVERIFY(file.write("payload") == QByteArray("payload").size());
    }
    const QString programPath = dir.filePath(QStringLiteral("fake-sftp-cleanup-reconnect"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
remote='@REMOTE@'
down='@DOWN@'
while IFS= read -r command; do
    case "$command" in
        pwd)
            if [ -f "$down" ]; then
                echo 'Connection closed' >&2
                exit 255
            fi
            echo "Remote working directory: $remote"
            ;;
        put\ -p*)
            first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
            second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
            mkdir -p "$(dirname "$second")"
            cp "$first" "$second" || exit 1
            if [ -f "$down" ]; then
                echo 'Connection closed' >&2
                exit 255
            fi
            ;;
        -rm\ *)
            path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)"$/\1/')
            if [ -f "$down" ]; then
                echo 'Connection closed' >&2
                exit 255
            fi
            rm -f "$path"
            ;;
        *)
            exit 1
            ;;
    esac
done
)SCRIPT");
    script.replace(QStringLiteral("@REMOTE@"), remoteRoot);
    script.replace(QStringLiteral("@DOWN@"), downMarker);
    program.write(script.toUtf8());
    program.close();
    QVERIFY(program.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                   | QFileDevice::ExeOwner));

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = programPath;
    spec.autoReconnect = true;
    spec.reconnectMaxAttempts = 1;
    spec.reconnectIntervalMs = 50;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy closed(client.get(), &SftpClient::connectionClosed);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 5000);
    {
        QFile marker(downMarker);
        QVERIFY(marker.open(QIODevice::WriteOnly | QIODevice::Truncate));
    }
    client->uploadFile(source, target, false);
    QTRY_COMPARE_WITH_TIMEOUT(closed.count(), 1, 30000);
    QVERIFY(!QDir(remoteRoot)
                 .entryList({QStringLiteral(".zerminal-part-*")},
                            QDir::Files | QDir::Hidden)
                 .isEmpty());
    QVERIFY(QFile::remove(downMarker));
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 2, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(
        QDir(remoteRoot)
            .entryList({QStringLiteral(".zerminal-part-*")},
                       QDir::Files | QDir::Hidden)
            .isEmpty(),
        10000);
    client->stop();
}

void TestSftpClient::systemDoesNotReconnectOnHardFailure()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString programPath = dir.filePath(QStringLiteral("fake-sftp-hard-failure"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    program.write(R"SCRIPT(#!/bin/sh
read -r command
echo 'Permission denied (publickey).' >&2
exit 255
)SCRIPT");
    program.close();
    QVERIFY(program.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                   | QFileDevice::ExeOwner));

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = programPath;
    spec.autoReconnect = true;
    spec.reconnectMaxAttempts = 3;
    spec.reconnectIntervalMs = 20;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy queued(client.get(), &SftpClient::reconnectScheduled);
    QSignalSpy closed(client.get(), &SftpClient::connectionClosed);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE_WITH_TIMEOUT(closed.count(), 1, 5000);
    QTest::qWait(50);
    QCOMPARE(ready.count(), 0);
    QCOMPARE(queued.count(), 0);
    client->stop();
}

void TestSftpClient::systemDoesNotReconnectWhenDisabled()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString programPath = dir.filePath(QStringLiteral("fake-sftp-disabled-reconnect"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    program.write(R"SCRIPT(#!/bin/sh
read -r command
echo 'Connection closed' >&2
exit 255
)SCRIPT");
    program.close();
    QVERIFY(program.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                   | QFileDevice::ExeOwner));

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = programPath;
    spec.autoReconnect = false;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy queued(client.get(), &SftpClient::reconnectScheduled);
    QSignalSpy closed(client.get(), &SftpClient::connectionClosed);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE_WITH_TIMEOUT(closed.count(), 1, 5000);
    QTest::qWait(50);
    QCOMPARE(queued.count(), 0);
    client->stop();
}

void TestSftpClient::systemChmodCommand()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString programPath = dir.filePath(QStringLiteral("fake-sftp-chmod"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    program.write(R"SCRIPT(#!/bin/sh
read -r command
case "$command" in
    pwd) echo 'Remote working directory: /home/user' ;;
    chmod\ *) printf '%s\n' "$command" >> "$(dirname "$0")/chmod.log" ;;
    *) exit 1 ;;
esac
)SCRIPT");
    program.close();
    QVERIFY(program.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = programPath;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy operations(client.get(), &SftpClient::operationFinished);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE(ready.count(), 1);

    const SftpRequestId chmodId =
        client->chmodPath(QStringLiteral("/my files/target.txt"), 0644);
    QVERIFY(chmodId != kInvalidSftpRequestId);
    QTRY_COMPARE(operations.count(), 1);
    QCOMPARE(operations.at(0).at(0).toString(), QStringLiteral("chmod"));
    QVERIFY(operations.at(0).at(1).toBool());
    QCOMPARE(operations.at(0).at(2).toString(), QStringLiteral("/my files/target.txt"));
    QCOMPARE(operations.at(0).at(4).toULongLong(),
             static_cast<qulonglong>(chmodId));

    const QString logPath = dir.filePath(QStringLiteral("chmod.log"));
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(logPath), 5000);
    QFile log(logPath);
    QVERIFY(log.open(QIODevice::ReadOnly));
    QCOMPARE(log.readAll(), QByteArray("chmod 644 \"/my files/target.txt\"\n"));
}

void TestSftpClient::systemRenameChecksTargetAndRenames()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString programPath = dir.filePath(QStringLiteral("fake-sftp-rename"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    program.write(R"(#!/bin/sh
read -r command
case "$command" in
    pwd) echo 'Remote working directory: /home/user' ;;
    ls\ -la*)
        if [ -f "$(dirname "$0")/target-present" ]; then
            cat <<'LIST'
-rw-r--r--    1 user  staff    10 Dec 15 21:56 /home/user/source.txt
-rw-r--r--    1 user  staff    10 Dec 15 21:56 /home/user/renamed.txt
LIST
        else
            cat <<'LIST'
-rw-r--r--    1 user  staff    10 Dec 15 21:56 /home/user/source.txt
LIST
        fi
        ;;
    rename\ *) echo "$command" >> "$(dirname "$0")/rename.log" ;;
    *) exit 1 ;;
esac
)");
    program.close();
    QVERIFY(program.setPermissions(QFile::ReadOwner | QFile::ExeOwner));

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = program.fileName();
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy operations(client.get(), &SftpClient::operationFinished);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE(ready.count(), 1);

    client->renamePath(QStringLiteral("/home/user/source.txt"),
                       QStringLiteral("/home/user/renamed.txt"));
    QTRY_COMPARE(operations.count(), 1);
    QCOMPARE(operations.at(0).at(0).toString(), QStringLiteral("rename"));
    QVERIFY2(operations.at(0).at(1).toBool(),
             qPrintable(operations.at(0).at(3).toString()));

    QFile marker(dir.filePath(QStringLiteral("target-present")));
    QVERIFY(marker.open(QIODevice::WriteOnly));
    marker.close();
    client->renamePath(QStringLiteral("/home/user/source.txt"),
                       QStringLiteral("/home/user/renamed.txt"));
    QTRY_COMPARE(operations.count(), 2);
    QCOMPARE(operations.at(1).at(0).toString(), QStringLiteral("rename"));
    QVERIFY(!operations.at(1).at(1).toBool());
    QVERIFY(operations.at(1).at(3).toString().contains(
        QStringLiteral("目标名称已存在")));

    QFile log(dir.filePath(QStringLiteral("rename.log")));
    QVERIFY(log.open(QIODevice::ReadOnly));
    QCOMPARE(log.readAll().count('\n'), 1);
}

void TestSftpClient::systemTransferFailurePreservesTarget()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString programPath = dir.filePath(QStringLiteral("fake-sftp-failure"));
    const QString markerPath = dir.filePath(QStringLiteral("failure-marker"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
while IFS= read -r command; do
    case "$command" in
        pwd)
            echo 'Remote working directory: /home/user'
            ;;
        put*|get*)
            path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"[^"]*" "([^"]*)"$/\1/')
            if [ -z "$path" ]; then
                exit 2
            fi
            printf 'partial' > "$path"
            printf '%s\n' "$path" >> '@MARKER@'
            exit 1
            ;;
        rm*)
            path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)"$/\1/')
            if [ -n "$path" ]; then
                rm -f "$path"
            fi
            ;;
        *)
            exit 1
            ;;
    esac
done
)SCRIPT");
    script.replace(QStringLiteral("@MARKER@"), markerPath);
    program.write(script.toUtf8());
    program.close();
    QVERIFY(program.setPermissions(QFile::ReadOwner | QFile::ExeOwner));

    const QString uploadTarget = dir.filePath(QStringLiteral("upload-target.txt"));
    const QString localSource = dir.filePath(QStringLiteral("source.txt"));
    const QString downloadTarget = dir.filePath(QStringLiteral("download-target.txt"));
    {
        QFile file(uploadTarget);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("original-upload");
    }
    {
        QFile file(localSource);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("new-upload");
    }
    {
        QFile file(downloadTarget);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("original-download");
    }

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = programPath;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy transfer(client.get(), &SftpClient::transferFinished);
    QSignalSpy retrying(client.get(), &SftpClient::transferRetrying);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE(ready.count(), 1);

    client->uploadFile(localSource, uploadTarget, true);
    QTRY_COMPARE(transfer.count(), 1);
    QVERIFY(!transfer.at(0).at(0).toBool());
    QCOMPARE(retrying.count(), 2);
    QCOMPARE(fileContents(uploadTarget), QByteArray("original-upload"));
    QVERIFY(QFileInfo::exists(markerPath));
    QVERIFY(fileContents(markerPath).contains(".zerminal-part-"));
    QTRY_VERIFY(!hasTransferTempFiles(dir.path()));

    QFile::remove(markerPath);
    client->downloadFile(QStringLiteral("/remote/file"), downloadTarget, -1, true);
    QTRY_COMPARE(transfer.count(), 2);
    QVERIFY(!transfer.at(1).at(0).toBool());
    QCOMPARE(retrying.count(), 4);
    QCOMPARE(fileContents(downloadTarget), QByteArray("original-download"));
    QVERIFY(QFileInfo::exists(markerPath));
    QVERIFY(fileContents(markerPath).contains(".zerminal-part-"));
    QVERIFY(!hasTransferTempFiles(dir.path()));
    client->stop();
}

void TestSftpClient::systemUploadRetriesWithResume()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString markerPath = dir.filePath(QStringLiteral("upload-retry-marker"));
    const QString programPath = dir.filePath(QStringLiteral("fake-sftp-upload-retry"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
while IFS= read -r command; do
    case "$command" in
        pwd)
            echo 'Remote working directory: /home/user'
            ;;
        put\ -p\ -a*)
            first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
            second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
            printf '%s\n' "$command" >> '@MARKER@'
            [ -f "$second" ] || exit 3
            [ "$(wc -c < "$second")" -eq 5 ] || exit 4
            tail -c +6 "$first" >> "$second"
            ;;
        put\ -p*)
            first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
            second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
            printf '%s\n' "$command" >> '@MARKER@'
            head -c 5 "$first" > "$second"
            exit 1
            ;;
        ls\ -la*)
            ;;
        chmod*)
            ;;
        ln*)
            first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
            second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
            ln "$first" "$second" || exit 1
            ;;
        rm*)
            first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)"$/\1/')
            rm -f "$first"
            ;;
        *)
            exit 1
            ;;
    esac
done
)SCRIPT");
    script.replace(QStringLiteral("@MARKER@"), markerPath);
    program.write(script.toUtf8());
    program.close();
    QVERIFY(program.setPermissions(QFile::ReadOwner | QFile::ExeOwner));

    const QString source = dir.filePath(QStringLiteral("source.txt"));
    const QString target = dir.filePath(QStringLiteral("target.txt"));
    QVERIFY(writeTextFile(source, QByteArrayLiteral("0123456789abcdef")));

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = programPath;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy transfer(client.get(), &SftpClient::transferFinished);
    QSignalSpy retrying(client.get(), &SftpClient::transferRetrying);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE(ready.count(), 1);

    client->uploadFile(source, target, false);
    QTRY_COMPARE_WITH_TIMEOUT(transfer.count(), 1, 10000);
    QVERIFY2(transfer.at(0).at(0).toBool(),
             qPrintable(transfer.at(0).at(3).toString()));
    QCOMPARE(fileContents(target), QByteArrayLiteral("0123456789abcdef"));
    QCOMPARE(retrying.count(), 1);
    QCOMPARE(retrying.at(0).at(2).toInt(), 1);
    QCOMPARE(retrying.at(0).at(3).toInt(), 2);
    QStringList commands;
    for (const QString &line : QString::fromUtf8(fileContents(markerPath))
                                  .split(QLatin1Char('\n'))) {
        if (!line.isEmpty())
            commands.append(line);
    }
    QCOMPARE(commands.size(), 2);
    QVERIFY(commands.at(0).startsWith(QStringLiteral("put -p ")));
    QVERIFY(commands.at(1).startsWith(QStringLiteral("put -p -a ")));
    // UploadRename queues remote cleanup separately from transferFinished.
    QTRY_VERIFY(!hasTransferTempFiles(dir.path()));
    client->stop();
}

void TestSftpClient::systemUploadResumesAfterReconnect()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString markerPath = dir.filePath(QStringLiteral("reconnect-upload-marker"));
    const QString programPath = dir.filePath(QStringLiteral("fake-sftp-reconnect-upload"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
while IFS= read -r command; do
    case "$command" in
        pwd)
            echo 'Remote working directory: /home/user'
            ;;
        put\ -p*)
            first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
            second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
            count=0
            if [ -f '@MARKER@' ]; then
                count=$(cat '@MARKER@')
            fi
            count=$((count + 1))
            printf '%s\n' "$count" > '@MARKER@'
            if [ "$count" -le 3 ]; then
                if [ ! -f "$second" ]; then
                    head -c 5 "$first" > "$second"
                fi
                echo 'Connection closed' >&2
                exit 255
            fi
            tail -c +6 "$first" >> "$second"
            ;;
        ls\ -la*)
            ;;
        chmod*)
            ;;
        ln*)
            first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
            second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
            ln "$first" "$second" || exit 1
            ;;
        rm*)
            first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)"$/\1/')
            rm -f "$first"
            ;;
        *)
            exit 1
            ;;
    esac
done
)SCRIPT");
    script.replace(QStringLiteral("@MARKER@"), markerPath);
    program.write(script.toUtf8());
    program.close();
    QVERIFY(program.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                   | QFileDevice::ExeOwner));

    const QString source = dir.filePath(QStringLiteral("source.txt"));
    const QString target = dir.filePath(QStringLiteral("target.txt"));
    QVERIFY(writeTextFile(source, QByteArrayLiteral("0123456789abcdef")));

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = programPath;
    spec.autoReconnect = true;
    spec.reconnectMaxAttempts = 3;
    spec.reconnectIntervalMs = 20;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy lost(client.get(), &SftpClient::connectionLost);
    QSignalSpy scheduled(client.get(), &SftpClient::reconnectScheduled);
    QSignalSpy recovered(client.get(), &SftpClient::connectionRecovered);
    QSignalSpy transfer(client.get(), &SftpClient::transferFinished);
    QSignalSpy retrying(client.get(), &SftpClient::transferRetrying);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 5000);

    client->uploadFile(source, target, false);
    QTRY_COMPARE_WITH_TIMEOUT(transfer.count(), 1, 10000);
    QVERIFY2(transfer.at(0).at(0).toBool(),
             qPrintable(transfer.at(0).at(3).toString()));
    QCOMPARE(fileContents(target), QByteArrayLiteral("0123456789abcdef"));
    QCOMPARE(retrying.count(), 2);
    QCOMPARE(lost.count(), 1);
    QCOMPARE(scheduled.count(), 1);
    QCOMPARE(scheduled.at(0).at(0).toInt(), 1);
    QCOMPARE(recovered.count(), 1);
    QTRY_VERIFY(!hasTransferTempFiles(dir.path()));
    client->stop();
}

void TestSftpClient::systemDownloadRetriesWithResume()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString markerPath = dir.filePath(QStringLiteral("download-retry-marker"));
    const QString programPath = dir.filePath(QStringLiteral("fake-sftp-download-retry"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
while IFS= read -r command; do
    case "$command" in
        pwd)
            echo 'Remote working directory: /home/user'
            ;;
        get\ -a*)
            remote=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
            local=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
            printf '%s\n' "$command" >> '@MARKER@'
            [ -f "$local" ] || exit 3
            [ "$(wc -c < "$local")" -eq 5 ] || exit 4
            tail -c +6 "$remote" >> "$local"
            ;;
        get*)
            remote=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
            local=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
            printf '%s\n' "$command" >> '@MARKER@'
            head -c 5 "$remote" > "$local"
            exit 1
            ;;
        *)
            exit 1
            ;;
    esac
done
)SCRIPT");
    script.replace(QStringLiteral("@MARKER@"), markerPath);
    program.write(script.toUtf8());
    program.close();
    QVERIFY(program.setPermissions(QFile::ReadOwner | QFile::ExeOwner));

    const QString remote = dir.filePath(QStringLiteral("remote.txt"));
    const QString target = dir.filePath(QStringLiteral("target.txt"));
    QVERIFY(writeTextFile(remote, QByteArrayLiteral("0123456789abcdef")));

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = programPath;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy transfer(client.get(), &SftpClient::transferFinished);
    QSignalSpy retrying(client.get(), &SftpClient::transferRetrying);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE(ready.count(), 1);

    client->downloadFile(remote, target, 16, false);
    QTRY_COMPARE_WITH_TIMEOUT(transfer.count(), 1, 10000);
    QVERIFY2(transfer.at(0).at(0).toBool(),
             qPrintable(transfer.at(0).at(3).toString()));
    QCOMPARE(fileContents(target), QByteArrayLiteral("0123456789abcdef"));
    QCOMPARE(retrying.count(), 1);
    QCOMPARE(retrying.at(0).at(2).toInt(), 1);
    QCOMPARE(retrying.at(0).at(3).toInt(), 2);
    QStringList commands;
    for (const QString &line : QString::fromUtf8(fileContents(markerPath))
                                  .split(QLatin1Char('\n'))) {
        if (!line.isEmpty())
            commands.append(line);
    }
    QCOMPARE(commands.size(), 2);
    QVERIFY(commands.at(0).startsWith(QStringLiteral("get \"")));
    QVERIFY(commands.at(1).startsWith(QStringLiteral("get -a \"")));
    QVERIFY(!hasTransferTempFiles(dir.path()));
    client->stop();
}

void TestSftpClient::systemStopCleansRemoteTemp()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString markerPath = dir.filePath(QStringLiteral("stop-marker"));
    const QString programPath = dir.filePath(QStringLiteral("fake-sftp-stop"));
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

    const QString source = dir.filePath(QStringLiteral("source.txt"));
    {
        QFile file(source);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("stop-test");
    }
    const QString target = dir.filePath(QStringLiteral("target.txt"));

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
    QTRY_VERIFY_WITH_TIMEOUT(fileContents(markerPath).contains("cleanup-ran"), 10000);
    QVERIFY(!QFileInfo::exists(remoteTemp));
}

void TestSftpClient::systemCleanupFailureDoesNotUndoCommit()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString markerPath = dir.filePath(QStringLiteral("cleanup-marker"));
    const QString programPath = dir.filePath(QStringLiteral("fake-sftp-cleanup"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
while IFS= read -r command; do
    case "$command" in
        pwd)
            echo 'Remote working directory: /home/user'
            ;;
        put\ -p*|ln*)
            first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
            second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
            case "$command" in
                put\ -p*) cp "$first" "$second" ;;
                ln*) ln "$first" "$second" ;;
            esac
            ;;
        ls*)
            ;;
        rm*)
            printf 'cleanup-failed\n' >> '@MARKER@'
            exit 1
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

    const QString source = dir.filePath(QStringLiteral("source.txt"));
    const QByteArray content = QByteArrayLiteral("commit-content");
    {
        QFile file(source);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write(content), content.size());
    }
    const QString target = dir.filePath(QStringLiteral("target.txt"));

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = programPath;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy transfer(client.get(), &SftpClient::transferFinished);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE(ready.count(), 1);

    client->uploadFile(source, target, false);
    QTRY_COMPARE(transfer.count(), 1);
    QVERIFY2(transfer.at(0).at(0).toBool(),
             qPrintable(transfer.at(0).at(3).toString()));
    QCOMPARE(fileContents(target), content);
    QTRY_VERIFY_WITH_TIMEOUT(fileContents(markerPath).contains("cleanup-failed"), 10000);
    QCOMPARE(transfer.count(), 1);
    QVERIFY(hasTransferTempFiles(dir.path()));
    client->stop();
}

void TestSftpClient::systemNonRegularSourceIsRejected()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString programPath = dir.filePath(QStringLiteral("fake-sftp-type"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    program.write(R"SCRIPT(#!/bin/sh
read -r command
case "$command" in
    pwd) echo 'Remote working directory: /home/user' ;;
    *) exit 1 ;;
esac
)SCRIPT");
    program.close();
    QVERIFY(program.setPermissions(QFile::ReadOwner | QFile::ExeOwner));

    const QString fifo = dir.filePath(QStringLiteral("source.fifo"));
    QCOMPARE(::mkfifo(QFile::encodeName(fifo).constData(), 0600), 0);
    const QString target = dir.filePath(QStringLiteral("target.txt"));

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = programPath;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy transfer(client.get(), &SftpClient::transferFinished);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE(ready.count(), 1);

    client->uploadFile(fifo, target, false);
    QTRY_COMPARE(transfer.count(), 1);
    QVERIFY(!transfer.at(0).at(0).toBool());
    QVERIFY(!QFileInfo::exists(target));
    client->stop();
}

void TestSftpClient::systemUnlistedTargetIsNotOverwritten()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString programPath = dir.filePath(QStringLiteral("fake-sftp-hidden-listing"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    program.write(R"SCRIPT(#!/bin/sh
while IFS= read -r command; do
    case "$command" in
        pwd)
            echo 'Remote working directory: /home/user'
            ;;
        put\ -p*)
            first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
            second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
            cp "$first" "$second"
            ;;
        ls\ -la*)
            # Simulate a listing where the existing target entry is missing.
            ;;
        chmod*)
            ;;
        ln*)
            first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
            second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
            ln "$first" "$second" || exit 1
            ;;
        rename*)
            first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
            second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
            mv "$first" "$second"
            ;;
        rm*)
            first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)"$/\1/')
            rm -f "$first"
            ;;
        *)
            ;;
    esac
done
)SCRIPT");
    program.close();
    QVERIFY(program.setPermissions(QFile::ReadOwner | QFile::ExeOwner));

    const QString source = dir.filePath(QStringLiteral("source.txt"));
    const QString target = dir.filePath(QStringLiteral("target.txt"));
    {
        QFile file(source);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("new-content");
    }
    {
        QFile file(target);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("original-content");
    }

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = programPath;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy transfer(client.get(), &SftpClient::transferFinished);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE(ready.count(), 1);

    client->uploadFile(source, target, true);
    QTRY_COMPARE(transfer.count(), 1);
    QVERIFY(!transfer.at(0).at(0).toBool());
    QCOMPARE(fileContents(target), QByteArray("original-content"));
    QTRY_VERIFY_WITH_TIMEOUT(!hasTransferTempFiles(dir.path()), 10000);
    client->stop();
}
#endif

void TestSftpClient::localStageBinaryAndUnicode()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto source = dir.filePath(QStringLiteral("中文 文件.txt"));
    const auto stage = transferTempPath(source);
    const QByteArray data("one\r\n\0\x1a\n", 8);
    QVERIFY(writeTextFile(source, data));
    const auto state = std::make_shared<LocalStageState>();
    stageLocalRegularFile(source, stage, state);
    QVERIFY2(state->success, qPrintable(state->error));
    QCOMPARE(fileContents(stage), data);
    QVERIFY(ownerOnly(stage));
    QVERIFY(validLocalFileName(QStringLiteral("中文 文件.txt")));
    QVERIFY(!validLocalFileName(QStringLiteral("../escape")));
#ifdef Q_OS_WIN
    QVERIFY(!validLocalFileName(QStringLiteral("..\\escape")));
    QVERIFY(!validLocalFileName(QStringLiteral("file:stream")));
    QVERIFY(!validLocalFileName(QStringLiteral("con.txt")));
    QVERIFY(!validLocalFileName(QStringLiteral("file. ")));
#endif
}

void TestSftpClient::localStageDoesNotDeleteExistingTarget()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("source.txt"));
    const QString target = dir.filePath(QStringLiteral("existing-stage.txt"));
    {
        QFile file(source);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("source-content");
    }
    {
        QFile file(target);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("pre-existing-content");
    }

    auto state = std::make_shared<LocalStageState>();
    stageLocalRegularFile(source, target, state);
    QVERIFY(!state->success);
    QVERIFY(!state->owned.load());
    QCOMPARE(state->phase.load(), static_cast<int>(LocalStagePhase::Failed));
    QCOMPARE(fileContents(target), QByteArray("pre-existing-content"));
}

void TestSftpClient::localStageCancelledDoesNotCreateTarget()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("source.txt"));
    const QString target = dir.filePath(QStringLiteral("new-stage.txt"));
    {
        QFile file(source);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("source-content");
    }

    auto state = std::make_shared<LocalStageState>();
    state->phase.store(static_cast<int>(LocalStagePhase::Cancelled));
    stageLocalRegularFile(source, target, state);
    QVERIFY(!state->success);
    QVERIFY(!state->owned.load());
    QCOMPARE(state->phase.load(), static_cast<int>(LocalStagePhase::Cancelled));
    QVERIFY(!QFileInfo::exists(target));
}

void TestSftpClient::localTransferCommit()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString target = dir.filePath(QStringLiteral("target.txt"));
    const QString temp = dir.filePath(QStringLiteral("staged.txt"));
    {
        QFile file(target);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("original");
    }
    {
        QFile file(temp);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("replacement");
    }
    const QString nextTemp = transferTempPath(target);
    QCOMPARE(QFileInfo(nextTemp).absolutePath(), QFileInfo(target).absolutePath());
    QVERIFY(nextTemp != target);

    QString error;
    QVERIFY(!commitLocalTransferFile(temp, target, false, &error));
    {
        QFile file(target);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("original"));
    }
    QVERIFY(QFileInfo::exists(temp));
    QVERIFY(QFile::setPermissions(target, QFileDevice::ReadOwner | QFileDevice::WriteOwner));
    QVERIFY2(commitLocalTransferFile(temp, target, true, &error), qPrintable(error));
    {
        QFile file(target);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("replacement"));
    }
    QVERIFY(!QFileInfo::exists(temp));
#ifdef Q_OS_UNIX
    QCOMPARE(QFileInfo(target).permissions(),
             QFileDevice::ReadOwner | QFileDevice::WriteOwner
                 | QFileDevice::ReadUser | QFileDevice::WriteUser);
#endif

    const QString newTarget = dir.filePath(QStringLiteral("new-target.txt"));
    const QString newTemp = dir.filePath(QStringLiteral("new-staged.txt"));
    {
        QFile file(newTemp);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("new");
    }
    QVERIFY2(commitLocalTransferFile(newTemp, newTarget, false, &error), qPrintable(error));
    {
        QFile file(target);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("replacement"));
    }
    QVERIFY(!QFileInfo::exists(newTemp));
    QVERIFY(!commitLocalTransferFile(dir.filePath(QStringLiteral("missing")), target, true, &error));

    const QString overwriteNewTarget = dir.filePath(QStringLiteral("overwrite-new.txt"));
    const QString overwriteNewTemp = dir.filePath(QStringLiteral("overwrite-new-staged.txt"));
    {
        QFile file(overwriteNewTemp);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("overwrite-new");
    }
    QVERIFY2(commitLocalTransferFile(overwriteNewTemp, overwriteNewTarget, true, &error),
             qPrintable(error));
    QCOMPARE(fileContents(overwriteNewTarget), QByteArray("overwrite-new"));
    QVERIFY(!QFileInfo::exists(overwriteNewTemp));
}

void TestSftpClient::localCommitRejectsNonRegularTargets()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString temp = dir.filePath(QStringLiteral("staged.txt"));
    {
        QFile file(temp);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("replacement");
    }

    auto expectRejected = [&](const QString &target, const QString &kind) {
        QString error;
        QVERIFY2(!commitLocalTransferFile(temp, target, true, &error),
                 qPrintable(kind));
        QVERIFY2(error.contains(QStringLiteral("不是普通文件")), qPrintable(error));
        QVERIFY(QFileInfo::exists(temp));
    };

#ifdef Q_OS_UNIX
    const QString realTarget = dir.filePath(QStringLiteral("real.txt"));
    {
        QFile file(realTarget);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("real-original");
    }
    const QString symlinkTarget = dir.filePath(QStringLiteral("target-link"));
    QVERIFY(QFile::link(realTarget, symlinkTarget));
    expectRejected(symlinkTarget, QStringLiteral("普通文件符号链接"));
    QVERIFY(QFileInfo(symlinkTarget).isSymLink());
    QCOMPARE(fileContents(realTarget), QByteArray("real-original"));
    QVERIFY(QFile::remove(symlinkTarget));

    const QString danglingTarget = dir.filePath(QStringLiteral("dangling-link"));
    QVERIFY(QFile::link(dir.filePath(QStringLiteral("missing-target")), danglingTarget));
    expectRejected(danglingTarget, QStringLiteral("失效符号链接"));
    QVERIFY(QFileInfo(danglingTarget).isSymLink());
    QVERIFY(!QFileInfo::exists(danglingTarget));
    QVERIFY(QFile::remove(danglingTarget));

    const QString fifoTarget = dir.filePath(QStringLiteral("target.fifo"));
    QCOMPARE(::mkfifo(QFile::encodeName(fifoTarget).constData(), 0600), 0);
    expectRejected(fifoTarget, QStringLiteral("FIFO"));
    struct stat fifoStat;
    QCOMPARE(::lstat(QFile::encodeName(fifoTarget).constData(), &fifoStat), 0);
    QVERIFY(S_ISFIFO(fifoStat.st_mode));
    QVERIFY(QFile::remove(fifoTarget));
#endif

    const QString directoryTarget = dir.filePath(QStringLiteral("target-dir"));
    QVERIFY(QDir().mkpath(directoryTarget));
    expectRejected(directoryTarget, QStringLiteral("目录"));
    QVERIFY(QFileInfo(directoryTarget).isDir());
    QVERIFY(QDir().rmdir(directoryTarget));
}

#ifdef Q_OS_UNIX
void TestSftpClient::systemCancelDownloadDuringStart()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString markerPath = dir.filePath(QStringLiteral("start-marker"));
    const QString programPath = dir.filePath(QStringLiteral("fake-sftp-download-start"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
while IFS= read -r command; do
    case "$command" in
        pwd)
            echo 'Remote working directory: /home/user'
            ;;
        get*)
            path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"[^"]*" "([^"]*)"$/\1/')
            printf 'partial' > "$path"
            printf 'get-ran\n' >> '@MARKER@'
            sleep 30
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

    const QString target = dir.filePath(QStringLiteral("target.txt"));
    {
        QFile file(target);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("original");
    }

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = programPath;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE(ready.count(), 1);

    client->downloadFile(QStringLiteral("/remote/file"), target, 8, true);
    client->stop();
    QTest::qWait(300);
    QVERIFY(!QFileInfo::exists(markerPath));
    QVERIFY(!hasTransferTempFiles(dir.path()));
    QCOMPARE(fileContents(target), QByteArray("original"));
}

void TestSftpClient::systemCancelDownloadOnFinalProgress()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString programPath = dir.filePath(QStringLiteral("fake-sftp-download-complete"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    program.write(R"SCRIPT(#!/bin/sh
while IFS= read -r command; do
    case "$command" in
        pwd)
            echo 'Remote working directory: /home/user'
            ;;
        get*)
            path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"[^"]*" "([^"]*)"$/\1/')
            printf 'downloaded' > "$path"
            ;;
        *)
            ;;
    esac
done
)SCRIPT");
    program.close();
    QVERIFY(program.setPermissions(QFile::ReadOwner | QFile::ExeOwner));

    const QString target = dir.filePath(QStringLiteral("target.txt"));
    {
        QFile file(target);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("original");
    }

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = programPath;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy transfer(client.get(), &SftpClient::transferFinished);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE(ready.count(), 1);

    bool cancelRequested = false;
    QObject::connect(client.get(), &SftpClient::transferProgress, client.get(),
                     [&](const QString &, const QString &, qint64 done, qint64 total) {
                         if (!cancelRequested && total > 0 && done == total) {
                             cancelRequested = true;
                             client->stop();
                         }
                     });
    client->downloadFile(QStringLiteral("/remote/file"), target, 10, true);
    QTRY_VERIFY_WITH_TIMEOUT(cancelRequested, 10000);
    QCOMPARE(transfer.count(), 0);
    QCOMPARE(fileContents(target), QByteArray("original"));
    QVERIFY(!hasTransferTempFiles(dir.path()));
}

void TestSftpClient::systemDownloadRejectsSymlinkTarget()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString programPath = dir.filePath(QStringLiteral("fake-sftp-download-link"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    program.write(R"SCRIPT(#!/bin/sh
while IFS= read -r command; do
    case "$command" in
        pwd)
            echo 'Remote working directory: /home/user'
            ;;
        get*)
            path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"[^"]*" "([^"]*)"$/\1/')
            printf 'downloaded' > "$path"
            ;;
        *)
            ;;
    esac
done
)SCRIPT");
    program.close();
    QVERIFY(program.setPermissions(QFile::ReadOwner | QFile::ExeOwner));

    const QString realTarget = dir.filePath(QStringLiteral("real-target.txt"));
    {
        QFile file(realTarget);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("original");
    }
    const QString linkTarget = dir.filePath(QStringLiteral("link-target.txt"));
    QVERIFY(QFile::link(realTarget, linkTarget));

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = programPath;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy transfer(client.get(), &SftpClient::transferFinished);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE(ready.count(), 1);

    client->downloadFile(QStringLiteral("/remote/file"), linkTarget, 10, true);
    QTRY_COMPARE_WITH_TIMEOUT(transfer.count(), 1, 10000);
    QVERIFY(!transfer.at(0).at(0).toBool());
    QVERIFY(transfer.at(0).at(3).toString().contains(QStringLiteral("不是普通文件")));
    QVERIFY(QFileInfo(linkTarget).isSymLink());
    QCOMPARE(fileContents(realTarget), QByteArray("original"));
    QVERIFY(!hasTransferTempFiles(dir.path()));
}

void TestSftpClient::systemEnqueueDuringProgressKeepsCurrentJob()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString programPath = dir.filePath(QStringLiteral("fake-sftp-download-queue"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    program.write(R"SCRIPT(#!/bin/sh
while IFS= read -r command; do
    case "$command" in
        pwd)
            echo 'Remote working directory: /home/user'
            ;;
        get*)
            path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"[^"]*" "([^"]*)"$/\1/')
            printf 'downloaded' > "$path"
            ;;
        *)
            ;;
    esac
done
)SCRIPT");
    program.close();
    QVERIFY(program.setPermissions(QFile::ReadOwner | QFile::ExeOwner));

    const QString firstTarget = dir.filePath(QStringLiteral("first.txt"));
    const QString secondTarget = dir.filePath(QStringLiteral("second.txt"));
    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = programPath;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy transfer(client.get(), &SftpClient::transferFinished);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE(ready.count(), 1);

    bool secondQueued = false;
    QObject::connect(client.get(), &SftpClient::transferProgress, client.get(),
                     [&](const QString &, const QString &, qint64 done, qint64 total) {
                         if (!secondQueued && total > 0 && done == total) {
                             secondQueued = true;
                             client->downloadFile(QStringLiteral("/remote/second"),
                                                  secondTarget, 10, false);
                         }
                     });
    client->downloadFile(QStringLiteral("/remote/first"), firstTarget, 10, false);
    QTRY_COMPARE_WITH_TIMEOUT(transfer.count(), 2, 10000);
    QVERIFY(transfer.at(0).at(0).toBool());
    QVERIFY(transfer.at(1).at(0).toBool());
    QCOMPARE(fileContents(firstTarget), QByteArray("downloaded"));
    QCOMPARE(fileContents(secondTarget), QByteArray("downloaded"));
}

void TestSftpClient::systemCancelTransfersKeepsConnection()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString programPath = dir.filePath(QStringLiteral("fake-sftp-cancel"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    program.write(R"SCRIPT(#!/bin/sh
read -r command
case "$command" in
    pwd) echo 'Remote working directory: /home/user' ;;
    get*)
        path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"[^"]*" "([^"]*)"$/\1/')
        sleep 2
        printf 'downloaded' > "$path"
        ;;
    ls\ -la*)
        cat <<'LIST'
-rw-r--r--    1 user  staff    10 Dec 15 21:56 /home/user/after-cancel.txt
LIST
        ;;
    *) exit 1 ;;
esac
)SCRIPT");
    program.close();
    QVERIFY(program.setPermissions(QFile::ReadOwner | QFile::ExeOwner));

    const QString firstTarget = dir.filePath(QStringLiteral("first.txt"));
    const QString secondTarget = dir.filePath(QStringLiteral("second.txt"));
    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = programPath;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy transfer(client.get(), &SftpClient::transferFinished);
    QSignalSpy listed(client.get(), &SftpClient::directoryListed);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE(ready.count(), 1);

    client->downloadFile(QStringLiteral("/remote/first"), firstTarget, 10, false);
    client->downloadFile(QStringLiteral("/remote/second"), secondTarget, 10, false);
    client->cancelTransfers();
    QTRY_COMPARE_WITH_TIMEOUT(transfer.count(), 2, 10000);
    for (const QList<QVariant> &result : transfer) {
        QVERIFY(!result.at(0).toBool());
        QVERIFY2(result.at(3).toString().contains(QStringLiteral("传输已取消")),
                 qPrintable(result.at(3).toString()));
    }
    QVERIFY(!QFileInfo::exists(firstTarget));
    QVERIFY(!QFileInfo::exists(secondTarget));

    client->listDirectory(QStringLiteral("/home/user"));
    QTRY_COMPARE_WITH_TIMEOUT(listed.count(), 1, 10000);
    QVERIFY2(listed.at(0).at(2).toString().isEmpty(),
             qPrintable(listed.at(0).at(2).toString()));
    const auto entries = listed.at(0).at(1).value<SftpEntryList>();
    QVERIFY(std::any_of(entries.cbegin(), entries.cend(), [](const SftpEntry &entry) {
        return entry.name == QStringLiteral("after-cancel.txt");
    }));
}

void TestSftpClient::systemCompletedDownloadDoesNotDeleteReusedTempPath()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString markerPath = dir.filePath(QStringLiteral("completed-marker"));
    const QString programPath = dir.filePath(QStringLiteral("fake-sftp-download-completed"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
while IFS= read -r command; do
    case "$command" in
        pwd)
            echo 'Remote working directory: /home/user'
            ;;
        get*)
            path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"[^"]*" "([^"]*)"$/\1/')
            printf 'downloaded' > "$path"
            printf '%s\n' "$path" >> '@MARKER@'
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

    const QString target = dir.filePath(QStringLiteral("target.txt"));
    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = programPath;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QSignalSpy transfer(client.get(), &SftpClient::transferFinished);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE(ready.count(), 1);
    client->downloadFile(QStringLiteral("/remote/file"), target, 10, false);
    QTRY_COMPARE_WITH_TIMEOUT(transfer.count(), 1, 10000);
    QVERIFY(transfer.at(0).at(0).toBool());
    QCOMPARE(fileContents(target), QByteArray("downloaded"));

    const QString oldTemp = QString::fromUtf8(fileContents(markerPath)).trimmed();
    QVERIFY(!oldTemp.isEmpty());
    QVERIFY(!QFileInfo::exists(oldTemp));
    {
        QFile file(oldTemp);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("reused");
    }
    client->stop();
    QCOMPARE(fileContents(oldTemp), QByteArray("reused"));
    QCOMPARE(fileContents(target), QByteArray("downloaded"));
}

void TestSftpClient::systemCancelDownloadAfterPartialWrite()
{
    beginRemoteCleanupShutdown(0);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString markerPath = dir.filePath(QStringLiteral("partial-marker"));
    const QString programPath = dir.filePath(QStringLiteral("fake-sftp-download-partial"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
while IFS= read -r command; do
    case "$command" in
        pwd)
            echo 'Remote working directory: /home/user'
            ;;
        get*)
            path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"[^"]*" "([^"]*)"$/\1/')
            printf 'partial' > "$path"
            printf 'get-started %s\n' "$path" >> '@MARKER@'
            sleep 30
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

    const QString target = dir.filePath(QStringLiteral("target.txt"));
    {
        QFile file(target);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("original");
    }

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = programPath;
    std::unique_ptr<SftpClient> client(SftpClient::create(spec, {}));
    QSignalSpy ready(client.get(), &SftpClient::ready);
    QString error;
    QVERIFY2(client->start(&error), qPrintable(error));
    QTRY_COMPARE(ready.count(), 1);
    client->downloadFile(QStringLiteral("/remote/file"), target, 8, true);
    QTRY_VERIFY_WITH_TIMEOUT(fileContents(markerPath).contains("get-started"), 10000);

    const QString markerText = QString::fromUtf8(fileContents(markerPath));
    const int lineEnd = markerText.indexOf(QLatin1Char('\n'));
    const QString prefix = QStringLiteral("get-started ");
    QVERIFY(lineEnd > prefix.size());
    const QString tempLocal = markerText.mid(prefix.size(), lineEnd - prefix.size());
    QVERIFY(!tempLocal.isEmpty());
    QVERIFY(QFileInfo::exists(tempLocal));

    client->stop();
    client.reset();
    QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(tempLocal), 10000);
    QCOMPARE(fileContents(target), QByteArray("original"));
}
#endif

void TestSftpClient::copyJobCopiesFilesAndDirectories()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sourceDir = dir.filePath(QStringLiteral("source"));
    QVERIFY(QDir().mkpath(sourceDir + QStringLiteral("/sub")));
    QVERIFY(QDir().mkpath(sourceDir + QStringLiteral("/empty")));
    QVERIFY(writeTextFile(sourceDir + QStringLiteral("/alpha.txt"), "alpha"));
    QVERIFY(writeTextFile(sourceDir + QStringLiteral("/sub/beta.txt"), "beta"));
#ifdef Q_OS_UNIX
    QVERIFY(QFile::link(QFileInfo(sourceDir + QStringLiteral("/alpha.txt")).absoluteFilePath(),
                        sourceDir + QStringLiteral("/link")));
#endif

    const QString topFile = dir.filePath(QStringLiteral("top.txt"));
    QVERIFY(writeTextFile(topFile, "top"));

    const QString targetDir = dir.filePath(QStringLiteral("copied"));
    const QString targetFile = dir.filePath(QStringLiteral("top-copy.txt"));
    QVector<SftpCopyJob::Source> sources;
    sources.append(SftpCopyJob::Source{sourceDir, targetDir, true, 0});
    sources.append(SftpCopyJob::Source{topFile, targetFile, false, 3});

    FakeSftpClient client;
    SftpCopyJob job(&client, sources);
    connectCopyJob(job, client);
    QSignalSpy finished(&job, &SftpCopyJob::finished);
    job.start();
    QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);

    QVERIFY(finished.at(0).at(0).toBool());
#ifdef Q_OS_UNIX
    QVERIFY(finished.at(0).at(1).toString().contains(QStringLiteral("跳过 1")));
    QCOMPARE(finished.at(0).at(2).toInt(), 1);
#endif

    QCOMPARE(fileContents(targetDir + QStringLiteral("/alpha.txt")), QByteArray("alpha"));
    QCOMPARE(fileContents(targetDir + QStringLiteral("/sub/beta.txt")), QByteArray("beta"));
    QVERIFY(QFileInfo(targetDir + QStringLiteral("/empty")).isDir());
    QVERIFY(!QFileInfo::exists(targetDir + QStringLiteral("/link")));
    QCOMPARE(fileContents(targetFile), QByteArray("top"));
}

void TestSftpClient::copyJobReportsUploadFailure()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("source.txt"));
    const QString target = dir.filePath(QStringLiteral("target.txt"));
    QVERIFY(writeTextFile(source, "content"));

    FakeSftpClient client;
    client.failUploadPath = target;
    QVector<SftpCopyJob::Source> sources;
    sources.append(SftpCopyJob::Source{source, target, false, 7});
    SftpCopyJob job(&client, sources);
    connectCopyJob(job, client);
    QSignalSpy finished(&job, &SftpCopyJob::finished);
    job.start();
    QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);

    QVERIFY(!finished.at(0).at(0).toBool());
    QVERIFY(finished.at(0).at(1).toString().contains(QStringLiteral("模拟上传失败")));
    QVERIFY(!QFileInfo::exists(target));
}

void TestSftpClient::copyJobRollsBackUploadFailure()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString emptySourceDir = dir.filePath(QStringLiteral("empty-source"));
    QVERIFY(QDir().mkpath(emptySourceDir));
    const QString sourceA = dir.filePath(QStringLiteral("a-source.txt"));
    const QString sourceB = dir.filePath(QStringLiteral("b-source.txt"));
    QVERIFY(writeTextFile(sourceA, "a"));
    QVERIFY(writeTextFile(sourceB, "b"));

    const QString targetDir = dir.filePath(QStringLiteral("copied"));
    const QString targetA = targetDir + QStringLiteral("/a.txt");
    const QString targetB = targetDir + QStringLiteral("/b.txt");
    FakeSftpClient client;
    client.failUploadPath = targetB;
    QVector<SftpCopyJob::Source> sources;
    sources.append(SftpCopyJob::Source{sourceA, targetA, false, 1});
    sources.append(SftpCopyJob::Source{sourceB, targetB, false, 1});
    sources.append(SftpCopyJob::Source{emptySourceDir, targetDir, true, 0});

    SftpCopyJob job(&client, sources);
    connectCopyJob(job, client);
    QSignalSpy finished(&job, &SftpCopyJob::finished);
    job.start();
    QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);

    QVERIFY(!finished.at(0).at(0).toBool());
    QVERIFY(finished.at(0).at(1).toString().contains(QStringLiteral("模拟上传失败")));
    QVERIFY(!QFileInfo::exists(targetDir));
    QVERIFY(!QFileInfo::exists(targetA));
}

void TestSftpClient::copyJobRollsBackMkdirFailure()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sourceDir = dir.filePath(QStringLiteral("source"));
    QVERIFY(QDir().mkpath(sourceDir + QStringLiteral("/sub")));
    const QString targetDir = dir.filePath(QStringLiteral("copied"));

    FakeSftpClient client;
    client.failDirectoryPath = targetDir + QStringLiteral("/sub");
    QVector<SftpCopyJob::Source> sources;
    sources.append(SftpCopyJob::Source{sourceDir, targetDir, true, 0});

    SftpCopyJob job(&client, sources);
    connectCopyJob(job, client);
    QSignalSpy finished(&job, &SftpCopyJob::finished);
    job.start();
    QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);

    QVERIFY(!finished.at(0).at(0).toBool());
    QVERIFY(finished.at(0).at(1).toString().contains(QStringLiteral("模拟创建目录失败")));
    QVERIFY(!QFileInfo::exists(targetDir));
}

void TestSftpClient::copyJobReportsCleanupFailure()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString emptySourceDir = dir.filePath(QStringLiteral("empty-source"));
    QVERIFY(QDir().mkpath(emptySourceDir));
    const QString sourceA = dir.filePath(QStringLiteral("a-source.txt"));
    const QString sourceB = dir.filePath(QStringLiteral("b-source.txt"));
    QVERIFY(writeTextFile(sourceA, "a"));
    QVERIFY(writeTextFile(sourceB, "b"));

    const QString targetDir = dir.filePath(QStringLiteral("copied"));
    FakeSftpClient client;
    client.failUploadPath = targetDir + QStringLiteral("/b.txt");
    client.failRemovals = true;
    QVector<SftpCopyJob::Source> sources;
    sources.append(SftpCopyJob::Source{sourceA, targetDir + QStringLiteral("/a.txt"), false, 1});
    sources.append(SftpCopyJob::Source{sourceB, targetDir + QStringLiteral("/b.txt"), false, 1});
    sources.append(SftpCopyJob::Source{emptySourceDir, targetDir, true, 0});

    SftpCopyJob job(&client, sources);
    connectCopyJob(job, client);
    QSignalSpy finished(&job, &SftpCopyJob::finished);
    job.start();
    QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);

    QVERIFY(!finished.at(0).at(0).toBool());
    const QString message = finished.at(0).at(1).toString();
    QVERIFY(message.contains(QStringLiteral("模拟上传失败")));
    QVERIFY(message.contains(QStringLiteral("未能自动清理")));
    QVERIFY(QFileInfo::exists(targetDir));
}

void TestSftpClient::copyJobCancelRollsBackUploads()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sourceA = dir.filePath(QStringLiteral("a-source.txt"));
    const QString sourceB = dir.filePath(QStringLiteral("b-source.txt"));
    QVERIFY(writeTextFile(sourceA, "a"));
    QVERIFY(writeTextFile(sourceB, "b"));
    const QString targetA = dir.filePath(QStringLiteral("a-target.txt"));
    const QString targetB = dir.filePath(QStringLiteral("b-target.txt"));

    CancelableCopySftpClient client;
    QVector<SftpCopyJob::Source> sources;
    sources.append(SftpCopyJob::Source{sourceA, targetA, false, 1});
    sources.append(SftpCopyJob::Source{sourceB, targetB, false, 1});
    SftpCopyJob job(&client, sources);
    connectCopyJob(job, client);
    QSignalSpy canceled(&job, &SftpCopyJob::canceled);
    QSignalSpy finished(&job, &SftpCopyJob::finished);
    bool cancelTriggered = false;
    QObject::connect(&client, &SftpClient::transferFinished,
                     [&](bool success, const QString &, const QString &remotePath,
                         const QString &) {
                         if (!cancelTriggered && success && remotePath == targetA) {
                             cancelTriggered = true;
                             job.cancel();
                         }
                     });
    job.start();
    QTRY_COMPARE_WITH_TIMEOUT(canceled.count(), 1, 5000);
    QVERIFY(cancelTriggered);
    QCOMPARE(finished.count(), 0);
    QVERIFY(!QFileInfo::exists(targetA));
    QVERIFY(!QFileInfo::exists(targetB));
}

void TestSftpClient::copyJobCancelDuringScan()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sourceDir = dir.filePath(QStringLiteral("source"));
    QVERIFY(QDir().mkpath(sourceDir));
    QVERIFY(writeTextFile(sourceDir + QStringLiteral("/alpha.txt"), "alpha"));
    const QString targetDir = dir.filePath(QStringLiteral("copied"));

    FakeSftpClient client;
    QVector<SftpCopyJob::Source> sources;
    sources.append(SftpCopyJob::Source{sourceDir, targetDir, true, 0});
    SftpCopyJob job(&client, sources);
    connectCopyJob(job, client);
    QSignalSpy canceled(&job, &SftpCopyJob::canceled);
    QSignalSpy finished(&job, &SftpCopyJob::finished);
    job.start();
    job.cancel();
    QTRY_COMPARE_WITH_TIMEOUT(canceled.count(), 1, 5000);
    QCOMPARE(finished.count(), 0);
    QVERIFY(!QFileInfo::exists(targetDir));
    QVERIFY(canceled.at(0).at(0).toString().contains(QStringLiteral("已取消复制")));
}

void TestSftpClient::copyNameUsesSuffixes()
{
    QSet<QString> used;
    QCOMPARE(SftpCopyJob::availableCopyName(QStringLiteral("report.tar.gz"), false, &used),
             QStringLiteral("report.tar.gz"));
    QCOMPARE(SftpCopyJob::availableCopyName(QStringLiteral("report.tar.gz"), false, &used),
             QStringLiteral("report.tar (副本).gz"));
    QCOMPARE(SftpCopyJob::availableCopyName(QStringLiteral("report.tar.gz"), false, &used),
             QStringLiteral("report.tar (副本 2).gz"));
    QCOMPARE(SftpCopyJob::availableCopyName(QStringLiteral("folder.name"), true, &used),
             QStringLiteral("folder.name"));
    QCOMPARE(SftpCopyJob::availableCopyName(QStringLiteral("folder.name"), true, &used),
             QStringLiteral("folder.name (副本)"));
    QCOMPARE(SftpCopyJob::availableCopyName(QStringLiteral(".bashrc"), false, &used),
             QStringLiteral(".bashrc"));
    QCOMPARE(SftpCopyJob::availableCopyName(QStringLiteral(".bashrc"), false, &used),
             QStringLiteral(".bashrc (副本)"));
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (app.arguments().contains(QStringLiteral("--listing-fixture")))
        return listingFixture();
    TestSftpClient tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "test_sftpclient.moc"
