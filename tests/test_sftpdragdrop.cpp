#include "ui/Pane.h"
#include "ui/SftpPanel.h"
#include "ui/TerminalView.h"
#include "core/SftpClient.h"

#include <QCoreApplication>
#include <QApplication>
#include <QDialog>
#include <QDir>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QMimeData>
#include <QPushButton>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTimer>
#include <QTreeView>
#include <QUrl>
#include <QtTest>

using namespace zerminal;

namespace {

// setDropAction() only changes the accepted action. The proposed action
// must stay independent so we can exercise a move proposed by the source.
template <typename Event>
class TestDragEvent : public Event {
public:
    using Event::Event;
    void setProposedActionForTest(Qt::DropAction action)
    {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        this->m_defaultAction = action;
#else
        this->default_action = action;
#endif
    }
};

using TestDragEnterEvent = TestDragEvent<QDragEnterEvent>;
using TestDragMoveEvent = TestDragEvent<QDragMoveEvent>;
using TestDropEvent = TestDragEvent<QDropEvent>;

QByteArray fileContents(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QByteArray();
    return file.readAll();
}

bool writeFileContents(const QString &path, const QByteArray &contents)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    return file.write(contents) == contents.size();
}

QString writeFakeSftp(const QString &path, const QString &home)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return QString();
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
while IFS= read -r command; do
    case "$command" in
        pwd)
            echo 'Remote working directory: @HOME@'
            ;;
        ls*)
            ;;
        mkdir*)
            path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)".*/\1/')
            mkdir -p "$path" || exit 1
            ;;
        put\ -p*)
            first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
            second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
            cp "$first" "$second" || exit 1
            ;;
        chmod*)
            ;;
        ln*)
            first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
            second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
            ln "$first" "$second" || exit 1
            ;;
        rm*)
            path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)"$/\1/')
            rm -f "$path"
            ;;
        *)
            ;;
    esac
done
)SCRIPT");
    script.replace(QStringLiteral("@HOME@"), home);
    file.write(script.toUtf8());
    file.close();
    if (!QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                      | QFileDevice::ExeOwner)) {
        return QString();
    }
    return path;
}

QString writeListingFakeSftp(const QString &path, const QString &home)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return QString();
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
while IFS= read -r command; do
    case "$command" in
        pwd)
            echo 'Remote working directory: @HOME@'
            ;;
        ls\ -la\ *)
            path=${command#ls -la }
            path=${path#\"}
            path=${path%\"}
            /bin/ls -la "$path" || exit 1
            ;;
        put\ -p*)
            printf '%s\n' "$command" >> "$(dirname "$0")/put.log"
            first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
            second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
            cp "$first" "$second" || exit 1
            ;;
        chmod*)
            ;;
        ln*)
            first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
            second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
            ln "$first" "$second" || exit 1
            ;;
        rm*)
            path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)"$/\1/')
            rm -f "$path"
            ;;
        *)
            ;;
    esac
done
)SCRIPT");
    script.replace(QStringLiteral("@HOME@"), home);
    file.write(script.toUtf8());
    file.close();
    if (!QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                      | QFileDevice::ExeOwner)) {
        return QString();
    }
    return path;
}

void armDialogClose(QTimer &timer, QString *text, int *closedCount)
{
    timer.setInterval(10);
    QObject::connect(&timer, &QTimer::timeout, &timer,
                     [&timer, text, closedCount]() {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog)
            return;
        if (text) {
            QStringList labels;
            for (QLabel *label : dialog->findChildren<QLabel *>())
                labels.append(label->text());
            *text = labels.join(QLatin1Char('\n'));
        }
        for (QPushButton *button : dialog->findChildren<QPushButton *>()) {
            if (button->text() == QStringLiteral("关闭")) {
                if (closedCount)
                    ++*closedCount;
                button->click();
                return;
            }
        }
    });
    timer.start();
}

bool sendDropAfterAcceptedEnter(QWidget *target, const QStringList &files,
                                Qt::DropActions enterActions, Qt::DropAction enterProposed,
                                Qt::DropActions dropActions, Qt::DropAction dropProposed,
                                Qt::DropAction *enterResult = nullptr,
                                Qt::DropAction *dropResult = nullptr,
                                bool peonyPayload = false)
{
    QList<QUrl> urls;
    for (const QString &file : files)
        urls.append(QUrl::fromLocalFile(file));
    QMimeData mime;
    mime.setUrls(urls);
    if (peonyPayload) {
        QStringList encoded;
        for (const QUrl &url : urls)
            encoded.append(url.toString(QUrl::FullyEncoded));
        mime.setData(QStringLiteral("peony-qt/encoded-uris"),
                     encoded.join(QLatin1Char(' ')).toUtf8());
    }
    TestDragEnterEvent enter(QPoint(10, 10), enterActions, &mime,
                             Qt::LeftButton, Qt::NoModifier);
    enter.setProposedActionForTest(enterProposed);
    QCoreApplication::sendEvent(target, &enter);
    if (enterResult)
        *enterResult = enter.dropAction();
    if (!enter.isAccepted() || enter.proposedAction() != enterProposed)
        return false;
    TestDropEvent drop(QPointF(10, 10), dropActions, &mime,
                       Qt::LeftButton, Qt::NoModifier);
    drop.setProposedActionForTest(dropProposed);
    QCoreApplication::sendEvent(target, &drop);
    if (dropResult)
        *dropResult = drop.dropAction();
    return drop.isAccepted() && drop.proposedAction() == dropProposed;
}

bool sendDrop(QWidget *target, const QStringList &files,
              Qt::DropActions possibleActions = Qt::CopyAction,
              Qt::DropAction proposedAction = Qt::CopyAction,
              Qt::DropAction *resultingAction = nullptr)
{
    return sendDropAfterAcceptedEnter(target, files, possibleActions, proposedAction,
                                      possibleActions, proposedAction,
                                      nullptr, resultingAction);
}

bool sendDragMove(QWidget *target, const QStringList &files,
                  Qt::DropActions possibleActions, Qt::DropAction proposedAction,
                  Qt::DropAction *resultingAction = nullptr)
{
    QList<QUrl> urls;
    for (const QString &file : files)
        urls.append(QUrl::fromLocalFile(file));
    QMimeData mime;
    mime.setUrls(urls);
    TestDragEnterEvent enter(QPoint(10, 10), Qt::CopyAction | Qt::MoveAction, &mime,
                             Qt::LeftButton, Qt::NoModifier);
    enter.setProposedActionForTest(Qt::MoveAction);
    QCoreApplication::sendEvent(target, &enter);
    if (!enter.isAccepted() || enter.proposedAction() != Qt::MoveAction
        || enter.dropAction() != Qt::CopyAction) {
        return false;
    }
    TestDragMoveEvent move(QPoint(10, 10), possibleActions, &mime,
                           Qt::LeftButton, Qt::NoModifier);
    move.setProposedActionForTest(proposedAction);
    QCoreApplication::sendEvent(target, &move);
    if (resultingAction)
        *resultingAction = move.dropAction();
    return move.isAccepted() && move.proposedAction() == proposedAction;
}

SshProfile testProfile()
{
    SshProfile profile;
    profile.id = QStringLiteral("drag-target");
    profile.name = QStringLiteral("拖拽上传");
    profile.host = QStringLiteral("localhost");
    profile.user = QStringLiteral("user");
    profile.backend = SshBackend::OpenSsh;
    return profile;
}

} // namespace

class TestSftpDragDrop : public QObject {
    Q_OBJECT

private slots:
    void terminalDropOnlyForSsh();
    void sftpPanelDropUploadsToCurrentDirectory();
    void sftpPanelDropUploadsDirectory();
    void paneDropUploadsToTerminalDirectory();
    void paneDropUploadsDirectoryToTerminalDirectory();
    void sftpPanelUploadsDirectoryRecursively();
    void pendingUploadShowsWaitingForConnection();
    void paneDropToMissingDirectoryFailsBatch();
};

void TestSftpDragDrop::terminalDropOnlyForSsh()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("source.txt"));
    {
        QFile file(source);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("drop-content");
    }
    TerminalView view;
    QSignalSpy dropped(&view, &TerminalView::localFilesDropped);
    QVERIFY(!sendDrop(&view, {source}));
    QCOMPARE(dropped.count(), 0);

    LaunchSpec launch;
    launch.isLocal = false;
    launch.hasSshSnapshot = true;
    launch.sshProfile = testProfile();
    view.showDisconnected(launch, QStringLiteral("test"));
    QVERIFY(!sendDragMove(&view, {source}, Qt::MoveAction, Qt::MoveAction));
    QVERIFY(QFileInfo::exists(source));
    Qt::DropAction moveAction = Qt::IgnoreAction;
    QVERIFY(sendDragMove(&view, {source}, Qt::CopyAction | Qt::MoveAction,
                         Qt::MoveAction, &moveAction));
    QCOMPARE(moveAction, Qt::CopyAction);
    Qt::DropAction resultingAction = Qt::IgnoreAction;
    QVERIFY(sendDrop(&view, {source}, Qt::CopyAction | Qt::MoveAction,
                     Qt::MoveAction, &resultingAction));
    QCOMPARE(resultingAction, Qt::CopyAction);
    QTRY_COMPARE(dropped.count(), 1);
    QCOMPARE(dropped.at(0).at(0).toStringList(), QStringList{source});
    QVERIFY(!sendDrop(&view, {source}, Qt::MoveAction, Qt::MoveAction));
    QCOMPARE(dropped.count(), 1);
    Qt::DropAction enterResult = Qt::IgnoreAction;
    QVERIFY(!sendDropAfterAcceptedEnter(
        &view, {source}, Qt::CopyAction | Qt::MoveAction, Qt::MoveAction,
        Qt::MoveAction, Qt::MoveAction, &enterResult));
    QCOMPARE(enterResult, Qt::CopyAction);
    QCOMPARE(dropped.count(), 1);
    QVERIFY(QFileInfo::exists(source));
}

void TestSftpDragDrop::sftpPanelDropUploadsToCurrentDirectory()
{
#ifdef Q_OS_WIN
    QSKIP("Requires a /bin/sh fixture");
#endif
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("source.txt"));
    {
        QFile file(source);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("drop-content");
    }
    const QString remoteDir = dir.filePath(QStringLiteral("remote"));
    QVERIFY(QDir().mkpath(remoteDir));
    const QString programPath =
        writeFakeSftp(dir.filePath(QStringLiteral("fake-sftp")), dir.path());
    QVERIFY(!programPath.isEmpty());

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile = testProfile();
    spec.sftpProgram = programPath;
    spec.initialDirectory = remoteDir;
    SftpPanel panel(spec, {});
    panel.show();

    SftpClient *client = panel.findChild<SftpClient *>();
    QVERIFY(client);
    QSignalSpy ready(client, &SftpClient::ready);
    QSignalSpy listed(client, &SftpClient::directoryListed);
    QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 10000);
    QTRY_VERIFY_WITH_TIMEOUT(listed.count() >= 1, 10000);
    QTreeView *tree = panel.findChild<QTreeView *>();
    QVERIFY(tree);
    const QString target = QDir(remoteDir).filePath(QStringLiteral("source.txt"));
    QVERIFY(!sendDragMove(tree->viewport(), {source}, Qt::MoveAction, Qt::MoveAction));
    Qt::DropAction moveAction = Qt::IgnoreAction;
    QVERIFY(sendDragMove(tree->viewport(), {source}, Qt::CopyAction | Qt::MoveAction,
                         Qt::MoveAction, &moveAction));
    QCOMPARE(moveAction, Qt::CopyAction);
    QVERIFY(!sendDrop(tree->viewport(), {source}, Qt::MoveAction, Qt::MoveAction));
    Qt::DropAction dropEnterResult = Qt::IgnoreAction;
    QVERIFY(!sendDropAfterAcceptedEnter(
        tree->viewport(), {source}, Qt::CopyAction | Qt::MoveAction, Qt::MoveAction,
        Qt::MoveAction, Qt::MoveAction, &dropEnterResult));
    QCOMPARE(dropEnterResult, Qt::CopyAction);
    QVERIFY(!QFileInfo::exists(target));
    Qt::DropAction panelAction = Qt::IgnoreAction;
    QVERIFY(sendDrop(tree->viewport(), {source}, Qt::CopyAction | Qt::MoveAction,
                     Qt::MoveAction, &panelAction));
    QCOMPARE(panelAction, Qt::CopyAction);

    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(target), 15000);
    QCOMPARE(fileContents(target), QByteArray("drop-content"));
    panel.shutdown();
    QTest::qWait(100);
}

void TestSftpDragDrop::sftpPanelDropUploadsDirectory()
{
#ifdef Q_OS_WIN
    QSKIP("Requires a /bin/sh fixture");
#endif
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sourceDir = dir.filePath(QStringLiteral("drop-folder"));
    QVERIFY(QDir().mkpath(sourceDir + QStringLiteral("/sub")));
    {
        QFile file(sourceDir + QStringLiteral("/a.txt"));
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("folder-a");
    }
    {
        QFile file(sourceDir + QStringLiteral("/sub/b.txt"));
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("folder-b");
    }
    const QString sourceLink = sourceDir + QStringLiteral("/link");
    QVERIFY(QFile::link(QFileInfo(sourceDir + QStringLiteral("/a.txt")).absoluteFilePath(),
                        sourceLink));
    const QString extraFile = dir.filePath(QStringLiteral("extra.txt"));
    {
        QFile file(extraFile);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("extra-file");
    }

    const QString remoteDir = dir.filePath(QStringLiteral("remote"));
    QVERIFY(QDir().mkpath(remoteDir));
    const QString programPath =
        writeFakeSftp(dir.filePath(QStringLiteral("fake-sftp")), dir.path());
    QVERIFY(!programPath.isEmpty());

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile = testProfile();
    spec.sftpProgram = programPath;
    spec.initialDirectory = remoteDir;
    SftpPanel panel(spec, {});
    panel.show();

    SftpClient *client = panel.findChild<SftpClient *>();
    QVERIFY(client);
    QSignalSpy ready(client, &SftpClient::ready);
    QSignalSpy listed(client, &SftpClient::directoryListed);
    QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 10000);
    QTRY_VERIFY_WITH_TIMEOUT(listed.count() >= 1, 10000);
    QTreeView *tree = panel.findChild<QTreeView *>();
    QVERIFY(tree);

    Qt::DropAction peonyDrop = Qt::IgnoreAction;
    QVERIFY(sendDropAfterAcceptedEnter(
        tree->viewport(), {sourceDir + QStringLiteral("/"), extraFile},
        Qt::MoveAction, Qt::MoveAction, Qt::MoveAction, Qt::MoveAction,
        nullptr, &peonyDrop, true));
    QCOMPARE(peonyDrop, Qt::MoveAction);
    const QString targetRoot = QDir(remoteDir).filePath(QStringLiteral("drop-folder"));
    const QString targetExtra = QDir(remoteDir).filePath(QStringLiteral("extra.txt"));
    QTRY_VERIFY_WITH_TIMEOUT(
        QFileInfo::exists(targetRoot + QStringLiteral("/a.txt")), 15000);
    QTRY_VERIFY_WITH_TIMEOUT(
        QFileInfo::exists(targetRoot + QStringLiteral("/sub/b.txt")), 15000);
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(targetExtra), 15000);
    QCOMPARE(fileContents(targetRoot + QStringLiteral("/a.txt")), QByteArray("folder-a"));
    QCOMPARE(fileContents(targetRoot + QStringLiteral("/sub/b.txt")),
             QByteArray("folder-b"));
    QCOMPARE(fileContents(targetExtra), QByteArray("extra-file"));
    QVERIFY(!QFileInfo::exists(targetRoot + QStringLiteral("/link")));
    panel.shutdown();
    QTest::qWait(100);
}

void TestSftpDragDrop::paneDropUploadsToTerminalDirectory()
{
#ifdef Q_OS_WIN
    QSKIP("Requires a /bin/sh fixture");
#endif
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("source.txt"));
    {
        QFile file(source);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("drop-content");
    }
    const QString homeDir = dir.filePath(QStringLiteral("home"));
    QVERIFY(QDir().mkpath(homeDir));
    const QString remoteDir = QDir(homeDir).filePath(QStringLiteral("project"));
    QVERIFY(QDir().mkpath(remoteDir));
    const QString binDir = dir.filePath(QStringLiteral("bin"));
    QVERIFY(QDir().mkpath(binDir));
    const QString sftpPath =
        writeFakeSftp(QDir(binDir).filePath(QStringLiteral("sftp")), homeDir);
    QVERIFY(!sftpPath.isEmpty());

    const QByteArray oldPath = qgetenv("PATH");
    const auto restorePath = qScopeGuard([oldPath]() { qputenv("PATH", oldPath); });
    qputenv("PATH", binDir.toUtf8() + ':' + oldPath);

    Pane pane(SessionRequest::ssh(QStringLiteral("drag-target")));
    LaunchSpec launch;
    launch.isLocal = false;
    launch.hasSshSnapshot = true;
    launch.sshProfile = testProfile();
    pane.showDisconnected(launch, QStringLiteral("test"));

    const QByteArray osc = QByteArrayLiteral("\x1b]1337;CurrentDir=~/project\x07");
    QVERIFY(QMetaObject::invokeMethod(pane.view(), "onBackendData",
                                      Q_ARG(QByteArray, osc)));
    QCOMPARE(pane.view()->currentDirectory(), QStringLiteral("~/project"));
    QVERIFY(sendDrop(pane.view(), {source}));

    const QString target = QDir(remoteDir).filePath(QStringLiteral("source.txt"));
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(target), 15000);
    QCOMPARE(fileContents(target), QByteArray("drop-content"));
    pane.shutdownSftpPanel();
    QTest::qWait(100);
}

void TestSftpDragDrop::paneDropUploadsDirectoryToTerminalDirectory()
{
#ifdef Q_OS_WIN
    QSKIP("Requires a /bin/sh fixture");
#endif
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sourceDir = dir.filePath(QStringLiteral("terminal-folder"));
    QVERIFY(QDir().mkpath(sourceDir + QStringLiteral("/nested")));
    {
        QFile file(sourceDir + QStringLiteral("/x.txt"));
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("terminal-folder-x");
    }
    {
        QFile file(sourceDir + QStringLiteral("/nested/y.txt"));
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("terminal-folder-y");
    }

    const QString homeDir = dir.filePath(QStringLiteral("home"));
    QVERIFY(QDir().mkpath(homeDir));
    const QString remoteDir = QDir(homeDir).filePath(QStringLiteral("project"));
    QVERIFY(QDir().mkpath(remoteDir));
    const QString binDir = dir.filePath(QStringLiteral("bin"));
    QVERIFY(QDir().mkpath(binDir));
    const QString sftpPath =
        writeFakeSftp(QDir(binDir).filePath(QStringLiteral("sftp")), homeDir);
    QVERIFY(!sftpPath.isEmpty());

    const QByteArray oldPath = qgetenv("PATH");
    const auto restorePath = qScopeGuard([oldPath]() { qputenv("PATH", oldPath); });
    qputenv("PATH", binDir.toUtf8() + ':' + oldPath);

    Pane pane(SessionRequest::ssh(QStringLiteral("drag-target")));
    LaunchSpec launch;
    launch.isLocal = false;
    launch.hasSshSnapshot = true;
    launch.sshProfile = testProfile();
    pane.showDisconnected(launch, QStringLiteral("test"));

    const QByteArray osc = QByteArrayLiteral("\x1b]1337;CurrentDir=~/project\x07");
    QVERIFY(QMetaObject::invokeMethod(pane.view(), "onBackendData",
                                      Q_ARG(QByteArray, osc)));
    QCOMPARE(pane.view()->currentDirectory(), QStringLiteral("~/project"));
    Qt::DropAction peonyDrop = Qt::IgnoreAction;
    QVERIFY(sendDropAfterAcceptedEnter(
        pane.view(), {sourceDir + QStringLiteral("/")},
        Qt::MoveAction, Qt::MoveAction, Qt::MoveAction, Qt::MoveAction,
        nullptr, &peonyDrop, true));
    QCOMPARE(peonyDrop, Qt::MoveAction);

    const QString targetRoot =
        QDir(remoteDir).filePath(QStringLiteral("terminal-folder"));
    QTRY_VERIFY_WITH_TIMEOUT(
        QFileInfo::exists(targetRoot + QStringLiteral("/x.txt")), 15000);
    QTRY_VERIFY_WITH_TIMEOUT(
        QFileInfo::exists(targetRoot + QStringLiteral("/nested/y.txt")), 15000);
    QCOMPARE(fileContents(targetRoot + QStringLiteral("/x.txt")),
             QByteArray("terminal-folder-x"));
    QCOMPARE(fileContents(targetRoot + QStringLiteral("/nested/y.txt")),
             QByteArray("terminal-folder-y"));
    pane.shutdownSftpPanel();
    QTest::qWait(100);
}

void TestSftpDragDrop::sftpPanelUploadsDirectoryRecursively()
{
#ifdef Q_OS_WIN
    QSKIP("Requires a /bin/sh fixture");
#endif
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString remoteDir = dir.filePath(QStringLiteral("remote"));
    const QString binDir = dir.filePath(QStringLiteral("bin"));
    QVERIFY(QDir().mkpath(remoteDir));
    QVERIFY(QDir().mkpath(binDir));
    const QString sftpPath =
        writeFakeSftp(QDir(binDir).filePath(QStringLiteral("sftp")), remoteDir);
    QVERIFY(!sftpPath.isEmpty());

    const QString localRoot = dir.filePath(QStringLiteral("upload-source"));
    QVERIFY(QDir().mkpath(localRoot + QStringLiteral("/sub")));
    {
        QFile file(localRoot + QStringLiteral("/a.txt"));
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("dir-a");
    }
    {
        QFile file(localRoot + QStringLiteral("/sub/b.txt"));
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("dir-b");
    }
    const QString localLink = localRoot + QStringLiteral("/link");
    QVERIFY(QFile::link(QFileInfo(localRoot + QStringLiteral("/a.txt")).absoluteFilePath(),
                        localLink));
    QVERIFY(QFileInfo(localLink).isSymLink());

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile = testProfile();
    spec.sftpProgram = sftpPath;
    spec.initialDirectory = remoteDir;
    SftpPanel panel(spec, {});
    panel.show();
    SftpClient *client = panel.findChild<SftpClient *>();
    QVERIFY(client);
    QSignalSpy ready(client, &SftpClient::ready);
    QSignalSpy listed(client, &SftpClient::directoryListed);
    QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 10000);
    QTRY_VERIFY_WITH_TIMEOUT(listed.count() >= 1, 10000);
    QWidget *uploadDirButton =
        panel.findChild<QWidget *>(QStringLiteral("sftpUploadDirButton"));
    QVERIFY(uploadDirButton);
    QCOMPARE(uploadDirButton->accessibleName(), QStringLiteral("上传目录"));

    panel.uploadLocalDirectoryTo(localRoot + QStringLiteral("/"), remoteDir);
    const QString targetRoot = QDir(remoteDir).filePath(QStringLiteral("upload-source"));
    QTRY_VERIFY_WITH_TIMEOUT(
        QFileInfo::exists(targetRoot + QStringLiteral("/a.txt")), 15000);
    QTRY_VERIFY_WITH_TIMEOUT(
        QFileInfo::exists(targetRoot + QStringLiteral("/sub/b.txt")), 15000);
    QCOMPARE(fileContents(targetRoot + QStringLiteral("/a.txt")), QByteArray("dir-a"));
    QCOMPARE(fileContents(targetRoot + QStringLiteral("/sub/b.txt")), QByteArray("dir-b"));
    QVERIFY(!QFileInfo::exists(targetRoot + QStringLiteral("/link")));
    panel.shutdown();
    QTest::qWait(100);
}

void TestSftpDragDrop::pendingUploadShowsWaitingForConnection()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("source.txt"));
    QVERIFY(writeFileContents(source, "drop-content"));
    const QString remoteDir = dir.filePath(QStringLiteral("remote"));
    QVERIFY(QDir().mkpath(remoteDir));
    const QString programPath =
        writeFakeSftp(dir.filePath(QStringLiteral("fake-sftp")), dir.path());
    QVERIFY(!programPath.isEmpty());

    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile = testProfile();
    spec.sftpProgram = programPath;
    spec.initialDirectory = remoteDir;
    SftpPanel panel(spec, {});
    panel.uploadLocalFilesToDirectory(QStringList{source}, remoteDir);

    auto *status = panel.findChild<QLabel *>(QStringLiteral("sftpStatus"));
    QVERIFY(status);
    QCOMPARE(status->text(), QStringLiteral("等待 SFTP 连接后上传 1 项…"));
    panel.shutdown();
    QTest::qWait(100);
}

void TestSftpDragDrop::paneDropToMissingDirectoryFailsBatch()
{
#ifdef Q_OS_WIN
    QSKIP("Requires a /bin/sh fixture");
#endif
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("source.txt"));
    QVERIFY(writeFileContents(source, "drop-content"));
    const QString homeDir = dir.filePath(QStringLiteral("home"));
    QVERIFY(QDir().mkpath(homeDir));
    const QString binDir = dir.filePath(QStringLiteral("bin"));
    QVERIFY(QDir().mkpath(binDir));
    const QString sftpPath =
        writeListingFakeSftp(QDir(binDir).filePath(QStringLiteral("sftp")), homeDir);
    QVERIFY(!sftpPath.isEmpty());

    const QByteArray oldPath = qgetenv("PATH");
    const auto restorePath = qScopeGuard([oldPath]() { qputenv("PATH", oldPath); });
    qputenv("PATH", binDir.toUtf8() + ':' + oldPath);

    Pane pane(SessionRequest::ssh(QStringLiteral("drag-target")));
    LaunchSpec launch;
    launch.isLocal = false;
    launch.hasSshSnapshot = true;
    launch.sshProfile = testProfile();
    pane.showDisconnected(launch, QStringLiteral("test"));
    const QByteArray osc = QByteArrayLiteral("\x1b]1337;CurrentDir=~/missing-project\x07");
    QVERIFY(QMetaObject::invokeMethod(pane.view(), "onBackendData",
                                      Q_ARG(QByteArray, osc)));
    QCOMPARE(pane.view()->currentDirectory(), QStringLiteral("~/missing-project"));

    QString dialogText;
    int dialogCount = 0;
    QTimer dialogTimer;
    armDialogClose(dialogTimer, &dialogText, &dialogCount);
    QVERIFY(sendDrop(pane.view(), {source}));
    QTRY_VERIFY_WITH_TIMEOUT(!dialogText.isEmpty(), 10000);
    QVERIFY2(dialogText.contains(QStringLiteral("无法打开上传目标目录")),
             qPrintable(dialogText));
    QVERIFY2(dialogText.contains(QStringLiteral("missing-project")),
             qPrintable(dialogText));
    QVERIFY2(dialogText.contains(QStringLiteral("不会改投到其它目录")),
             qPrintable(dialogText));
    QTRY_VERIFY_WITH_TIMEOUT(!QApplication::activeModalWidget(), 2000);
    QCOMPARE(dialogCount, 1);
    QVERIFY(!QFileInfo::exists(QDir(homeDir).filePath(QStringLiteral("source.txt"))));
    QVERIFY(!QFileInfo::exists(QDir(binDir).filePath(QStringLiteral("put.log"))));
    pane.shutdownSftpPanel();
    QTest::qWait(100);
}

QTEST_MAIN(TestSftpDragDrop)
#include "test_sftpdragdrop.moc"
