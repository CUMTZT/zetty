#include "core/SftpClient.h"
#include "ui/SftpEditManager.h"

#include <QApplication>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

#include <algorithm>

using namespace zerminal;

static QByteArray fileBytes(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QByteArray();
    return file.readAll();
}

static bool writeBytes(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    return file.write(bytes) == bytes.size();
}

class FakeEditSftpClient : public SftpClient {
public:
    int uploadCount = 0;
    QString lastUploadedRemote;
    bool failStart = false;

    bool start(QString *error) override
    {
        if (failStart) {
            if (error)
                *error = QStringLiteral("模拟编辑连接失败");
            return false;
        }
        QTimer::singleShot(0, this, [this]() {
            emit ready(QStringLiteral("/"));
        });
        return true;
    }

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
                emit directoryListed(path, {}, QStringLiteral("目录不存在"),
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
                entry.mtime = static_cast<quint32>(info.lastModified().toSecsSinceEpoch());
                entry.isDirectory = info.isDir();
                entry.isSymlink = info.isSymLink();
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
            emit symlinkResolved(path, false,
                                 QStringLiteral("不解析符号链接"), requestId);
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
            ++uploadCount;
            lastUploadedRemote = remotePath;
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
            emit transferFinished(true, localPath, remotePath, QString(), requestId);
        });
        return requestId;
    }

    SftpRequestId createDirectory(const QString &) override { return nextRequestId(); }
    SftpRequestId removeFile(const QString &) override { return nextRequestId(); }
    SftpRequestId removeDirectory(const QString &) override { return nextRequestId(); }
    SftpRequestId renamePath(const QString &, const QString &) override
    {
        return nextRequestId();
    }
    SftpRequestId chmodPath(const QString &, quint32) override { return nextRequestId(); }
};

class TestSftpEdit : public QObject {
    Q_OBJECT

private slots:
    void uploadOnSaveAndRefreshBaseline();
    void conflictOverwrite();
    void conflictCancelKeepsRemote();
    void startFailureClearsPendingEdit();
};

void TestSftpEdit::uploadOnSaveAndRefreshBaseline()
{
    QTemporaryDir remoteDir;
    QVERIFY(remoteDir.isValid());
    const QString remotePath = remoteDir.filePath(QStringLiteral("hello.txt"));
    QVERIFY(writeBytes(remotePath, "remote"));
    const QFileInfo baseline(remotePath);
    const quint64 baselineSize = static_cast<quint64>(baseline.size());
    const quint32 baselineMtime =
        static_cast<quint32>(baseline.lastModified().toSecsSinceEpoch());

    FakeEditSftpClient *fake = nullptr;
    const SftpEditManager::ClientFactory factory =
        [&fake](QObject *parent) -> SftpClient * {
            fake = new FakeEditSftpClient;
            fake->setParent(parent);
            return fake;
        };
    QString openedPath;
    const SftpEditManager::OpenHandler opener =
        [&openedPath](const QString &localPath) {
            openedPath = localPath;
            return true;
        };

    SftpEditManager manager(factory, nullptr, opener);
    QStringList statuses;
    QStringList errors;
    QObject::connect(&manager, &SftpEditManager::statusChanged,
                     [&statuses](const QString &status) { statuses.append(status); });
    QObject::connect(&manager, &SftpEditManager::errorOccurred,
                     [&errors](const QString &title, const QString &message) {
                         errors.append(title + QStringLiteral(": ") + message);
                     });

    bool modalSeen = false;
    QTimer modalWatchdog;
    modalWatchdog.setInterval(50);
    QObject::connect(&modalWatchdog, &QTimer::timeout, [&modalSeen]() {
        QWidget *modal = QApplication::activeModalWidget();
        if (!modal)
            return;
        modalSeen = true;
        modal->close();
    });
    modalWatchdog.start();

    manager.editFile(remotePath, baselineSize, baselineMtime);
    QTRY_VERIFY_WITH_TIMEOUT(!openedPath.isEmpty(), 5000);
    QVERIFY(QFileInfo::exists(openedPath));
    QCOMPARE(manager.pendingEditCount(), 0);
    QVERIFY(writeBytes(openedPath, "edited"));
    QTRY_COMPARE_WITH_TIMEOUT(manager.pendingEditCount(), 1, 1000);
    QTRY_COMPARE_WITH_TIMEOUT(fileBytes(remotePath), QByteArray("edited"), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(
        std::any_of(statuses.cbegin(), statuses.cend(), [](const QString &status) {
            return status.contains(QStringLiteral("已保存到远端"));
        }),
        5000);
    QVERIFY(!modalSeen);
    QVERIFY2(errors.isEmpty(), qPrintable(errors.join(QLatin1Char('\n'))));
    QTRY_COMPARE_WITH_TIMEOUT(manager.pendingEditCount(), 0, 5000);

    QVERIFY(writeBytes(openedPath, "edited again"));
    QTRY_COMPARE_WITH_TIMEOUT(fileBytes(remotePath), QByteArray("edited again"), 5000);
    QTRY_COMPARE_WITH_TIMEOUT(manager.pendingEditCount(), 0, 5000);
    QVERIFY(!modalSeen);
    QVERIFY2(errors.isEmpty(), qPrintable(errors.join(QLatin1Char('\n'))));
    QVERIFY(fake);
    QCOMPARE(fake->lastUploadedRemote, remotePath);
    QVERIFY(fake->uploadCount >= 2);
    manager.shutdown();

    modalWatchdog.stop();
}

void TestSftpEdit::conflictOverwrite()
{
    QTemporaryDir remoteDir;
    QVERIFY(remoteDir.isValid());
    const QString remotePath = remoteDir.filePath(QStringLiteral("conflict.txt"));
    QVERIFY(writeBytes(remotePath, "remote"));
    const QFileInfo baseline(remotePath);
    const quint64 baselineSize = static_cast<quint64>(baseline.size());
    const quint32 baselineMtime =
        static_cast<quint32>(baseline.lastModified().toSecsSinceEpoch());

    FakeEditSftpClient *fake = nullptr;
    const SftpEditManager::ClientFactory factory =
        [&fake](QObject *parent) -> SftpClient * {
            fake = new FakeEditSftpClient;
            fake->setParent(parent);
            return fake;
        };
    QString openedPath;
    const SftpEditManager::OpenHandler opener =
        [&openedPath](const QString &localPath) {
            openedPath = localPath;
            return true;
        };

    SftpEditManager manager(factory, nullptr, opener);
    QStringList errors;
    QObject::connect(&manager, &SftpEditManager::errorOccurred,
                     [&errors](const QString &title, const QString &message) {
                         errors.append(title + QStringLiteral(": ") + message);
                     });

    manager.editFile(remotePath, baselineSize, baselineMtime);
    QTRY_VERIFY_WITH_TIMEOUT(!openedPath.isEmpty(), 5000);
    QVERIFY(writeBytes(remotePath, "remote changed externally"));
    const QDateTime changed = QDateTime::currentDateTime().addSecs(10);
    QFile remoteFile(remotePath);
    QVERIFY(remoteFile.open(QIODevice::ReadWrite));
    QVERIFY(remoteFile.setFileTime(changed, QFileDevice::FileModificationTime));
    remoteFile.close();

    bool conflictDialogSeen = false;
    QTimer dialogTimer;
    dialogTimer.setInterval(20);
    QObject::connect(&dialogTimer, &QTimer::timeout, [&conflictDialogSeen]() {
        QWidget *modal = QApplication::activeModalWidget();
        if (!modal)
            return;
        for (QPushButton *button : modal->findChildren<QPushButton *>()) {
            if (button->text() == QStringLiteral("覆盖远端")) {
                conflictDialogSeen = true;
                button->click();
                return;
            }
        }
    });
    dialogTimer.start();

    QVERIFY(writeBytes(openedPath, "local change"));
    QTRY_VERIFY_WITH_TIMEOUT(conflictDialogSeen, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(fileBytes(remotePath), QByteArray("local change"), 5000);
    QVERIFY2(errors.isEmpty(), qPrintable(errors.join(QLatin1Char('\n'))));
    QVERIFY(fake);
    dialogTimer.stop();
    manager.shutdown();
}

void TestSftpEdit::conflictCancelKeepsRemote()
{
    QTemporaryDir remoteDir;
    QVERIFY(remoteDir.isValid());
    const QString remotePath = remoteDir.filePath(QStringLiteral("cancel.txt"));
    QVERIFY(writeBytes(remotePath, "remote"));
    const QFileInfo baseline(remotePath);
    const quint64 baselineSize = static_cast<quint64>(baseline.size());
    const quint32 baselineMtime =
        static_cast<quint32>(baseline.lastModified().toSecsSinceEpoch());

    FakeEditSftpClient *fake = nullptr;
    const SftpEditManager::ClientFactory factory =
        [&fake](QObject *parent) -> SftpClient * {
            fake = new FakeEditSftpClient;
            fake->setParent(parent);
            return fake;
        };
    QString openedPath;
    const SftpEditManager::OpenHandler opener =
        [&openedPath](const QString &localPath) {
            openedPath = localPath;
            return true;
        };

    SftpEditManager manager(factory, nullptr, opener);
    QStringList statuses;
    QStringList errors;
    QObject::connect(&manager, &SftpEditManager::statusChanged,
                     [&statuses](const QString &status) { statuses.append(status); });
    QObject::connect(&manager, &SftpEditManager::errorOccurred,
                     [&errors](const QString &title, const QString &message) {
                         errors.append(title + QStringLiteral(": ") + message);
                     });

    manager.editFile(remotePath, baselineSize, baselineMtime);
    QTRY_VERIFY_WITH_TIMEOUT(!openedPath.isEmpty(), 5000);
    QVERIFY(writeBytes(remotePath, "remote changed externally"));

    bool conflictDialogSeen = false;
    QTimer dialogTimer;
    dialogTimer.setInterval(20);
    QObject::connect(&dialogTimer, &QTimer::timeout, [&conflictDialogSeen]() {
        QWidget *modal = QApplication::activeModalWidget();
        if (!modal)
            return;
        for (QPushButton *button : modal->findChildren<QPushButton *>()) {
            if (button->text() == QStringLiteral("取消")) {
                conflictDialogSeen = true;
                button->click();
                return;
            }
        }
    });
    dialogTimer.start();

    QVERIFY(writeBytes(openedPath, "local change"));
    QTRY_VERIFY_WITH_TIMEOUT(conflictDialogSeen, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(
        std::any_of(statuses.cbegin(), statuses.cend(), [](const QString &status) {
            return status.contains(QStringLiteral("已取消上传修改"));
        }),
        5000);
    QCOMPARE(manager.pendingEditCount(), 1);
    QCOMPARE(fileBytes(remotePath), QByteArray("remote changed externally"));
    QVERIFY(fake);
    QCOMPARE(fake->uploadCount, 0);
    QVERIFY2(errors.isEmpty(), qPrintable(errors.join(QLatin1Char('\n'))));
    dialogTimer.stop();
    manager.shutdown();
}

void TestSftpEdit::startFailureClearsPendingEdit()
{
    FakeEditSftpClient *fake = nullptr;
    const SftpEditManager::ClientFactory factory =
        [&fake](QObject *parent) -> SftpClient * {
            fake = new FakeEditSftpClient;
            fake->failStart = true;
            fake->setParent(parent);
            return fake;
        };
    SftpEditManager manager(factory, nullptr, {});
    QStringList errors;
    QObject::connect(&manager, &SftpEditManager::errorOccurred,
                     [&errors](const QString &title, const QString &message) {
                         errors.append(title + QStringLiteral(": ") + message);
                     });
    manager.editFile(QStringLiteral("/remote/file.txt"), 3, 1);
    QTRY_VERIFY_WITH_TIMEOUT(!errors.isEmpty(), 5000);
    QCOMPARE(manager.pendingEditCount(), 0);
    QVERIFY(errors.first().contains(QStringLiteral("模拟编辑连接失败")));
    manager.shutdown();
}

QTEST_MAIN(TestSftpEdit)
#include "test_sftpedit.moc"
