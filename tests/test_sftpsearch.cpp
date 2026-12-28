#include "core/SftpClient.h"
#include "core/SftpEntryModel.h"
#include "ui/IconButton.h"
#include "ui/SftpPanel.h"
#include "ui/SftpTransferQueueModel.h"

#include <QAbstractItemModel>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDialog>
#include <QFile>
#include <QFileInfo>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QPushButton>
#include <QScrollBar>
#include <QTemporaryDir>
#include <QTimer>
#include <QTreeView>
#include <QtTest>

#include <memory>

using namespace zerminal;

class TestSftpSearch : public QObject {
    Q_OBJECT

private slots:
    void regexRecursiveSearch();
    void plainNonRecursiveSearch();
    void largeSearchResultsPaged();
    void plainRecursiveSearch();
    void globWildcardSearch();
    void renameSelectedFile();
    void newDirectoryInlineEdit();
    void newFileInlineCreate();
    void refreshPreservesSelectionAndScroll();
    void largeDirectoryLoadsCompletely();
    void largeDirectorySelectAllAndRefresh();
    void keyboardSelectAllAndDelete();
    void pathEntryNavigates();
    void moveViaPathEntry();
    void downloadDirectoryRecursively();
    void deleteDirectorySymlinkWithUnlink();
    void deleteSelectedItems();
    void recursiveDeleteNonEmptyDirectory();
    void copyAndPasteDirectory();
    void copyAndPasteIntoDifferentDirectory();
    void searchStopsAtResultLimit();
    void searchStopsAtDirectoryLimit();
    void searchStopsAtEntryLimit();
    void searchSkipsSymlinkTargetProbes();
    void symlinkDirectoryResolvesOnActivation();
    void panelReconnectsAndPreservesView();
    void manualReconnectRecoversConnection();
    void retryFailedUploadItems();
    void directoryUploadSurvivesMkdirReconnect();
    void retryFailedCopy();
    void retryFailedMove();
    void transferQueuePauseReorder();
    void transferQueueModelDiffSignals();
    void historyNavigation();
    void openTerminalAtCurrentDirectory();
    void bookmarkCurrentDirectory();
    void sortEntries();
    void sortAndFilterPreserveSelection();
    void applySftpPreferences();
    void copyRemotePaths();
    void changePermissions();
    void changePermissionsBatch();
    void changePermissionsBatchPartialFailure();
    void editActionVisibility();
    void cancelCopyJob();
    void cancelFileUploadBatch();
    void largeDirectoryFilterAndSort();
    void inlineRenameUpdatesModelView();
    void batchOperationsUpdateModelView();
};

static QString writeFakeSftp(const QString &dir, const QString &failChmodPath = QString())
{
    const QString path = QDir(dir).filePath(QStringLiteral("fake-sftp"));
    QFile program(path);
    if (!program.open(QIODevice::WriteOnly))
        return QString();
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
read -r command
case "$command" in
    pwd) echo 'Remote working directory: /searchroot' ;;
    rename\ *) echo "$command" >> "$(dirname "$0")/rename.log" ;;
    mkdir\ *) echo "$command" >> "$(dirname "$0")/mkdir.log" ;;
    chmod\ *)
        echo "$command" >> "$(dirname "$0")/chmod.log"
        case "$command" in
            *"@CHMODFAIL@"*) exit 1 ;;
        esac
        ;;
    rm\ *) echo "$command" >> "$(dirname "$0")/delete.log" ;;
    rmdir\ *) echo "$command" >> "$(dirname "$0")/delete.log" ;;
    *searchroot/sub/deep*) cat <<'LIST'
-rw-r--r--    1 user  staff    26 Dec 15 21:56 /searchroot/sub/deep/alpha.md
LIST
        ;;
    *searchroot/sub*) cat <<'LIST'
drwxr-xr-x    2 user  staff    64 Dec 15 21:56 /searchroot/sub/deep
-rw-r--r--    1 user  staff    26 Dec 15 21:56 /searchroot/sub/alpha.log
-rw-r--r--    1 user  staff    26 Dec 15 21:56 /searchroot/sub/gamma.txt
-rw-r--r--    1 user  staff    26 Dec 15 21:56 /searchroot/sub/tool.py
LIST
        ;;
    *searchroot/.hidden-dir*) cat <<'LIST'
-rw-r--r--    1 user  staff    26 Dec 15 21:56 /searchroot/.hidden-dir/secret.txt
LIST
        ;;
    *searchroot*) cat <<'LIST'
drwxr-xr-x    2 user  staff    64 Dec 15 21:56 /searchroot/sub
drwxr-xr-x    2 user  staff    64 Dec 15 21:56 /searchroot/.hidden-dir
-rw-r--r--    1 user  staff    26 Dec 15 21:56 /searchroot/alpha.txt
-rw-r--r--    1 user  staff    26 Dec 15 21:56 /searchroot/.hidden.txt
-rw-r--r--    1 user  staff    26 Dec 15 21:56 /searchroot/beta.log
-rw-r--r--    1 user  staff    26 Dec 15 21:56 /searchroot/script.py
lrwxr-xr-x    1 user  staff    12 Dec 15 21:57 /searchroot/loop -> /searchroot
LIST
        ;;
    *) exit 1 ;;
esac
)SCRIPT");
    script.replace(QStringLiteral("@CHMODFAIL@"),
                   failChmodPath.isEmpty()
                       ? QStringLiteral("__zerminal_no_chmod_failure__")
                       : failChmodPath);
    program.write(script.toUtf8());
    program.close();
    if (!program.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner))
        return QString();
    return path;
}

static QString writeDownloadFakeSftp(const QString &dir)
{
    const QString mirror = QDir(dir).filePath(QStringLiteral("fake-files/downloadroot"));
    QDir().mkpath(mirror + QStringLiteral("/sub"));
    {
        QFile file(mirror + QStringLiteral("/a.txt"));
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return QString();
        file.write("download-a");
    }
    {
        QFile file(mirror + QStringLiteral("/sub/b.txt"));
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return QString();
        file.write("download-b");
    }

    const QString path = QDir(dir).filePath(QStringLiteral("fake-sftp-download"));
    QFile program(path);
    if (!program.open(QIODevice::WriteOnly))
        return QString();
    program.write(R"SCRIPT(#!/bin/sh
read -r command
case "$command" in
    pwd) echo 'Remote working directory: /downloadroot' ;;
    get\ *)
        src=$(printf '%s\n' "$command" | sed -E 's/^get "([^"]*)" "([^"]*)"$/\1/')
        dst=$(printf '%s\n' "$command" | sed -E 's/^get "([^"]*)" "([^"]*)"$/\2/')
        cp "$(dirname "$0")/fake-files$src" "$dst" || exit 1
        ;;
    ls\ -la*downloadroot/link*)
        echo 'lrwxrwxrwx    1 user  staff    10 Dec 15 21:56 /downloadroot/link -> /downloadroot/a.txt'
        ;;
    ls\ -la*downloadroot/sub*)
        cat <<'LIST'
-rw-r--r--    1 user  staff    10 Dec 15 21:56 /downloadroot/sub/b.txt
LIST
        ;;
    ls\ -la*downloadroot*)
        cat <<'LIST'
drwxr-xr-x    2 user  staff    64 Dec 15 21:56 /downloadroot/sub
-rw-r--r--    1 user  staff    10 Dec 15 21:56 /downloadroot/a.txt
lrwxrwxrwx    1 user  staff    10 Dec 15 21:56 /downloadroot/link -> /downloadroot/a.txt
LIST
        ;;
    *) exit 1 ;;
esac
)SCRIPT");
    program.close();
    if (!program.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner))
        return QString();
    return path;
}

static QString writeCopyFakeSftp(const QString &dir, const QString &remoteRoot,
                                 const QString &getFailMarker = QString())
{
    const QString path = QDir(dir).filePath(QStringLiteral("fake-sftp-copy"));
    QFile program(path);
    if (!program.open(QIODevice::WriteOnly))
        return QString();
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
export LC_ALL=C
while IFS= read -r command; do
    case "$command" in
        pwd)
            echo "Remote working directory: @REMOTE@"
            ;;
        ls\ -la\ *)
            path=${command#ls -la }
            path=${path#\"}
            path=${path%\"}
            /bin/ls -la "$path"
            ;;
        mkdir\ *)
            path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)".*/\1/')
            mkdir -p "$path" || exit 1
            ;;
        put\ -p\ *)
            first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
            second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
            cp "$first" "$second" || exit 1
            ;;
        get\ *)
            first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
            second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
            if [ -n '@GETFAIL@' ] && [ ! -f '@GETFAIL@' ]; then
                touch '@GETFAIL@'
                echo 'Permission denied' >&2
                exit 1
            fi
            cp "$first" "$second" || exit 1
            ;;
        chmod\ *)
            mode=$(printf '%s\n' "$command" | awk '{print $2}')
            path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)"$/\1/')
            chmod "$mode" "$path" || exit 1
            ;;
        ln\ *)
            first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
            second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
            ln "$first" "$second" || exit 1
            ;;
        rename\ *)
            first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
            second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
            mv "$first" "$second" || exit 1
            ;;
        rm\ *)
            path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)"$/\1/')
            rm -f "$path"
            ;;
        *)
            ;;
    esac
done
)SCRIPT");
    script.replace(QStringLiteral("@REMOTE@"), remoteRoot);
    script.replace(QStringLiteral("@GETFAIL@"), getFailMarker);
    program.write(script.toUtf8());
    program.close();
    if (!program.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                    | QFileDevice::ExeOwner)) {
        return QString();
    }
    return path;
}

static QString writeMoveRetryFakeSftp(const QString &dir, const QString &remoteRoot,
                                      const QString &renameFailMarker)
{
    const QString path = QDir(dir).filePath(QStringLiteral("fake-sftp-move-retry"));
    QFile program(path);
    if (!program.open(QIODevice::WriteOnly))
        return QString();
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
export LC_ALL=C
while IFS= read -r command; do
    case "$command" in
        pwd)
            echo "Remote working directory: @REMOTE@"
            ;;
        ls\ -la\ *)
            path=${command#ls -la }
            path=${path#\"}
            path=${path%\"}
            /bin/ls -la "$path"
            ;;
        rename\ *)
            first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
            second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
            if [ ! -f '@RENAMEFAIL@' ]; then
                touch '@RENAMEFAIL@'
                echo 'Permission denied' >&2
                exit 1
            fi
            mv "$first" "$second" || exit 1
            ;;
        *)
            exit 1
            ;;
    esac
done
)SCRIPT");
    script.replace(QStringLiteral("@REMOTE@"), remoteRoot);
    script.replace(QStringLiteral("@RENAMEFAIL@"), renameFailMarker);
    program.write(script.toUtf8());
    program.close();
    if (!program.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                    | QFileDevice::ExeOwner)) {
        return QString();
    }
    return path;
}

static QString writeSlowCopyFakeSftp(const QString &dir, const QString &remoteRoot)
{
    const QString path = QDir(dir).filePath(QStringLiteral("fake-sftp-slow-copy"));
    QFile program(path);
    if (!program.open(QIODevice::WriteOnly))
        return QString();
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
export LC_ALL=C
read -r command
case "$command" in
    pwd)
        echo "Remote working directory: @REMOTE@"
        ;;
    ls\ -la\ *)
        path=${command#ls -la }
        path=${path#\"}
        path=${path%\"}
        /bin/ls -la "$path"
        ;;
    get\ *)
        first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
        second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
        sleep 5
        cp "$first" "$second" || exit 1
        ;;
    *)
        exit 1
        ;;
esac
)SCRIPT");
    script.replace(QStringLiteral("@REMOTE@"), remoteRoot);
    program.write(script.toUtf8());
    program.close();
    if (!program.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                    | QFileDevice::ExeOwner)) {
        return QString();
    }
    return path;
}

static QString writeProbeFakeSftp(const QString &dir)
{
    const QString path = QDir(dir).filePath(QStringLiteral("fake-sftp-probe"));
    QFile program(path);
    if (!program.open(QIODevice::WriteOnly))
        return QString();
    program.write(R"SCRIPT(#!/bin/sh
read -r command
case "$command" in
    pwd)
        echo 'Remote working directory: /proberoot'
        ;;
    ls\ -la\ *)
        echo "$command" >> "$(dirname "$0")/ls.log"
        case "$command" in
            *"/proberoot/link"*)
                cat <<'LIST'
drwxr-xr-x    2 user  staff    64 Dec 15 21:00 /proberoot/link/subdir
-rw-r--r--    1 user  staff     5 Dec 15 21:00 /proberoot/link/file.txt
LIST
                ;;
            *"/proberoot"*)
                cat <<'LIST'
-rw-r--r--    1 user  staff    10 Dec 15 21:00 /proberoot/alpha.txt
lrwxrwxrwx    1 user  staff    15 Dec 15 21:00 /proberoot/link -> /proberoot/target
LIST
                ;;
            *)
                exit 1
                ;;
        esac
        ;;
    *)
        exit 1
        ;;
esac
)SCRIPT");
    program.close();
    if (!program.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                    | QFileDevice::ExeOwner)) {
        return QString();
    }
    return path;
}

static QString writeManyFakeSftp(const QString &dir, int count = 80)
{
    const QString path = QDir(dir).filePath(QStringLiteral("fake-sftp-many"));
    QFile program(path);
    if (!program.open(QIODevice::WriteOnly))
        return QString();
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
read -r command
case "$command" in
    pwd)
        echo 'Remote working directory: /manyroot'
        ;;
    ls\ -la\ *)
        i=0
        while [ "$i" -lt @COUNT@ ]; do
            name=$(printf 'entry-%03d.txt' "$i")
            printf '%s\n' "-rw-r--r--    1 user  staff    10 Dec 15 21:00 /manyroot/$name"
            i=$((i + 1))
        done
        ;;
    *)
        exit 1
        ;;
esac
)SCRIPT");
    script.replace(QStringLiteral("@COUNT@"), QString::number(count));
    program.write(script.toUtf8());
    program.close();
    if (!program.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                    | QFileDevice::ExeOwner)) {
        return QString();
    }
    return path;
}

static QString writeSlowPutFakeSftp(const QString &dir, const QString &remoteRoot)
{
    const QString path = QDir(dir).filePath(QStringLiteral("fake-sftp-slow-put"));
    QFile program(path);
    if (!program.open(QIODevice::WriteOnly))
        return QString();
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
export LC_ALL=C
read -r command
case "$command" in
    pwd)
        echo "Remote working directory: @REMOTE@"
        ;;
    ls\ -la\ *)
        path=${command#ls -la }
        path=${path#\"}
        path=${path%\"}
        /bin/ls -la "$path"
        ;;
    put\ -p\ *)
        printf '%s\n' "$command" >> "$(dirname "$0")/put.log"
        touch "$(dirname "$0")/put-started"
        sleep 5
        first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
        second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
        cp "$first" "$second" || exit 1
        ;;
    rm\ *)
        path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)"$/\1/')
        rm -f "$path"
        ;;
    *)
        exit 1
        ;;
esac
)SCRIPT");
    script.replace(QStringLiteral("@REMOTE@"), remoteRoot);
    program.write(script.toUtf8());
    program.close();
    if (!program.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                    | QFileDevice::ExeOwner)) {
        return QString();
    }
    return path;
}

static QString writeRetryUploadFakeSftp(const QString &dir, const QString &remoteRoot,
                                        const QString &allowMarker,
                                        const QString &mkdirFailMarker = QString())
{
    const QString path = QDir(dir).filePath(QStringLiteral("fake-sftp-retry-upload"));
    QFile program(path);
    if (!program.open(QIODevice::WriteOnly))
        return QString();
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
export LC_ALL=C
allow='@ALLOW@'
mkdirfail='@MKFAIL@'
while IFS= read -r command; do
case "$command" in
    pwd)
        echo "Remote working directory: @REMOTE@"
        ;;
    ls\ -la\ *)
        path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)"$/\1/')
        /bin/ls -la "$path"
        ;;
    put\ -p*)
        first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
        second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
        if [ ! -f "$allow" ] && grep -q '^FAIL$' "$first"; then
            echo 'Permission denied' >&2
            exit 1
        fi
        mkdir -p "$(dirname "$second")"
        cp "$first" "$second" || exit 1
        ;;
    chmod\ *)
        ;;
    ln\ *|rename\ *)
        first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
        second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
        cp "$first" "$second" || exit 1
        rm -f "$first"
        ;;
    rm\ *)
        path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)"$/\1/')
        rm -f "$path"
        ;;
    mkdir\ *)
        path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)"$/\1/')
        mkdir -p "$path"
        if [ -n "$mkdirfail" ] && [ ! -f "$mkdirfail" ]; then
            touch "$mkdirfail"
            echo 'Connection closed' >&2
            exit 255
        fi
        ;;
    *)
        exit 1
        ;;
esac
done
)SCRIPT");
    script.replace(QStringLiteral("@REMOTE@"), remoteRoot);
    script.replace(QStringLiteral("@ALLOW@"), allowMarker);
    script.replace(QStringLiteral("@MKFAIL@"), mkdirFailMarker);
    program.write(script.toUtf8());
    program.close();
    if (!program.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                    | QFileDevice::ExeOwner)) {
        return QString();
    }
    return path;
}

static QString writeQueuedUploadFakeSftp(const QString &dir, const QString &remoteRoot,
                                         const QString &releaseMarker,
                                         const QString &commitLog)
{
    const QString path = QDir(dir).filePath(QStringLiteral("fake-sftp-queue"));
    QFile program(path);
    if (!program.open(QIODevice::WriteOnly))
        return QString();
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
export LC_ALL=C
release='@RELEASE@'
commitlog='@COMMITLOG@'
putlog="$(dirname "$0")/queue-put.log"
while IFS= read -r command; do
    case "$command" in
        pwd)
            echo "Remote working directory: @REMOTE@"
            ;;
        ls\ -la\ *)
            path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)"$/\1/')
            /bin/ls -la "$path"
            ;;
        put\ -p*)
            first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
            second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
            printf '%s\n' "$command" >> "$putlog"
            while [ ! -f "$release" ]; do sleep 0.05; done
            mkdir -p "$(dirname "$second")"
            cp "$first" "$second" || exit 1
            ;;
        chmod\ *)
            ;;
        ln\ *|rename\ *)
            first=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\1/')
            second=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)" "([^"]*)"$/\2/')
            printf '%s\n' "$second" >> "$commitlog"
            cp "$first" "$second" || exit 1
            rm -f "$first"
            ;;
        rm\ *)
            path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)"$/\1/')
            rm -f "$path"
            ;;
        mkdir\ *)
            path=$(printf '%s\n' "$command" | sed -E 's/^[^"]*"([^"]*)"$/\1/')
            mkdir -p "$path"
            ;;
        *)
            exit 1
            ;;
    esac
done
)SCRIPT");
    script.replace(QStringLiteral("@REMOTE@"), remoteRoot);
    script.replace(QStringLiteral("@RELEASE@"), releaseMarker);
    script.replace(QStringLiteral("@COMMITLOG@"), commitLog);
    program.write(script.toUtf8());
    program.close();
    if (!program.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                    | QFileDevice::ExeOwner)) {
        return QString();
    }
    return path;
}

static QString writeSortFakeSftp(const QString &dir)
{
    const QString path = QDir(dir).filePath(QStringLiteral("fake-sftp-sort"));
    QFile program(path);
    if (!program.open(QIODevice::WriteOnly))
        return QString();
    program.write(R"SCRIPT(#!/bin/sh
read -r command
case "$command" in
    pwd) echo 'Remote working directory: /sortroot' ;;
    *sortroot*)
        cat <<'LIST'
drwxr-xr-x    2 user  staff    64 Dec 15 20:00 /sortroot/dir
-rw-r--r--    1 user  staff    10 Dec 15 21:00 /sortroot/a.txt
-rw-r--r--    1 user  staff    30 Dec 15 19:00 /sortroot/b.txt
-rw-r--r--    1 user  staff    20 Dec 15 22:00 /sortroot/c.txt
LIST
        ;;
    *) exit 1 ;;
esac
)SCRIPT");
    program.close();
    if (!program.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                    | QFileDevice::ExeOwner)) {
        return QString();
    }
    return path;
}

static bool writeTestFile(const QString &path, const QByteArray &contents)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    return file.write(contents) == contents.size();
}

static QByteArray fileContents(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QByteArray();
    return file.readAll();
}

static SftpLaunchSpec makeLaunchSpec(const QString &program)
{
    SftpLaunchSpec spec;
    spec.useSystemSftp = true;
    spec.profile.host = QStringLiteral("localhost");
    spec.sftpProgram = program;
    return spec;
}

static int treeRowCount(const QTreeView *tree);
static QString treeRowText(const QTreeView *tree, int row);

static QStringList resultNames(SftpPanel &panel)
{
    auto *tree = panel.findChild<QTreeView *>(QStringLiteral("sftpList"));
    QStringList names;
    if (!tree)
        return names;
    for (int i = 0; i < treeRowCount(tree); ++i)
        names.append(treeRowText(tree, i));
    return names;
}

static QStringList visibleEntryNames(SftpPanel &panel)
{
    QStringList names = resultNames(panel);
    names.removeAll(QStringLiteral("上一级"));
    return names;
}

static IconButton *advancedSearchButton(SftpPanel &panel)
{
    for (IconButton *button : panel.findChildren<IconButton *>()) {
        if (button->accessibleName() == QStringLiteral("高级搜索"))
            return button;
    }
    return nullptr;
}

static IconButton *historyButton(SftpPanel &panel, const QString &name)
{
    for (IconButton *button : panel.findChildren<IconButton *>()) {
        if (button->accessibleName() == name)
            return button;
    }
    return nullptr;
}

static IconButton *openTerminalButton(SftpPanel &panel)
{
    return panel.findChild<IconButton *>(QStringLiteral("sftpOpenTerminalButton"));
}

static bool triggerBookmarkMenu(SftpPanel &panel, const QString &label,
                                const QString &path = QString())
{
    auto *button = panel.findChild<IconButton *>(QStringLiteral("sftpBookmarkButton"));
    if (!button)
        return false;
    bool triggered = false;
    QTimer::singleShot(0, button, [&]() {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu)
            return;
        for (QAction *action : menu->actions()) {
            const bool match = path.isEmpty()
                ? action->text() == label
                : action->data().toString() == path;
            if (!match)
                continue;
            if (action->isEnabled()) {
                triggered = true;
                action->trigger();
            }
            break;
        }
        menu->close();
    });
    button->click();
    if (!triggered)
        triggered = QTest::qWaitFor([&triggered]() { return triggered; }, 2000);
    return triggered;
}

static bool triggerFailedTransferMenu(SftpPanel &panel, const QString &actionPrefix,
                                      QStringList *labels = nullptr)
{
    auto *button =
        panel.findChild<QPushButton *>(QStringLiteral("sftpRetryFailedButton"));
    if (!button)
        return false;
    bool triggered = false;
    QTimer::singleShot(0, button, [&]() {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu)
            return;
        for (QAction *action : menu->actions()) {
            if (labels && !action->isSeparator())
                labels->append(action->text());
            if (!action->text().startsWith(actionPrefix) || !action->isEnabled())
                continue;
            triggered = true;
            action->trigger();
            break;
        }
        menu->close();
    });
    button->click();
    if (!triggered)
        triggered = QTest::qWaitFor([&triggered]() { return triggered; }, 2000);
    return triggered;
}

static bool navigateThroughPathEntry(SftpPanel &panel, const QString &path)
{
    auto *crumbBar = panel.findChild<QWidget *>(QStringLiteral("sftpPath"));
    if (!crumbBar)
        return false;
    QTest::mouseDClick(crumbBar, Qt::LeftButton, Qt::NoModifier,
                       QPoint(crumbBar->width() - 12, crumbBar->height() / 2));
    auto *pathEdit = panel.findChild<QLineEdit *>(QStringLiteral("sftpPathEdit"));
    if (!pathEdit || !pathEdit->isVisible())
        return false;
    pathEdit->setText(path);
    QTest::keyClick(pathEdit, Qt::Key_Return);
    return true;
}

static IconButton *newDirectoryButton(SftpPanel &panel)
{
    for (IconButton *button : panel.findChildren<IconButton *>()) {
        if (button->accessibleName() == QStringLiteral("新建目录"))
            return button;
    }
    return nullptr;
}

static IconButton *newFileButton(SftpPanel &panel)
{
    for (IconButton *button : panel.findChildren<IconButton *>()) {
        if (button->accessibleName() == QStringLiteral("新建文件"))
            return button;
    }
    return nullptr;
}

static QWidget *crumbBarWidget(SftpPanel &panel)
{
    return panel.findChild<QWidget *>(QStringLiteral("sftpPath"));
}

static QPushButton *currentCrumbButton(SftpPanel &panel)
{
    QWidget *bar = crumbBarWidget(panel);
    if (!bar)
        return nullptr;
    for (QPushButton *button : bar->findChildren<QPushButton *>()) {
        if (button->objectName() == QLatin1String("sftpCrumb")
            && button->property("current").toBool()) {
            return button;
        }
    }
    return nullptr;
}

static int treeRowCount(const QTreeView *tree)
{
    return (tree && tree->model()) ? tree->model()->rowCount() : 0;
}

static QString treeRowText(const QTreeView *tree, int row)
{
    return (tree && tree->model() && row >= 0 && row < tree->model()->rowCount())
        ? tree->model()->index(row, 0).data().toString()
        : QString();
}

static QModelIndex treeIndexNamed(const QTreeView *tree, const QString &name)
{
    if (!tree || !tree->model())
        return QModelIndex();
    const QAbstractItemModel *model = tree->model();
    for (int i = 0; i < model->rowCount(); ++i) {
        const QModelIndex index = model->index(i, 0);
        if (index.data().toString() == name)
            return index;
    }
    return QModelIndex();
}

static QModelIndexList treeSelectedRows(const QTreeView *tree)
{
    if (!tree || !tree->selectionModel())
        return QModelIndexList();
    return tree->selectionModel()->selectedRows(0);
}

static bool isTreeIndexSelected(const QTreeView *tree, const QModelIndex &index)
{
    return tree && tree->selectionModel() && index.isValid()
        && tree->selectionModel()->isRowSelected(index.row(), index.parent());
}

static void setTreeIndexSelected(QTreeView *tree, const QModelIndex &index,
                                 bool selected = true)
{
    if (!tree || !tree->selectionModel() || !index.isValid())
        return;
    tree->selectionModel()->select(
        index, (selected ? QItemSelectionModel::Select
                         : QItemSelectionModel::Deselect)
            | QItemSelectionModel::Rows);
}

static void scheduleTreeMenuAction(QTreeView *tree, const QModelIndex &item,
                                   const QString &label, bool *triggered,
                                   bool makeCurrent = true)
{
    QTimer::singleShot(0, tree, [label, triggered]() {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu)
            return;
        for (QAction *action : menu->actions()) {
            if (action->text() != label)
                continue;
            if (action->isEnabled()) {
                *triggered = true;
                // Activating through the menu can destroy it during a modal dialog.
                QTest::mouseClick(menu, Qt::LeftButton, Qt::NoModifier,
                                  menu->actionGeometry(action).center());
            } else {
                menu->close();
            }
            return;
        }
        menu->close();
    });
    if (makeCurrent)
        tree->setCurrentIndex(item);
    const QPoint pos = tree->visualRect(item).center();
    tree->customContextMenuRequested(pos);
}

static void scheduleTreeSubMenuAction(QTreeView *tree, const QModelIndex &item,
                                      const QString &menuLabel, const QString &label,
                                      bool *triggered, bool makeCurrent = true)
{
    QTimer::singleShot(0, tree, [menuLabel, label, triggered]() {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu)
            return;
        QMenu *submenu = nullptr;
        for (QAction *action : menu->actions()) {
            if (action->text() == menuLabel) {
                submenu = action->menu();
                break;
            }
        }
        if (submenu) {
            for (QAction *action : submenu->actions()) {
                if (action->text() != label)
                    continue;
                if (action->isEnabled())
                    *triggered = true;
                action->trigger();
                menu->close();
                return;
            }
        }
        menu->close();
    });
    if (makeCurrent)
        tree->setCurrentIndex(item);
    const QPoint pos = tree->visualRect(item).center();
    tree->customContextMenuRequested(pos);
}

static QStringList treeMenuLabels(QTreeView *tree, const QModelIndex &item)
{
    QStringList labels;
    QTimer::singleShot(0, tree, [&labels]() {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu)
            return;
        for (QAction *action : menu->actions())
            labels.append(action->text());
        menu->close();
    });
    tree->clearSelection();
    setTreeIndexSelected(tree, item, true);
    tree->setCurrentIndex(item);
    const QPoint pos = tree->visualRect(item).center();
    tree->customContextMenuRequested(pos);
    QTest::qWait(50);
    return labels;
}

static bool triggerSortAction(SftpPanel &panel, const QString &label)
{
    auto *tree = panel.findChild<QTreeView *>(QStringLiteral("sftpList"));
    if (!tree)
        return false;
    QModelIndex item;
    for (int i = 0; i < treeRowCount(tree); ++i) {
        const QModelIndex candidate = tree->model()->index(i, 0);
        if (candidate.data().toString() != QStringLiteral("上一级")) {
            item = candidate;
            break;
        }
    }
    if (!item.isValid())
        return false;
    bool triggered = false;
    scheduleTreeSubMenuAction(tree, item, QStringLiteral("排序"), label, &triggered,
                              false);
    if (!QTest::qWaitFor([&triggered]() { return triggered; }, 2000))
        return false;
    return QTest::qWaitFor([tree]() { return tree->isEnabled(); }, 5000);
}

static void armDialogButtonClick(QTimer &timer, const QString &text,
                                 QString *labelText = nullptr)
{
    timer.setInterval(10);
    QObject::connect(&timer, &QTimer::timeout, &timer,
                     [&timer, text, labelText]() {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog)
            return;
        if (labelText) {
            QStringList labels;
            for (QLabel *label : dialog->findChildren<QLabel *>())
                labels.append(label->text());
            *labelText = labels.join(QLatin1Char('\n'));
        }
        for (QPushButton *button : dialog->findChildren<QPushButton *>()) {
            if (button->text() != text)
                continue;
            timer.stop();
            button->click();
            return;
        }
    });
    timer.start();
}

static QPushButton *searchReturnButton(SftpPanel &panel)
{
    for (QPushButton *button : panel.findChildren<QPushButton *>()) {
        if (button->text() == QStringLiteral("返回目录")
            || button->text() == QStringLiteral("停止搜索")) {
            return button;
        }
    }
    return nullptr;
}

static void submitAdvancedSearch(SftpPanel &panel, const QString &pattern,
                                 bool useRegex, bool recursive)
{
    IconButton *searchButton = advancedSearchButton(panel);
    QVERIFY(searchButton);

    bool submitted = false;
    QTimer::singleShot(0, [&]() {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog)
            return;
        auto *edit = dialog->findChild<QLineEdit *>();
        if (!edit) {
            dialog->reject();
            return;
        }
        edit->setText(pattern);
        for (QCheckBox *box : dialog->findChildren<QCheckBox *>()) {
            if (box->text().contains(QStringLiteral("正则")))
                box->setChecked(useRegex);
            else if (box->text().contains(QStringLiteral("递归")))
                box->setChecked(recursive);
        }
        QPushButton *submit = nullptr;
        for (QPushButton *button : dialog->findChildren<QPushButton *>()) {
            if (button->text() == QStringLiteral("搜索")) {
                submit = button;
                break;
            }
        }
        if (!submit) {
            dialog->reject();
            return;
        }
        submit->click();
        submitted = true;
    });

    QTimer guard;
    guard.setSingleShot(true);
    QObject::connect(&guard, &QTimer::timeout, []() {
        if (QWidget *modal = QApplication::activeModalWidget())
            modal->close();
    });
    guard.start(2000);
    searchButton->click();
    guard.stop();
    QVERIFY(submitted);
}

static void waitForSearchResult(SftpPanel &panel)
{
    QPushButton *back = searchReturnButton(panel);
    QVERIFY(back);
    QTRY_VERIFY(back->isVisible() && back->isEnabled()
                && back->text() == QStringLiteral("返回目录"));
}

static QString statusText(SftpPanel &panel)
{
    auto *label = panel.findChild<QLabel *>(QStringLiteral("sftpStatus"));
    return label ? label->text() : QString();
}

static QString searchSummaryText(SftpPanel &panel)
{
    auto *label =
        panel.findChild<QLabel *>(QStringLiteral("sftpSearchSummaryLabel"));
    return label ? label->text() : QString();
}

static std::unique_ptr<SftpPanel> createPanel(const QString &program,
                                              const SftpSearchLimits &limits = SftpSearchLimits())
{
    auto panel = std::make_unique<SftpPanel>(makeLaunchSpec(program), SftpPromptHandler{},
                                             limits);
    panel->resize(700, 520);
    panel->show();
    return panel;
}

void TestSftpSearch::regexRecursiveSearch()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));
    QVERIFY(resultNames(*panel).contains(QStringLiteral(".hidden.txt")));
    QVERIFY(resultNames(*panel).contains(QStringLiteral(".hidden-dir")));

    submitAdvancedSearch(*panel, QStringLiteral("^alpha\\.(txt|log|md)$"), true, true);
    waitForSearchResult(*panel);

    const QStringList expected = {QStringLiteral("alpha.txt"), QStringLiteral("sub/alpha.log"),
                                  QStringLiteral("sub/deep/alpha.md")};
    QCOMPARE(resultNames(*panel), expected);
    panel->close();
}

void TestSftpSearch::plainNonRecursiveSearch()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));

    submitAdvancedSearch(*panel, QStringLiteral("gamma"), false, false);
    waitForSearchResult(*panel);
    QVERIFY(resultNames(*panel).isEmpty());
    panel->close();
}

void TestSftpSearch::largeSearchResultsPaged()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeManyFakeSftp(dir.path(), 1200);
    QVERIFY(!program.isEmpty());
    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("entry-000.txt")));

    submitAdvancedSearch(*panel, QStringLiteral("entry-"), false, false);
    waitForSearchResult(*panel);
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    auto *loadMore =
        panel->findChild<QPushButton *>(QStringLiteral("sftpLoadMoreButton"));
    QVERIFY(loadMore);
    QTRY_COMPARE_WITH_TIMEOUT(treeRowCount(tree), 500, 15000);
    QVERIFY(loadMore->isVisible());
    QVERIFY(loadMore->text().contains(QStringLiteral("700")));
    QVERIFY(searchSummaryText(*panel).contains(QStringLiteral("1200")));
    QVERIFY(treeIndexNamed(tree, QStringLiteral("entry-000.txt")).isValid());

    loadMore->click();
    QTRY_COMPARE_WITH_TIMEOUT(treeRowCount(tree), 1000, 10000);
    QVERIFY(loadMore->isVisible());
    QVERIFY(loadMore->text().contains(QStringLiteral("200")));
    loadMore->click();
    QTRY_COMPARE_WITH_TIMEOUT(treeRowCount(tree), 1200, 10000);
    QVERIFY(!loadMore->isVisible());
    QVERIFY(treeIndexNamed(tree, QStringLiteral("entry-1199.txt")).isValid());
    QVERIFY(triggerSortAction(*panel, QStringLiteral("降序")));
    QTRY_COMPARE_WITH_TIMEOUT(treeRowCount(tree), 500, 10000);
    QVERIFY(loadMore->isVisible());
    QVERIFY(loadMore->text().contains(QStringLiteral("700")));
    panel->close();
}

void TestSftpSearch::plainRecursiveSearch()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));

    submitAdvancedSearch(*panel, QStringLiteral("gamma"), false, true);
    waitForSearchResult(*panel);

    const QStringList expected = {QStringLiteral("sub/gamma.txt")};
    QCOMPARE(resultNames(*panel), expected);
    panel->close();
}

void TestSftpSearch::globWildcardSearch()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));

    submitAdvancedSearch(*panel, QStringLiteral("*.py"), true, true);
    waitForSearchResult(*panel);

    const QStringList expected = {QStringLiteral("script.py"), QStringLiteral("sub/tool.py")};
    QCOMPARE(resultNames(*panel), expected);
    panel->close();
}

void TestSftpSearch::renameSelectedFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    const QModelIndex target = treeIndexNamed(tree, QStringLiteral("alpha.txt"));
    QVERIFY(target.isValid());
    tree->setCurrentIndex(target);

    bool submitted = false;
    QTimer::singleShot(0, [&]() {
        auto *editor = tree->findChild<QLineEdit *>();
        if (!editor)
            return;
        editor->setText(QStringLiteral("renamed.txt"));
        submitted = true;
        QTest::keyClick(editor, Qt::Key_Return);
    });
    QTest::keyClick(tree, Qt::Key_F2);
    QVERIFY(!QApplication::activeModalWidget());
    QVERIFY(tree->findChild<QLineEdit *>());
    QTRY_VERIFY(submitted);

    const QString logPath =
        QFileInfo(program).absolutePath() + QStringLiteral("/rename.log");
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(logPath), 5000);
    QFile log(logPath);
    QVERIFY(log.open(QIODevice::ReadOnly));
    const QByteArray command = log.readAll();
    QVERIFY(command.contains("/searchroot/alpha.txt"));
    QVERIFY(command.contains("/searchroot/renamed.txt"));
    panel->close();
}

void TestSftpSearch::newDirectoryInlineEdit()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    IconButton *newDir = newDirectoryButton(*panel);
    QVERIFY(tree);
    QVERIFY(newDir);

    newDir->click();
    QVERIFY(!QApplication::activeModalWidget());
    QTRY_VERIFY(tree->findChild<QLineEdit *>() != nullptr);
    QTest::keyClick(tree->findChild<QLineEdit *>(), Qt::Key_Escape);
    QTRY_VERIFY(!tree->findChild<QLineEdit *>());
    QVERIFY(!resultNames(*panel).contains(QStringLiteral("新建目录")));

    newDir->click();
    QTRY_VERIFY(tree->findChild<QLineEdit *>() != nullptr);
    auto *editor = tree->findChild<QLineEdit *>();
    QVERIFY(editor);
    QCOMPARE(editor->text(), QStringLiteral("新建目录"));
    editor->setText(QStringLiteral("created-dir"));
    QTest::keyClick(editor, Qt::Key_Return);

    const QString logPath =
        QFileInfo(program).absolutePath() + QStringLiteral("/mkdir.log");
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(logPath), 5000);
    QFile log(logPath);
    QVERIFY(log.open(QIODevice::ReadOnly));
    QVERIFY(log.readAll().contains("/searchroot/created-dir"));
    panel->close();
}

void TestSftpSearch::newFileInlineCreate()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString remoteRoot = dir.filePath(QStringLiteral("remote"));
    QVERIFY(QDir().mkpath(remoteRoot));
    QVERIFY(writeTestFile(remoteRoot + QStringLiteral("/existing.txt"), "existing"));
    const QString program = writeCopyFakeSftp(dir.path(), remoteRoot);
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("existing.txt")));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    auto *status = panel->findChild<QLabel *>(QStringLiteral("sftpStatus"));
    IconButton *newFile = newFileButton(*panel);
    QVERIFY(tree);
    QVERIFY(status);
    QVERIFY(newFile);
    QTRY_VERIFY(newFile->isEnabled());

    newFile->click();
    QTRY_VERIFY(tree->findChild<QLineEdit *>() != nullptr);
    QTest::keyClick(tree->findChild<QLineEdit *>(), Qt::Key_Escape);
    QTRY_VERIFY(!tree->findChild<QLineEdit *>());
    QVERIFY(!resultNames(*panel).contains(QStringLiteral("新建文件")));

    newFile->click();
    QTRY_VERIFY(tree->findChild<QLineEdit *>() != nullptr);
    auto *editor = tree->findChild<QLineEdit *>();
    QVERIFY(editor);
    QCOMPARE(editor->text(), QStringLiteral("新建文件"));
    editor->setText(QStringLiteral("created.txt"));
    QTest::keyClick(editor, Qt::Key_Return);

    const QString createdPath = remoteRoot + QStringLiteral("/created.txt");
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(createdPath), 10000);
    QCOMPARE(QFileInfo(createdPath).size(), qint64(0));
    QTRY_VERIFY_WITH_TIMEOUT(resultNames(*panel).contains(QStringLiteral("created.txt")),
                             10000);
    QTRY_COMPARE_WITH_TIMEOUT(status->text(), QStringLiteral("文件已创建"), 10000);
    QTRY_VERIFY(newFile->isEnabled());

    QString promptText;
    QTimer confirmTimer;
    armDialogButtonClick(confirmTimer, QStringLiteral("关闭"), &promptText);
    newFile->click();
    QTRY_VERIFY(tree->findChild<QLineEdit *>() != nullptr);
    auto *duplicateEditor = tree->findChild<QLineEdit *>();
    QVERIFY(duplicateEditor);
    duplicateEditor->setText(QStringLiteral("created.txt"));
    QTest::keyClick(duplicateEditor, Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(!promptText.isEmpty(), 5000);
    QVERIFY(promptText.contains(QStringLiteral("目标名称已存在")));
    QTRY_VERIFY(!tree->findChild<QLineEdit *>());
    QVERIFY(!resultNames(*panel).contains(QStringLiteral("新建文件")));
    panel->shutdown();
    QTest::qWait(100);
    panel->close();
}

void TestSftpSearch::refreshPreservesSelectionAndScroll()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeManyFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    panel->resize(700, 320);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("entry-000.txt")));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    auto *filterEdit = panel->findChild<QLineEdit *>(QStringLiteral("sftpFilter"));
    QVERIFY(tree);
    QVERIFY(filterEdit);
    IconButton *filterButton = nullptr;
    for (IconButton *button : panel->findChildren<IconButton *>()) {
        if (button->accessibleName() == QStringLiteral("筛选")) {
            filterButton = button;
            break;
        }
    }
    QVERIFY(filterButton);
    filterButton->click();
    QVERIFY(filterEdit->isVisible());
    filterEdit->setText(QStringLiteral("entry"));

    QModelIndex first = treeIndexNamed(tree, QStringLiteral("entry-005.txt"));
    QModelIndex second = treeIndexNamed(tree, QStringLiteral("entry-010.txt"));
    QVERIFY(first.isValid());
    QVERIFY(second.isValid());
    tree->setCurrentIndex(first);
    tree->clearSelection();
    setTreeIndexSelected(tree, first, true);
    setTreeIndexSelected(tree, second, true);
    QScrollBar *scroll = tree->verticalScrollBar();
    QVERIFY(scroll);
    QTRY_VERIFY(scroll->maximum() > 20);
    const int scrollValue = qMin(40, scroll->maximum());
    scroll->setValue(scrollValue);
    QCOMPARE(scroll->value(), scrollValue);

    auto *client = panel->findChild<SftpClient *>();
    QVERIFY(client);
    QSignalSpy listed(client, &SftpClient::directoryListed);
    tree->setFocus();
    QTest::keyClick(tree, Qt::Key_F5);
    QTRY_VERIFY_WITH_TIMEOUT(!listed.isEmpty(), 5000);
    QTest::qWait(100);
    QCOMPARE(listed.count(), 1);

    QTRY_VERIFY_WITH_TIMEOUT(treeSelectedRows(tree).size() == 2, 5000);
    QStringList selectedNames;
    for (const QModelIndex &item : treeSelectedRows(tree))
        selectedNames.append(item.data().toString());
    QVERIFY(selectedNames.contains(QStringLiteral("entry-005.txt")));
    QVERIFY(selectedNames.contains(QStringLiteral("entry-010.txt")));
    QCOMPARE(tree->currentIndex().data().toString(), QStringLiteral("entry-005.txt"));
    QCOMPARE(scroll->value(), scrollValue);
    QCOMPARE(filterEdit->text(), QStringLiteral("entry"));
    panel->close();
}

void TestSftpSearch::largeDirectoryLoadsCompletely()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeManyFakeSftp(dir.path(), 1200);
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    auto *loadMoreButton = panel->findChild<QPushButton *>(QStringLiteral("sftpLoadMoreButton"));
    QVERIFY(loadMoreButton);
    auto *filterEdit = panel->findChild<QLineEdit *>(QStringLiteral("sftpFilter"));
    QVERIFY(filterEdit);
    QTRY_COMPARE_WITH_TIMEOUT(treeRowCount(tree), 501, 15000);
    QCOMPARE(treeRowText(tree, 1), QStringLiteral("entry-000.txt"));
    QVERIFY(loadMoreButton->isVisible());
    QVERIFY(loadMoreButton->text().contains(QStringLiteral("700")));
    QVERIFY(!treeIndexNamed(tree, QStringLiteral("entry-900.txt")).isValid());
    filterEdit->setText(QStringLiteral("entry-9"));
    QTRY_COMPARE_WITH_TIMEOUT(treeRowCount(tree), 100, 5000);
    QVERIFY(treeIndexNamed(tree, QStringLiteral("entry-900.txt")).isValid());
    QVERIFY(treeIndexNamed(tree, QStringLiteral("entry-999.txt")).isValid());
    QVERIFY(!loadMoreButton->isVisible());
    filterEdit->clear();
    QTRY_COMPARE_WITH_TIMEOUT(treeRowCount(tree), 501, 5000);
    QVERIFY(treeIndexNamed(tree, QStringLiteral("entry-000.txt")).isValid());
    QVERIFY(!treeIndexNamed(tree, QStringLiteral("entry-900.txt")).isValid());
    QVERIFY(loadMoreButton->isVisible());
    loadMoreButton->click();
    QTRY_COMPARE(treeRowCount(tree), 1001);
    QVERIFY(loadMoreButton->isVisible());
    QVERIFY(loadMoreButton->text().contains(QStringLiteral("200")));
    loadMoreButton->click();
    QTRY_COMPARE(treeRowCount(tree), 1201);
    QCOMPARE(treeRowText(tree, 1200), QStringLiteral("entry-999.txt"));
    QVERIFY(!loadMoreButton->isVisible());

    filterEdit->setText(QStringLiteral("entry-119"));
    QTRY_COMPARE_WITH_TIMEOUT(treeRowCount(tree), 11, 5000);
    QVERIFY(!treeIndexNamed(tree, QStringLiteral("entry-000.txt")).isValid());
    QVERIFY(treeIndexNamed(tree, QStringLiteral("entry-1190.txt")).isValid());
    QVERIFY(treeIndexNamed(tree, QStringLiteral("entry-1199.txt")).isValid());
    QVERIFY(!loadMoreButton->isVisible());
    filterEdit->clear();
    QTRY_COMPARE_WITH_TIMEOUT(treeRowCount(tree), 501, 5000);
    QVERIFY(treeIndexNamed(tree, QStringLiteral("entry-000.txt")).isValid());
    QVERIFY(loadMoreButton->isVisible());
    panel->close();
}

void TestSftpSearch::largeDirectorySelectAllAndRefresh()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeManyFakeSftp(dir.path(), 650);
    QVERIFY(!program.isEmpty());
    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    QTRY_COMPARE_WITH_TIMEOUT(treeRowCount(tree), 501, 15000);

    tree->clearSelection();
    tree->setFocus();
    QTest::keyClick(tree, Qt::Key_A, Qt::ControlModifier);
    QTRY_COMPARE(treeSelectedRows(tree).size(), 650);
    QCOMPARE(treeRowCount(tree), 651);
    QModelIndex last = treeIndexNamed(tree, QStringLiteral("entry-649.txt"));
    QVERIFY(last.isValid());
    QVERIFY(isTreeIndexSelected(tree, last));

    auto *client = panel->findChild<SftpClient *>();
    QVERIFY(client);
    QSignalSpy listed(client, &SftpClient::directoryListed);
    QSignalSpy selectionReset(tree->selectionModel(),
                              &QItemSelectionModel::selectionChanged);
    QTest::keyClick(tree, Qt::Key_F5);
    QTRY_VERIFY_WITH_TIMEOUT(!listed.isEmpty(), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(selectionReset.count() > 0, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(treeSelectedRows(tree).size(), 650, 5000);
    last = treeIndexNamed(tree, QStringLiteral("entry-649.txt"));
    QVERIFY(last.isValid());
    QVERIFY(isTreeIndexSelected(tree, last));
    panel->close();
}

void TestSftpSearch::keyboardSelectAllAndDelete()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    auto *filterEdit = panel->findChild<QLineEdit *>(QStringLiteral("sftpFilter"));
    QVERIFY(tree);
    QVERIFY(filterEdit);
    filterEdit->setText(QStringLiteral("txt"));
    QTRY_COMPARE_WITH_TIMEOUT(treeRowCount(tree), 2, 5000);

    const QModelIndex parent = treeIndexNamed(tree, QStringLiteral("上一级"));
    QVERIFY(!parent.isValid());
    tree->clearSelection();
    tree->setFocus();
    QTest::keyClick(tree, Qt::Key_A, Qt::ControlModifier);
    QCOMPARE(treeSelectedRows(tree).size(), 2);
    QStringList selectedNames;
    for (const QModelIndex &item : treeSelectedRows(tree))
        selectedNames.append(item.data().toString());
    QVERIFY(selectedNames.contains(QStringLiteral("alpha.txt")));
    QVERIFY(selectedNames.contains(QStringLiteral(".hidden.txt")));

    QString dialogText;
    QTimer confirmTimer;
    armDialogButtonClick(confirmTimer, QStringLiteral("删除"), &dialogText);
    QTest::keyClick(tree, Qt::Key_Delete);
    QTRY_VERIFY_WITH_TIMEOUT(!dialogText.isEmpty(), 5000);
    QVERIFY2(dialogText.contains(QStringLiteral("2 个项目")), qPrintable(dialogText));

    const QString logPath =
        QFileInfo(program).absolutePath() + QStringLiteral("/delete.log");
    QTRY_VERIFY_WITH_TIMEOUT(
        QFileInfo::exists(logPath)
            && fileContents(logPath).contains("/searchroot/alpha.txt")
            && fileContents(logPath).contains("/searchroot/.hidden.txt"),
        5000);
    panel->close();
}

void TestSftpSearch::pathEntryNavigates()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));

    QWidget *crumbBar = crumbBarWidget(*panel);
    QVERIFY(crumbBar);
    QTest::mouseDClick(crumbBar, Qt::LeftButton, Qt::NoModifier,
                       QPoint(crumbBar->width() - 12, crumbBar->height() / 2));
    QVERIFY(!QApplication::activeModalWidget());
    auto *pathEdit = panel->findChild<QLineEdit *>(QStringLiteral("sftpPathEdit"));
    QVERIFY(pathEdit && pathEdit->isVisible());
    QCOMPARE(pathEdit->text(), QStringLiteral("/searchroot"));
    pathEdit->setText(QStringLiteral("/searchroot/sub"));
    QTest::keyClick(pathEdit, Qt::Key_Return);
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("gamma.txt")));
    QVERIFY(!resultNames(*panel).contains(QStringLiteral("alpha.txt")));

    QPushButton *currentCrumb = currentCrumbButton(*panel);
    QVERIFY(currentCrumb);
    QTest::mouseDClick(currentCrumb, Qt::LeftButton, Qt::NoModifier,
                       currentCrumb->rect().center());
    pathEdit = panel->findChild<QLineEdit *>(QStringLiteral("sftpPathEdit"));
    QVERIFY(pathEdit && pathEdit->isVisible());
    QCOMPARE(pathEdit->text(), QStringLiteral("/searchroot/sub"));
    pathEdit->setText(QStringLiteral(".."));
    QTest::keyClick(pathEdit, Qt::Key_Return);
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));

    crumbBar = crumbBarWidget(*panel);
    QVERIFY(crumbBar);
    QTest::mouseDClick(crumbBar, Qt::LeftButton, Qt::NoModifier,
                       QPoint(crumbBar->width() - 12, crumbBar->height() / 2));
    pathEdit = panel->findChild<QLineEdit *>(QStringLiteral("sftpPathEdit"));
    QVERIFY(pathEdit && pathEdit->isVisible());
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    QModelIndex alpha = treeIndexNamed(tree, QStringLiteral("alpha.txt"));
    QVERIFY(alpha.isValid());
    QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier,
                      tree->visualRect(alpha).center());
    QTRY_VERIFY(!pathEdit->isVisible());
    panel->close();
}

void TestSftpSearch::moveViaPathEntry()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    QModelIndex item = treeIndexNamed(tree, QStringLiteral("alpha.txt"));
    QVERIFY(item.isValid());

    bool triggered = false;
    QTimer guard;
    guard.setSingleShot(true);
    QObject::connect(&guard, &QTimer::timeout, []() {
        if (auto *popup = QApplication::activePopupWidget())
            popup->close();
    });
    guard.start(2000);
    scheduleTreeMenuAction(tree, item, QStringLiteral("移动到…"), &triggered);
    QTRY_VERIFY(triggered);
    guard.stop();

    auto *prompt = panel->findChild<QLabel *>(QStringLiteral("sftpPathPrompt"));
    auto *pathEdit = panel->findChild<QLineEdit *>(QStringLiteral("sftpPathEdit"));
    QVERIFY(prompt);
    QTRY_VERIFY(pathEdit && pathEdit->isVisible());
    QCOMPARE(prompt->text(), QStringLiteral("移动到"));
    QCOMPARE(pathEdit->text(), QStringLiteral("/searchroot"));
    pathEdit->setText(QStringLiteral("/searchroot/sub"));
    QTest::keyClick(pathEdit, Qt::Key_Return);

    const QString logPath =
        QFileInfo(program).absolutePath() + QStringLiteral("/rename.log");
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(logPath), 5000);
    QFile log(logPath);
    QVERIFY(log.open(QIODevice::ReadOnly));
    const QByteArray command = log.readAll();
    QVERIFY(command.contains("/searchroot/alpha.txt"));
    QVERIFY(command.contains("/searchroot/sub/alpha.txt"));
    panel->close();
}

void TestSftpSearch::downloadDirectoryRecursively()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeDownloadFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("a.txt")));

    const QString target = QDir(dir.path()).filePath(QStringLiteral("downloaded"));
    panel->downloadDirectoryTo(QStringLiteral("/downloadroot"), target);
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(target + QStringLiteral("/a.txt")),
                             10000);
    QTRY_VERIFY_WITH_TIMEOUT(
        QFileInfo::exists(target + QStringLiteral("/sub/b.txt")), 10000);
    QVERIFY(!QFileInfo::exists(target + QStringLiteral("/link")));

    QFile first(target + QStringLiteral("/a.txt"));
    QVERIFY(first.open(QIODevice::ReadOnly));
    QCOMPARE(first.readAll(), QByteArray("download-a"));
    QFile second(target + QStringLiteral("/sub/b.txt"));
    QVERIFY(second.open(QIODevice::ReadOnly));
    QCOMPARE(second.readAll(), QByteArray("download-b"));

    auto *status = panel->findChild<QLabel *>(QStringLiteral("sftpStatus"));
    QVERIFY(status);
    QTRY_VERIFY_WITH_TIMEOUT(
        status->text().contains(QStringLiteral("目录下载完成")), 10000);
    QVERIFY(status->text().contains(QStringLiteral("跳过 1")));
    panel->close();
}

void TestSftpSearch::deleteDirectorySymlinkWithUnlink()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("loop")));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    QModelIndex loop = treeIndexNamed(tree, QStringLiteral("loop"));
    QVERIFY(loop.isValid());

    QTimer confirmTimer;
    armDialogButtonClick(confirmTimer, QStringLiteral("删除"));
    bool triggered = false;
    scheduleTreeMenuAction(tree, loop, QStringLiteral("删除"), &triggered);
    QTRY_VERIFY(triggered);
    confirmTimer.stop();

    const QString logPath = QFileInfo(program).absolutePath() + QStringLiteral("/delete.log");
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(logPath), 5000);
    QFile log(logPath);
    QVERIFY(log.open(QIODevice::ReadOnly));
    const QByteArray commands = log.readAll();
    QVERIFY(commands.contains("rm \"/searchroot/loop\""));
    QVERIFY(!commands.contains("rmdir \"/searchroot/loop\""));
    panel->close();
}

void TestSftpSearch::deleteSelectedItems()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    QModelIndex alpha = treeIndexNamed(tree, QStringLiteral("alpha.txt"));
    QModelIndex beta = treeIndexNamed(tree, QStringLiteral("beta.log"));
    QVERIFY(alpha.isValid());
    QVERIFY(beta.isValid());
    tree->clearSelection();
    setTreeIndexSelected(tree, alpha, true);
    setTreeIndexSelected(tree, beta, true);
    QCOMPARE(treeSelectedRows(tree).size(), 2);

    QTimer confirmTimer;
    armDialogButtonClick(confirmTimer, QStringLiteral("删除"));
    bool triggered = false;
    scheduleTreeMenuAction(tree, alpha, QStringLiteral("删除所选 (2)"), &triggered, false);
    QTRY_VERIFY(triggered);
    confirmTimer.stop();

    const QString logPath = QFileInfo(program).absolutePath() + QStringLiteral("/delete.log");
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(logPath), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(
        QFileInfo(logPath).size()
            >= QByteArray("rm \"/searchroot/alpha.txt\"\n"
                          "rm \"/searchroot/beta.log\"\n").size(),
        5000);
    QFile log(logPath);
    QVERIFY(log.open(QIODevice::ReadOnly));
    const QByteArray commands = log.readAll();
    QVERIFY(commands.contains("rm \"/searchroot/alpha.txt\""));
    QVERIFY(commands.contains("rm \"/searchroot/beta.log\""));
    panel->close();
}

void TestSftpSearch::recursiveDeleteNonEmptyDirectory()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("sub")));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    QModelIndex sub = treeIndexNamed(tree, QStringLiteral("sub"));
    QVERIFY(sub.isValid());

    QString promptText;
    QTimer confirmTimer;
    armDialogButtonClick(confirmTimer, QStringLiteral("删除"), &promptText);
    bool triggered = false;
    scheduleTreeMenuAction(tree, sub, QStringLiteral("删除"), &triggered);
    QTRY_VERIFY(triggered);
    QTRY_VERIFY_WITH_TIMEOUT(!promptText.isEmpty(), 5000);
    QVERIFY(promptText.contains(QStringLiteral("目录非空")));
    QVERIFY(promptText.contains(QStringLiteral("递归删除")));

    const QString logPath = QFileInfo(program).absolutePath() + QStringLiteral("/delete.log");
    const QByteArray expected =
        "rm \"/searchroot/sub/alpha.log\"\n"
        "rm \"/searchroot/sub/gamma.txt\"\n"
        "rm \"/searchroot/sub/tool.py\"\n"
        "rm \"/searchroot/sub/deep/alpha.md\"\n"
        "rmdir \"/searchroot/sub/deep\"\n"
        "rmdir \"/searchroot/sub\"\n";
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(logPath).isFile()
                                 && QFileInfo(logPath).size() >= expected.size(),
                             5000);
    QFile log(logPath);
    QVERIFY(log.open(QIODevice::ReadOnly));
    QCOMPARE(log.readAll(), expected);
    panel->shutdown();
    QTest::qWait(100);
    panel->close();
}

void TestSftpSearch::copyAndPasteDirectory()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString remoteRoot = dir.filePath(QStringLiteral("remote"));
    QVERIFY(QDir().mkpath(remoteRoot + QStringLiteral("/source/sub")));
    QVERIFY(writeTestFile(remoteRoot + QStringLiteral("/source/alpha.txt"), "alpha"));
    QVERIFY(writeTestFile(remoteRoot + QStringLiteral("/source/sub/beta.txt"), "beta"));
    QVERIFY(QFile::link(
        QFileInfo(remoteRoot + QStringLiteral("/source/alpha.txt")).absoluteFilePath(),
        remoteRoot + QStringLiteral("/source/link")));

    const QString program = writeCopyFakeSftp(dir.path(), remoteRoot);
    QVERIFY(!program.isEmpty());
    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("source")));

    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    QModelIndex source = treeIndexNamed(tree, QStringLiteral("source"));
    QVERIFY(source.isValid());
    tree->clearSelection();
    setTreeIndexSelected(tree, source, true);
    tree->setCurrentIndex(source);

    bool triggered = false;
    scheduleTreeMenuAction(tree, source, QStringLiteral("复制"), &triggered);
    QTRY_VERIFY(triggered);

    panel->activateWindow();
    tree->setFocus();
    QTest::keyClick(tree, Qt::Key_V, Qt::ControlModifier);
    QTRY_VERIFY_WITH_TIMEOUT(
        resultNames(*panel).contains(QStringLiteral("source (副本)")), 15000);

    const QString copied = remoteRoot + QStringLiteral("/source (副本)");
    QCOMPARE(fileContents(copied + QStringLiteral("/alpha.txt")), QByteArray("alpha"));
    QCOMPARE(fileContents(copied + QStringLiteral("/sub/beta.txt")), QByteArray("beta"));
    QVERIFY(!QFileInfo::exists(copied + QStringLiteral("/link")));
    panel->shutdown();
    QTest::qWait(100);
    panel->close();
}

void TestSftpSearch::copyAndPasteIntoDifferentDirectory()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString remoteRoot = dir.filePath(QStringLiteral("remote"));
    QVERIFY(QDir().mkpath(remoteRoot + QStringLiteral("/source")));
    QVERIFY(QDir().mkpath(remoteRoot + QStringLiteral("/dest")));
    QVERIFY(writeTestFile(remoteRoot + QStringLiteral("/source/alpha.txt"), "alpha"));

    const QString program = writeCopyFakeSftp(dir.path(), remoteRoot);
    QVERIFY(!program.isEmpty());
    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("source")));

    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    QModelIndex source = treeIndexNamed(tree, QStringLiteral("source"));
    QVERIFY(source.isValid());
    tree->clearSelection();
    setTreeIndexSelected(tree, source, true);
    tree->setCurrentIndex(source);
    bool triggered = false;
    scheduleTreeMenuAction(tree, source, QStringLiteral("复制"), &triggered);
    QTRY_VERIFY(triggered);

    QWidget *crumbBar = crumbBarWidget(*panel);
    QVERIFY(crumbBar);
    QTest::mouseDClick(crumbBar, Qt::LeftButton, Qt::NoModifier,
                       QPoint(crumbBar->width() - 12, crumbBar->height() / 2));
    auto *pathEdit = panel->findChild<QLineEdit *>(QStringLiteral("sftpPathEdit"));
    QVERIFY(pathEdit && pathEdit->isVisible());
    pathEdit->setText(remoteRoot + QStringLiteral("/dest"));
    QTest::keyClick(pathEdit, Qt::Key_Return);
    QTRY_VERIFY(!resultNames(*panel).contains(QStringLiteral("source")));

    panel->activateWindow();
    tree->setFocus();
    QTest::keyClick(tree, Qt::Key_V, Qt::ControlModifier);
    QTRY_VERIFY_WITH_TIMEOUT(resultNames(*panel).contains(QStringLiteral("source")), 15000);
    QVERIFY(!resultNames(*panel).contains(QStringLiteral("source (副本)")));
    QCOMPARE(fileContents(remoteRoot + QStringLiteral("/dest/source/alpha.txt")),
             QByteArray("alpha"));
    panel->shutdown();
    QTest::qWait(100);
    panel->close();
}

void TestSftpSearch::searchStopsAtResultLimit()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    SftpSearchLimits limits;
    limits.maxResults = 1;
    auto panel = createPanel(program, limits);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));

    submitAdvancedSearch(*panel, QStringLiteral(".txt"), false, false);
    waitForSearchResult(*panel);
    QCOMPARE(resultNames(*panel).size(), 1);
    QVERIFY(statusText(*panel).contains(QStringLiteral("搜索达到上限")));
    QVERIFY(searchSummaryText(*panel).contains(QStringLiteral("结果数达到上限（1）")));
    panel->close();
}

void TestSftpSearch::searchStopsAtDirectoryLimit()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    SftpSearchLimits limits;
    limits.maxDirectories = 1;
    auto panel = createPanel(program, limits);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));

    submitAdvancedSearch(*panel, QStringLiteral("alpha"), false, true);
    waitForSearchResult(*panel);
    QCOMPARE(resultNames(*panel), QStringList{QStringLiteral("alpha.txt")});
    QVERIFY(statusText(*panel).contains(QStringLiteral("搜索达到上限")));
    QVERIFY(searchSummaryText(*panel).contains(QStringLiteral("目录数达到上限（1）")));
    panel->close();
}

void TestSftpSearch::searchStopsAtEntryLimit()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    SftpSearchLimits limits;
    limits.maxEntries = 2;
    auto panel = createPanel(program, limits);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("script.py")));

    submitAdvancedSearch(*panel, QStringLiteral("script.py"), false, false);
    waitForSearchResult(*panel);
    QVERIFY(resultNames(*panel).isEmpty());
    QVERIFY(statusText(*panel).contains(QStringLiteral("搜索达到上限")));
    QVERIFY(searchSummaryText(*panel).contains(QStringLiteral("已检查条目数达到上限（2）")));
    panel->close();
}

void TestSftpSearch::searchSkipsSymlinkTargetProbes()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeProbeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));
    const QString logPath =
        QFileInfo(program).absolutePath() + QStringLiteral("/ls.log");
    QTRY_VERIFY(QFileInfo::exists(logPath));
    QTRY_VERIFY(fileContents(logPath).contains("/proberoot"));
    QVERIFY2(!fileContents(logPath).contains("/proberoot/link"),
             fileContents(logPath).constData());
    QVERIFY(QFile::remove(logPath));

    submitAdvancedSearch(*panel, QStringLiteral(".txt"), false, false);
    waitForSearchResult(*panel);
    const QByteArray commands = fileContents(logPath);
    QVERIFY2(commands.contains("/proberoot"), commands.constData());
    QVERIFY2(!commands.contains("/proberoot/link"), commands.constData());
    QCOMPARE(resultNames(*panel), QStringList{QStringLiteral("alpha.txt")});
    panel->close();
}

void TestSftpSearch::symlinkDirectoryResolvesOnActivation()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeProbeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));
    const QString logPath =
        QFileInfo(program).absolutePath() + QStringLiteral("/ls.log");
    QTRY_VERIFY(QFileInfo::exists(logPath));
    QVERIFY2(!fileContents(logPath).contains("/proberoot/link"),
             fileContents(logPath).constData());
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    QModelIndex link = treeIndexNamed(tree, QStringLiteral("link"));
    QVERIFY(link.isValid());
    emit tree->doubleClicked(link);
    QTRY_VERIFY(visibleEntryNames(*panel).contains(QStringLiteral("file.txt")));
    QVERIFY(fileContents(logPath).contains("/proberoot/link"));
    panel->close();
}

void TestSftpSearch::panelReconnectsAndPreservesView()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString marker = dir.filePath(QStringLiteral("list-count"));
    const QString programPath = dir.filePath(QStringLiteral("fake-sftp-panel-reconnect"));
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
            if [ "$count" -eq 2 ]; then
                echo 'Connection closed' >&2
                exit 255
            fi
            cat <<'LIST'
-rw-r--r-- 1 user staff 5 Dec 15 21:56 /home/user/alpha.txt
-rw-r--r-- 1 user staff 4 Dec 15 21:56 /home/user/beta.txt
LIST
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

    SftpLaunchSpec spec = makeLaunchSpec(programPath);
    spec.autoReconnect = true;
    spec.reconnectMaxAttempts = 3;
    spec.reconnectIntervalMs = 20;
    auto panel = std::make_unique<SftpPanel>(spec, SftpPromptHandler{});
    panel->resize(700, 520);
    panel->show();
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));

    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    auto *filterEdit = panel->findChild<QLineEdit *>(QStringLiteral("sftpFilter"));
    QVERIFY(tree);
    QVERIFY(filterEdit);
    filterEdit->setText(QStringLiteral("alpha"));
    QTRY_COMPARE_WITH_TIMEOUT(treeRowCount(tree), 1, 5000);
    QModelIndex alpha = treeIndexNamed(tree, QStringLiteral("alpha.txt"));
    QVERIFY(alpha.isValid());
    tree->setCurrentIndex(alpha);
    tree->clearSelection();
    setTreeIndexSelected(tree, alpha, true);

    tree->setFocus();
    QTest::keyClick(tree, Qt::Key_F5);
    QTRY_VERIFY_WITH_TIMEOUT(fileContents(marker).trimmed().toInt() >= 3, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(treeSelectedRows(tree).size() == 1, 5000);
    QCOMPARE(treeSelectedRows(tree).first().data().toString(), QStringLiteral("alpha.txt"));
    QCOMPARE(tree->currentIndex().data().toString(), QStringLiteral("alpha.txt"));
    QCOMPARE(filterEdit->text(), QStringLiteral("alpha"));
    QCOMPARE(treeRowCount(tree), 1);
    panel->close();
}

void TestSftpSearch::manualReconnectRecoversConnection()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString failMarker = dir.filePath(QStringLiteral("connection-fail"));
    const QString recoveredMarker = dir.filePath(QStringLiteral("connection-recovered"));
    const QString programPath = dir.filePath(QStringLiteral("fake-sftp-manual-reconnect"));
    QFile program(programPath);
    QVERIFY(program.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QString script = QString::fromUtf8(R"SCRIPT(#!/bin/sh
while IFS= read -r command; do
    case "$command" in
        pwd)
            if [ -f '@FAIL@' ]; then
                echo 'Connection closed' >&2
                exit 255
            fi
            echo 'Remote working directory: /home/user'
            ;;
        ls\ -la*)
            if [ -f '@FAIL@' ]; then
                echo 'Connection closed' >&2
                exit 255
            fi
            echo '-rw-r--r-- 1 user staff 5 Dec 15 21:56 /home/user/alpha.txt'
            echo '-rw-r--r-- 1 user staff 4 Dec 15 21:56 /home/user/beta.txt'
            if [ -f '@RECOVERED@' ]; then
                echo '-rw-r--r-- 1 user staff 9 Dec 15 21:56 /home/user/recovered.txt'
            fi
            ;;
        *)
            exit 1
            ;;
    esac
done
)SCRIPT");
    script.replace(QStringLiteral("@FAIL@"), failMarker);
    script.replace(QStringLiteral("@RECOVERED@"), recoveredMarker);
    program.write(script.toUtf8());
    program.close();
    QVERIFY(program.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                   | QFileDevice::ExeOwner));

    SftpLaunchSpec spec = makeLaunchSpec(programPath);
    spec.autoReconnect = true;
    spec.reconnectMaxAttempts = 2;
    spec.reconnectIntervalMs = 20;
    auto panel = std::make_unique<SftpPanel>(spec, SftpPromptHandler{});
    panel->resize(700, 520);
    panel->show();
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    auto *reconnectButton =
        panel->findChild<QPushButton *>(QStringLiteral("sftpReconnectButton"));
    QVERIFY(tree);
    QVERIFY(reconnectButton);
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));
    QVERIFY(!reconnectButton->isVisible());

    {
        QFile fail(failMarker);
        QVERIFY(fail.open(QIODevice::WriteOnly | QIODevice::Truncate));
    }
    tree->setFocus();
    QTest::keyClick(tree, Qt::Key_F5);
    QTRY_VERIFY_WITH_TIMEOUT(reconnectButton->isVisible(), 5000);
    QVERIFY(reconnectButton->isEnabled());

    {
        QFile recovered(recoveredMarker);
        QVERIFY(recovered.open(QIODevice::WriteOnly | QIODevice::Truncate));
    }
    QVERIFY(QFile::remove(failMarker));
    reconnectButton->click();
    QTRY_VERIFY_WITH_TIMEOUT(!reconnectButton->isVisible(), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(
        treeIndexNamed(tree, QStringLiteral("recovered.txt")).isValid(), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(
        statusText(*panel).contains(QStringLiteral("SFTP 连接已恢复")), 5000);
    panel->close();
}

void TestSftpSearch::retryFailedUploadItems()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString remoteRoot = dir.filePath(QStringLiteral("remote"));
    QVERIFY(QDir().mkpath(remoteRoot));
    const QString allowMarker = dir.filePath(QStringLiteral("allow-retry"));
    const QString badFile = dir.filePath(QStringLiteral("one.txt"));
    const QString goodFile = dir.filePath(QStringLiteral("two.txt"));
    QVERIFY(writeTestFile(badFile, "FAIL"));
    QVERIFY(writeTestFile(goodFile, "OK"));
    const QString program =
        writeRetryUploadFakeSftp(dir.path(), remoteRoot, allowMarker);
    QVERIFY(!program.isEmpty());
    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    auto *status = panel->findChild<QLabel *>(QStringLiteral("sftpStatus"));
    QVERIFY(status);
    QTRY_VERIFY_WITH_TIMEOUT(
        status->text().contains(QStringLiteral("已连接")), 10000);

    QTimer dialogTimer;
    armDialogButtonClick(dialogTimer, QStringLiteral("关闭"));
    panel->uploadLocalFilesToDirectory(QStringList{badFile, goodFile}, remoteRoot);
    auto *retryButton =
        panel->findChild<QPushButton *>(QStringLiteral("sftpRetryFailedButton"));
    QVERIFY(retryButton);
    QTRY_VERIFY_WITH_TIMEOUT(retryButton->isVisible() && retryButton->isEnabled(),
                             10000);
    QVERIFY(retryButton->text().contains(QStringLiteral("1")));
    QVERIFY(!QFileInfo::exists(remoteRoot + QStringLiteral("/one.txt")));
    QVERIFY(QFileInfo::exists(remoteRoot + QStringLiteral("/two.txt")));
    QVERIFY(writeTestFile(allowMarker, "allow"));

    QStringList menuLabels;
    QVERIFY(triggerFailedTransferMenu(*panel, QStringLiteral("重试全部失败项"),
                                      &menuLabels));
    QVERIFY(menuLabels.contains(QStringLiteral("上传 one.txt")));
    QTRY_VERIFY_WITH_TIMEOUT(
        QFileInfo::exists(remoteRoot + QStringLiteral("/one.txt")), 10000);
    QCOMPARE(fileContents(remoteRoot + QStringLiteral("/one.txt")), QByteArray("FAIL"));
    QCOMPARE(fileContents(remoteRoot + QStringLiteral("/two.txt")), QByteArray("OK"));
    QTRY_VERIFY_WITH_TIMEOUT(!retryButton->isVisible(), 5000);
    panel->shutdown();
    QTest::qWait(100);
    panel->close();
}

void TestSftpSearch::directoryUploadSurvivesMkdirReconnect()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString remoteRoot = dir.filePath(QStringLiteral("remote"));
    QVERIFY(QDir().mkpath(remoteRoot));
    const QString localTop = dir.filePath(QStringLiteral("localTop"));
    QVERIFY(QDir().mkpath(localTop));
    const QString localFile = localTop + QStringLiteral("/hello.txt");
    QVERIFY(writeTestFile(localFile, "hello"));
    const QString allowMarker = dir.filePath(QStringLiteral("unused-allow"));
    const QString mkdirFailMarker = dir.filePath(QStringLiteral("mkdir-failed"));
    const QString program =
        writeRetryUploadFakeSftp(dir.path(), remoteRoot, allowMarker, mkdirFailMarker);
    QVERIFY(!program.isEmpty());

    SftpLaunchSpec spec = makeLaunchSpec(program);
    spec.autoReconnect = true;
    spec.reconnectMaxAttempts = 3;
    spec.reconnectIntervalMs = 20;
    auto panel = std::make_unique<SftpPanel>(spec, SftpPromptHandler{});
    panel->resize(700, 520);
    panel->show();
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    auto *status = panel->findChild<QLabel *>(QStringLiteral("sftpStatus"));
    QVERIFY(status);
    QTRY_VERIFY_WITH_TIMEOUT(
        status->text().contains(QStringLiteral("已连接")), 10000);

    panel->uploadLocalDirectoryTo(localTop, remoteRoot);
    const QString remoteFile =
        remoteRoot + QStringLiteral("/localTop/hello.txt");
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(remoteFile), 10000);
    QCOMPARE(fileContents(remoteFile), QByteArray("hello"));
    QVERIFY(QFileInfo::exists(mkdirFailMarker));
    panel->shutdown();
    QTest::qWait(100);
    panel->close();
}

void TestSftpSearch::retryFailedCopy()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString remoteRoot = dir.filePath(QStringLiteral("remote"));
    QVERIFY(QDir().mkpath(remoteRoot));
    QVERIFY(writeTestFile(remoteRoot + QStringLiteral("/alpha.txt"), "alpha"));
    const QString getFailMarker = dir.filePath(QStringLiteral("get-failed"));
    const QString program =
        writeCopyFakeSftp(dir.path(), remoteRoot, getFailMarker);
    QVERIFY(!program.isEmpty());
    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));

    QModelIndex source = treeIndexNamed(tree, QStringLiteral("alpha.txt"));
    QVERIFY(source.isValid());
    tree->clearSelection();
    setTreeIndexSelected(tree, source, true);
    tree->setCurrentIndex(source);
    bool triggered = false;
    scheduleTreeMenuAction(tree, source, QStringLiteral("复制"), &triggered);
    QTRY_VERIFY(triggered);

    QTimer confirmTimer;
    armDialogButtonClick(confirmTimer, QStringLiteral("重试"));
    panel->activateWindow();
    tree->setFocus();
    QTest::keyClick(tree, Qt::Key_V, Qt::ControlModifier);
    const QString destination =
        remoteRoot + QStringLiteral("/alpha (副本).txt");
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(destination), 10000);
    QCOMPARE(fileContents(destination), QByteArray("alpha"));
    QVERIFY(QFileInfo::exists(getFailMarker));
    panel->shutdown();
    QTest::qWait(100);
    panel->close();
}

void TestSftpSearch::retryFailedMove()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString remoteRoot = dir.filePath(QStringLiteral("remote"));
    QVERIFY(QDir().mkpath(remoteRoot + QStringLiteral("/dest")));
    QVERIFY(writeTestFile(remoteRoot + QStringLiteral("/alpha.txt"), "alpha"));
    const QString renameFailMarker = dir.filePath(QStringLiteral("rename-failed"));
    const QString program =
        writeMoveRetryFakeSftp(dir.path(), remoteRoot, renameFailMarker);
    QVERIFY(!program.isEmpty());
    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));

    QModelIndex source = treeIndexNamed(tree, QStringLiteral("alpha.txt"));
    QVERIFY(source.isValid());
    tree->clearSelection();
    setTreeIndexSelected(tree, source, true);
    tree->setCurrentIndex(source);
    bool triggered = false;
    scheduleTreeMenuAction(tree, source, QStringLiteral("移动到…"), &triggered);
    QTRY_VERIFY(triggered);
    auto *pathEdit = panel->findChild<QLineEdit *>(QStringLiteral("sftpPathEdit"));
    QVERIFY(pathEdit);
    QTRY_VERIFY(pathEdit->isVisible());
    pathEdit->setText(remoteRoot + QStringLiteral("/dest"));
    QTimer confirmTimer;
    armDialogButtonClick(confirmTimer, QStringLiteral("重试"));
    QTest::keyClick(pathEdit, Qt::Key_Return);

    const QString destination =
        remoteRoot + QStringLiteral("/dest/alpha.txt");
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(destination), 10000);
    QVERIFY(!QFileInfo::exists(remoteRoot + QStringLiteral("/alpha.txt")));
    QCOMPARE(fileContents(destination), QByteArray("alpha"));
    QVERIFY(QFileInfo::exists(renameFailMarker));
    panel->shutdown();
    QTest::qWait(100);
    panel->close();
}

void TestSftpSearch::transferQueuePauseReorder()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString remoteRoot = dir.filePath(QStringLiteral("remote"));
    QVERIFY(QDir().mkpath(remoteRoot));
    const QString releaseMarker = dir.filePath(QStringLiteral("release"));
    const QString commitLog = dir.filePath(QStringLiteral("commits.log"));
    QStringList localFiles;
    for (const QString &name : {QStringLiteral("one.txt"), QStringLiteral("two.txt"),
                                QStringLiteral("three.txt"), QStringLiteral("four.txt")}) {
        const QString path = dir.filePath(name);
        QVERIFY(writeTestFile(path, name.toUtf8()));
        localFiles.append(path);
    }
    const QString program =
        writeQueuedUploadFakeSftp(dir.path(), remoteRoot, releaseMarker, commitLog);
    QVERIFY(!program.isEmpty());
    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    auto *status = panel->findChild<QLabel *>(QStringLiteral("sftpStatus"));
    QVERIFY(status);
    QTRY_VERIFY_WITH_TIMEOUT(
        status->text().contains(QStringLiteral("已连接")), 10000);

    panel->uploadLocalFilesToDirectory(localFiles, remoteRoot);
    const QString putLog = QStringLiteral("%1/queue-put.log")
                               .arg(QFileInfo(program).absolutePath());
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(putLog), 10000);
    auto *queueButton = panel->findChild<QPushButton *>(
        QStringLiteral("sftpQueueButton"));
    auto *pauseButton =
        panel->findChild<QPushButton *>(QStringLiteral("sftpPauseButton"));
    QVERIFY(queueButton);
    QVERIFY(pauseButton);
    QTRY_VERIFY_WITH_TIMEOUT(queueButton->isVisible() && queueButton->isEnabled(),
                             5000);
    QVERIFY(pauseButton->isVisible());
    QCOMPARE(pauseButton->text(), QStringLiteral("暂停"));
    queueButton->click();

    auto *dialog = panel->findChild<QDialog *>(
        QStringLiteral("sftpTransferQueueDialog"));
    QVERIFY(dialog);
    QTRY_VERIFY(dialog->isVisible());
    auto *list = dialog->findChild<QListView *>(
        QStringLiteral("sftpTransferQueueList"));
    auto *summary = dialog->findChild<QLabel *>(
        QStringLiteral("sftpTransferQueueSummary"));
    auto *moveUp = dialog->findChild<QPushButton *>(
        QStringLiteral("sftpQueueMoveUpButton"));
    auto *remove = dialog->findChild<QPushButton *>(
        QStringLiteral("sftpQueueRemoveButton"));
    auto *queuePause = dialog->findChild<QPushButton *>(
        QStringLiteral("sftpQueuePauseButton"));
    QVERIFY(list);
    QVERIFY(summary);
    QVERIFY(moveUp);
    QVERIFY(remove);
    QVERIFY(queuePause);
    auto findTaskItem = [list](const QString &name) -> QModelIndex {
        QAbstractItemModel *model = list->model();
        for (int row = 0; row < model->rowCount(); ++row) {
            const QModelIndex index = model->index(row, 0);
            if (index.data(Qt::DisplayRole).toString().contains(name))
                return index;
        }
        return QModelIndex();
    };
    QTRY_VERIFY_WITH_TIMEOUT(summary->text().contains(QStringLiteral("传输中 1")),
                             5000);
    QTRY_VERIFY(summary->text().contains(QStringLiteral("等待 3")));
    QVERIFY(findTaskItem(QStringLiteral("one.txt")).isValid());
    QVERIFY(findTaskItem(QStringLiteral("one.txt"))
                .data(Qt::DisplayRole).toString().contains(QStringLiteral("传输中")));
    QVERIFY(findTaskItem(QStringLiteral("four.txt"))
                .data(Qt::DisplayRole).toString().contains(QStringLiteral("等待中")));

    QVERIFY(queuePause->isEnabled());
    queuePause->click();
    QTRY_COMPARE(queuePause->text(), QStringLiteral("继续"));
    QVERIFY(writeTestFile(releaseMarker, "release"));
    QTRY_VERIFY_WITH_TIMEOUT(
        summary->text().contains(QStringLiteral("传输中 0"))
            && summary->text().contains(QStringLiteral("等待 3"))
            && summary->text().contains(QStringLiteral("成功 1")),
        15000);
    QVERIFY(findTaskItem(QStringLiteral("one.txt"))
                .data(Qt::DisplayRole).toString().contains(QStringLiteral("成功")));
    QVERIFY(!QFileInfo::exists(remoteRoot + QStringLiteral("/two.txt")));

    QSignalSpy removedRows(list->model(), &QAbstractItemModel::rowsAboutToBeRemoved);
    const QModelIndex fourItem = findTaskItem(QStringLiteral("four.txt"));
    QVERIFY(fourItem.isValid());
    list->setCurrentIndex(fourItem);
    QCoreApplication::processEvents();
    QCOMPARE(removedRows.count(), 0);
    QCOMPARE(list->currentIndex(), fourItem);
    QTRY_VERIFY(moveUp->isEnabled());
    moveUp->click();
    QTRY_VERIFY(moveUp->isEnabled());
    moveUp->click();
    list->setCurrentIndex(findTaskItem(QStringLiteral("two.txt")));
    QTRY_VERIFY(remove->isEnabled());
    remove->click();
    QTRY_VERIFY(summary->text().contains(QStringLiteral("等待 2")));
    QVERIFY(summary->text().contains(QStringLiteral("已取消 1")));
    QVERIFY(findTaskItem(QStringLiteral("two.txt"))
                .data(Qt::DisplayRole).toString().contains(QStringLiteral("已取消")));
    QVERIFY(findTaskItem(QStringLiteral("four.txt")).row()
            < findTaskItem(QStringLiteral("three.txt")).row());

    QTRY_COMPARE(queuePause->text(), QStringLiteral("继续"));
    QVERIFY(queuePause->isEnabled());
    queuePause->click();
    QTRY_VERIFY_WITH_TIMEOUT(
        summary->text().contains(QStringLiteral("传输中 0"))
            && summary->text().contains(QStringLiteral("等待 0"))
            && summary->text().contains(QStringLiteral("成功 3")),
        15000);
    QFile commitFile(commitLog);
    QVERIFY(commitFile.open(QIODevice::ReadOnly));
    const QList<QByteArray> lines = commitFile.readAll().trimmed().split('\n');
    QCOMPARE(lines.size(), 3);
    QCOMPARE(QFileInfo(QString::fromUtf8(lines.at(0))).fileName(),
             QStringLiteral("one.txt"));
    QCOMPARE(QFileInfo(QString::fromUtf8(lines.at(1))).fileName(),
             QStringLiteral("four.txt"));
    QCOMPARE(QFileInfo(QString::fromUtf8(lines.at(2))).fileName(),
             QStringLiteral("three.txt"));
    QVERIFY(QFileInfo::exists(remoteRoot + QStringLiteral("/one.txt")));
    QVERIFY(QFileInfo::exists(remoteRoot + QStringLiteral("/four.txt")));
    QVERIFY(QFileInfo::exists(remoteRoot + QStringLiteral("/three.txt")));
    QVERIFY(!QFileInfo::exists(remoteRoot + QStringLiteral("/two.txt")));
    dialog->close();
    panel->shutdown();
    QTest::qWait(100);
    panel->close();
}

void TestSftpSearch::transferQueueModelDiffSignals()
{
    auto makeTask = [](quint64 id, const QString &name) {
        SftpTransferTask task;
        task.id = id;
        task.upload = true;
        task.localPath = QStringLiteral("/tmp/%1").arg(name);
        task.remotePath = QStringLiteral("/remote/%1").arg(name);
        return task;
    };

    // A pending task becoming active only changes its row data.
    {
        SftpTransferQueue queue;
        queue.submitBatch({makeTask(10, QStringLiteral("a.txt")),
                           makeTask(20, QStringLiteral("b.txt"))}, true);
        SftpTransferQueueModel model;
        model.setQueue(queue);
        QCOMPARE(model.rowCount(), 2);

        QSignalSpy inserted(&model, &QAbstractItemModel::rowsInserted);
        QSignalSpy removed(&model, &QAbstractItemModel::rowsRemoved);
        QSignalSpy moved(&model, &QAbstractItemModel::rowsMoved);
        QSignalSpy changed(&model, &QAbstractItemModel::dataChanged);

        queue.takeNextPending();
        model.setQueue(queue);
        QCOMPARE(inserted.count(), 0);
        QCOMPARE(removed.count(), 0);
        QCOMPARE(moved.count(), 0);
        QCOMPARE(changed.count(), 1);
        QCOMPARE(model.taskIdAt(0), quint64(10));
        QVERIFY(model.index(0, 0).data(Qt::DisplayRole).toString()
                    .contains(QStringLiteral("传输中")));
    }

    // Removing a middle row deletes it and inserts the new row without a move.
    {
        SftpTransferQueue queue;
        queue.submitBatch({makeTask(10, QStringLiteral("a.txt")),
                           makeTask(20, QStringLiteral("b.txt")),
                           makeTask(30, QStringLiteral("c.txt"))}, true);
        SftpTransferQueueModel model;
        model.setQueue(queue);

        QSignalSpy inserted(&model, &QAbstractItemModel::rowsInserted);
        QSignalSpy removed(&model, &QAbstractItemModel::rowsRemoved);
        QSignalSpy moved(&model, &QAbstractItemModel::rowsMoved);

        queue.submitBatch({makeTask(10, QStringLiteral("a.txt")),
                           makeTask(30, QStringLiteral("c.txt")),
                           makeTask(40, QStringLiteral("d.txt"))}, true);
        model.setQueue(queue);
        QCOMPARE(removed.count(), 1);
        QCOMPARE(inserted.count(), 1);
        QCOMPARE(moved.count(), 0);
        QCOMPARE(model.rowCount(), 3);
        QCOMPARE(model.taskIdAt(0), quint64(10));
        QCOMPARE(model.taskIdAt(1), quint64(30));
        QCOMPARE(model.taskIdAt(2), quint64(40));
    }

    // Multiple out-of-order rows move upward without being removed.
    {
        SftpTransferQueue queue;
        queue.submitBatch({makeTask(10, QStringLiteral("a.txt")),
                           makeTask(20, QStringLiteral("b.txt")),
                           makeTask(30, QStringLiteral("c.txt")),
                           makeTask(40, QStringLiteral("d.txt"))}, true);
        SftpTransferQueueModel model;
        model.setQueue(queue);

        QSignalSpy inserted(&model, &QAbstractItemModel::rowsInserted);
        QSignalSpy removed(&model, &QAbstractItemModel::rowsRemoved);
        QSignalSpy moved(&model, &QAbstractItemModel::rowsMoved);

        queue.submitBatch({makeTask(40, QStringLiteral("d.txt")),
                           makeTask(30, QStringLiteral("c.txt")),
                           makeTask(20, QStringLiteral("b.txt")),
                           makeTask(10, QStringLiteral("a.txt"))}, true);
        model.setQueue(queue);
        QCOMPARE(inserted.count(), 0);
        QCOMPARE(removed.count(), 0);
        QCOMPARE(moved.count(), 3);
        for (int row = 0; row < 4; ++row)
            QCOMPARE(model.taskIdAt(row), static_cast<quint64>(40 - row * 10));
    }

    // ID 0 rows are replaced rather than matched across refreshes.
    {
        SftpTransferQueue queue;
        SftpTransferTask first = makeTask(0, QStringLiteral("zero-a.txt"));
        first.state = SftpTransferTask::State::Succeeded;
        queue.appendFinished(first);
        SftpTransferQueueModel model;
        model.setQueue(queue);
        QCOMPARE(model.rowCount(), 1);
        QVERIFY(model.index(0, 0).data(Qt::DisplayRole).toString()
                    .contains(QStringLiteral("zero-a.txt")));

        QSignalSpy removed(&model, &QAbstractItemModel::rowsRemoved);
        QSignalSpy inserted(&model, &QAbstractItemModel::rowsInserted);
        queue.clearAll();
        SftpTransferTask second = makeTask(0, QStringLiteral("zero-b.txt"));
        second.state = SftpTransferTask::State::Succeeded;
        queue.appendFinished(second);
        model.setQueue(queue);
        QCOMPARE(removed.count(), 1);
        QCOMPARE(inserted.count(), 1);
        QCOMPARE(model.rowCount(), 1);
        QVERIFY(model.index(0, 0).data(Qt::DisplayRole).toString()
                    .contains(QStringLiteral("zero-b.txt")));
    }
}

void TestSftpSearch::historyNavigation()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));

    IconButton *back = historyButton(*panel, QStringLiteral("后退"));
    IconButton *forward = historyButton(*panel, QStringLiteral("前进"));
    QVERIFY(back);
    QVERIFY(forward);
    QVERIFY(!back->isEnabled());
    QVERIFY(!forward->isEnabled());

    QVERIFY(navigateThroughPathEntry(*panel, QStringLiteral("/searchroot/sub")));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("gamma.txt")));
    QVERIFY(back->isEnabled());
    QVERIFY(!forward->isEnabled());

    back->click();
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));
    QVERIFY(!back->isEnabled());
    QVERIFY(forward->isEnabled());

    forward->click();
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("gamma.txt")));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    tree->setFocus();
    QTest::keyClick(tree, Qt::Key_Left, Qt::AltModifier);
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));
    QVERIFY(forward->isEnabled());

    QVERIFY(navigateThroughPathEntry(*panel, QStringLiteral("/searchroot/sub/deep")));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.md")));
    QVERIFY(back->isEnabled());
    QVERIFY(!forward->isEnabled());

    back->click();
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));
    QVERIFY(!back->isEnabled());
    QVERIFY(forward->isEnabled());
    panel->close();
}

void TestSftpSearch::openTerminalAtCurrentDirectory()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(visibleEntryNames(*panel).contains(QStringLiteral("alpha.txt")));
    IconButton *button = openTerminalButton(*panel);
    QVERIFY(button);
    QVERIFY(button->isVisible());
    QVERIFY(button->isEnabled());
    QSignalSpy switchRequested(panel.get(), &SftpPanel::switchTerminalDirectoryRequested);
    QSignalSpy openRequested(panel.get(), &SftpPanel::openTerminalRequested);
    button->click();
    QCOMPARE(switchRequested.count(), 1);
    QCOMPARE(switchRequested.at(0).at(0).toString(), QStringLiteral("/searchroot"));
    QCOMPARE(openRequested.count(), 0);

    QVERIFY(navigateThroughPathEntry(*panel, QStringLiteral("/searchroot/sub")));
    QTRY_VERIFY(visibleEntryNames(*panel).contains(QStringLiteral("alpha.log")));
    QTRY_VERIFY(button->isVisible() && button->isEnabled());

    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    bool switchTriggered = false;
    QTimer::singleShot(0, tree, [&switchTriggered]() {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu)
            return;
        for (QAction *action : menu->actions()) {
            if (action->text() == QStringLiteral("在当前终端切换目录")) {
                if (action->isEnabled()) {
                    switchTriggered = true;
                    action->trigger();
                }
                break;
            }
        }
        menu->close();
    });
    const QPoint blank(tree->viewport()->width() - 4, tree->viewport()->height() - 4);
    tree->customContextMenuRequested(blank);
    QTRY_VERIFY(switchTriggered);
    QTRY_COMPARE(switchRequested.count(), 2);
    QCOMPARE(switchRequested.at(1).at(0).toString(), QStringLiteral("/searchroot/sub"));
    QCOMPARE(openRequested.count(), 0);

    bool openTriggered = false;
    QTimer::singleShot(0, tree, [&openTriggered]() {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu)
            return;
        for (QAction *action : menu->actions()) {
            if (action->text() == QStringLiteral("在新标签页终端中打开当前目录")) {
                if (action->isEnabled()) {
                    openTriggered = true;
                    action->trigger();
                }
                break;
            }
        }
        menu->close();
    });
    tree->customContextMenuRequested(blank);
    QTRY_VERIFY(openTriggered);
    QTRY_COMPARE(openRequested.count(), 1);
    QCOMPARE(openRequested.at(0).at(0).toString(), QStringLiteral("/searchroot/sub"));
    panel->close();
}

void TestSftpSearch::bookmarkCurrentDirectory()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(visibleEntryNames(*panel).contains(QStringLiteral("alpha.txt")));
    IconButton *button =
        panel->findChild<IconButton *>(QStringLiteral("sftpBookmarkButton"));
    QVERIFY(button);
    QVERIFY(button->isVisible());
    QVERIFY(button->isEnabled());

    SftpSettings last;
    int changes = 0;
    QObject::connect(panel.get(), &SftpPanel::settingsChanged, panel.get(),
                     [&](const SftpSettings &settings) {
                         last = settings;
                         ++changes;
                     });
    QVERIFY(triggerBookmarkMenu(*panel, QStringLiteral("添加当前目录书签")));
    QCOMPARE(changes, 1);
    QCOMPARE(last.bookmarks, QStringList{QStringLiteral("/searchroot")});

    QVERIFY(navigateThroughPathEntry(*panel, QStringLiteral("/searchroot/sub")));
    QTRY_VERIFY(visibleEntryNames(*panel).contains(QStringLiteral("alpha.log")));
    QVERIFY(triggerBookmarkMenu(*panel, QString(), QStringLiteral("/searchroot")));
    QTRY_VERIFY(visibleEntryNames(*panel).contains(QStringLiteral("alpha.txt")));

    QVERIFY(triggerBookmarkMenu(*panel, QStringLiteral("移除当前目录书签")));
    QCOMPARE(changes, 2);
    QVERIFY(last.bookmarks.isEmpty());
    panel->close();
}

void TestSftpSearch::sortEntries()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeSortFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("a.txt")));
    QTRY_COMPARE(visibleEntryNames(*panel),
             QStringList({QStringLiteral("dir"), QStringLiteral("a.txt"),
                          QStringLiteral("b.txt"), QStringLiteral("c.txt")}));

    QVERIFY(triggerSortAction(*panel, QStringLiteral("大小")));
    QTRY_COMPARE(visibleEntryNames(*panel),
             QStringList({QStringLiteral("dir"), QStringLiteral("a.txt"),
                          QStringLiteral("c.txt"), QStringLiteral("b.txt")}));
    QVERIFY(triggerSortAction(*panel, QStringLiteral("降序")));
    QTRY_COMPARE(visibleEntryNames(*panel),
             QStringList({QStringLiteral("dir"), QStringLiteral("b.txt"),
                          QStringLiteral("c.txt"), QStringLiteral("a.txt")}));
    QVERIFY(triggerSortAction(*panel, QStringLiteral("修改时间")));
    QTRY_COMPARE(visibleEntryNames(*panel),
             QStringList({QStringLiteral("dir"), QStringLiteral("c.txt"),
                          QStringLiteral("a.txt"), QStringLiteral("b.txt")}));
    QVERIFY(triggerSortAction(*panel, QStringLiteral("升序")));
    QTRY_COMPARE(visibleEntryNames(*panel),
             QStringList({QStringLiteral("dir"), QStringLiteral("b.txt"),
                          QStringLiteral("a.txt"), QStringLiteral("c.txt")}));
    QVERIFY(triggerSortAction(*panel, QStringLiteral("名称")));
    QTRY_COMPARE(visibleEntryNames(*panel),
             QStringList({QStringLiteral("dir"), QStringLiteral("a.txt"),
                          QStringLiteral("b.txt"), QStringLiteral("c.txt")}));

    QVERIFY(triggerSortAction(*panel, QStringLiteral("目录优先")));
    QTRY_COMPARE(visibleEntryNames(*panel),
             QStringList({QStringLiteral("a.txt"), QStringLiteral("b.txt"),
                          QStringLiteral("c.txt"), QStringLiteral("dir")}));
    QVERIFY(triggerSortAction(*panel, QStringLiteral("目录优先")));
    QTRY_COMPARE(visibleEntryNames(*panel),
             QStringList({QStringLiteral("dir"), QStringLiteral("a.txt"),
                          QStringLiteral("b.txt"), QStringLiteral("c.txt")}));

    submitAdvancedSearch(*panel, QStringLiteral(".txt"), false, false);
    waitForSearchResult(*panel);
    QCOMPARE(resultNames(*panel),
             QStringList({QStringLiteral("a.txt"), QStringLiteral("b.txt"),
                          QStringLiteral("c.txt")}));
    QVERIFY(triggerSortAction(*panel, QStringLiteral("大小")));
    QCOMPARE(resultNames(*panel),
             QStringList({QStringLiteral("a.txt"), QStringLiteral("c.txt"),
                          QStringLiteral("b.txt")}));
    QVERIFY(triggerSortAction(*panel, QStringLiteral("降序")));
    QCOMPARE(resultNames(*panel),
             QStringList({QStringLiteral("b.txt"), QStringLiteral("c.txt"),
                          QStringLiteral("a.txt")}));
    panel->close();
}

void TestSftpSearch::sortAndFilterPreserveSelection()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeSortFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("b.txt")));
    QModelIndex beta = treeIndexNamed(tree, QStringLiteral("b.txt"));
    QVERIFY(beta.isValid());
    tree->setCurrentIndex(beta);
    tree->clearSelection();
    setTreeIndexSelected(tree, beta, true);

    SftpSettings preferences;
    preferences.sortField = SftpSortField::Size;
    preferences.sortAscending = true;
    preferences.directoriesFirst = true;
    panel->applySftpSettings(preferences);
    QTRY_COMPARE(visibleEntryNames(*panel),
                 QStringList({QStringLiteral("dir"), QStringLiteral("a.txt"),
                              QStringLiteral("c.txt"), QStringLiteral("b.txt")}));
    QTRY_COMPARE(treeSelectedRows(tree).size(), 1);
    QCOMPARE(treeSelectedRows(tree).first().data().toString(), QStringLiteral("b.txt"));
    QVERIFY(tree->currentIndex().isValid());
    QCOMPARE(tree->currentIndex().data().toString(), QStringLiteral("b.txt"));

    auto *filterEdit = panel->findChild<QLineEdit *>(QStringLiteral("sftpFilter"));
    QVERIFY(filterEdit);
    filterEdit->setText(QStringLiteral("b"));
    QTRY_COMPARE_WITH_TIMEOUT(treeRowCount(tree), 1, 5000);
    QTRY_COMPARE(treeSelectedRows(tree).size(), 1);
    QCOMPARE(treeSelectedRows(tree).first().data().toString(), QStringLiteral("b.txt"));
    panel->close();
}

void TestSftpSearch::applySftpPreferences()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeSortFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("a.txt")));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);

    SftpSettings last;
    int changes = 0;
    QObject::connect(panel.get(), &SftpPanel::settingsChanged, this,
                     [&](const SftpSettings &settings) {
                         last = settings;
                         ++changes;
                     });

    SftpSettings preferences;
    preferences.sortField = SftpSortField::Size;
    preferences.sortAscending = false;
    preferences.directoriesFirst = false;
    preferences.searchMaxDirectories = 17;
    preferences.searchMaxEntries = 170;
    preferences.searchMaxResults = 7;
    preferences.bookmarks = QStringList{QStringLiteral("/searchroot")};
    panel->applySftpSettings(preferences);
    QCOMPARE(changes, 0);
    QTRY_COMPARE(visibleEntryNames(*panel),
             QStringList({QStringLiteral("dir"), QStringLiteral("b.txt"),
                          QStringLiteral("c.txt"), QStringLiteral("a.txt")}));

    QVERIFY(triggerSortAction(*panel, QStringLiteral("名称")));
    QCOMPARE(changes, 1);
    QCOMPARE(last.sortField, SftpSortField::Name);
    QCOMPARE(last.sortAscending, false);
    QCOMPARE(last.directoriesFirst, false);
    QCOMPARE(last.searchMaxDirectories, 17);
    QCOMPARE(last.searchMaxEntries, 170);
    QCOMPARE(last.searchMaxResults, 7);
    QCOMPARE(last.bookmarks, QStringList{QStringLiteral("/searchroot")});

    QVERIFY(triggerSortAction(*panel, QStringLiteral("目录优先")));
    QCOMPARE(changes, 2);
    QCOMPARE(last.directoriesFirst, true);

    SftpSettings limited;
    limited.searchMaxResults = 1;
    panel->applySftpSettings(limited);
    QTRY_VERIFY(tree->isEnabled());
    QCOMPARE(changes, 2);
    submitAdvancedSearch(*panel, QStringLiteral(".txt"), false, false);
    waitForSearchResult(*panel);
    QCOMPARE(resultNames(*panel).size(), 1);
    QVERIFY(statusText(*panel).contains(QStringLiteral("搜索达到上限")));
    panel->close();
}

void TestSftpSearch::copyRemotePaths()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    QModelIndex alpha = treeIndexNamed(tree, QStringLiteral("alpha.txt"));
    QModelIndex beta = treeIndexNamed(tree, QStringLiteral("beta.log"));
    QVERIFY(alpha.isValid());
    QVERIFY(beta.isValid());

    QApplication::clipboard()->clear();
    bool triggered = false;
    scheduleTreeMenuAction(tree, alpha, QStringLiteral("复制路径"), &triggered);
    QTRY_VERIFY(triggered);
    QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("/searchroot/alpha.txt"));

    tree->clearSelection();
    setTreeIndexSelected(tree, alpha, true);
    setTreeIndexSelected(tree, beta, true);
    QApplication::clipboard()->clear();
    triggered = false;
    scheduleTreeMenuAction(tree, alpha, QStringLiteral("复制路径 (2)"), &triggered, false);
    QTRY_VERIFY(triggered);
    QStringList copied = QApplication::clipboard()->text().split(QLatin1Char('\n'));
    copied.removeAll(QString());
    copied.sort();
    QCOMPARE(copied, QStringList({QStringLiteral("/searchroot/alpha.txt"),
                                  QStringLiteral("/searchroot/beta.log")}));

    QModelIndex parent = treeIndexNamed(tree, QStringLiteral("上一级"));
    QVERIFY(parent.isValid());
    QApplication::clipboard()->clear();
    triggered = false;
    scheduleTreeMenuAction(tree, parent, QStringLiteral("复制当前路径"), &triggered, false);
    QTRY_VERIFY(triggered);
    QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("/searchroot"));
    panel->close();
}

void TestSftpSearch::changePermissions()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    QModelIndex alpha = treeIndexNamed(tree, QStringLiteral("alpha.txt"));
    QVERIFY(alpha.isValid());

    QTimer permissionsTimer;
    permissionsTimer.setInterval(10);
    QObject::connect(&permissionsTimer, &QTimer::timeout, &permissionsTimer, [&]() {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog)
            return;
        auto *edit = dialog->findChild<QLineEdit *>(QStringLiteral("sftpPermissionsEdit"));
        if (!edit)
            return;
        edit->setText(QStringLiteral("0755"));
        for (QPushButton *button : dialog->findChildren<QPushButton *>()) {
            if (button->text() != QStringLiteral("修改"))
                continue;
            permissionsTimer.stop();
            button->click();
            return;
        }
    });
    permissionsTimer.start();

    bool triggered = false;
    scheduleTreeMenuAction(tree, alpha, QStringLiteral("修改权限…"), &triggered);
    QTRY_VERIFY(triggered);

    const QString logPath =
        QFileInfo(program).absolutePath() + QStringLiteral("/chmod.log");
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(logPath), 5000);
    QFile log(logPath);
    QVERIFY(log.open(QIODevice::ReadOnly));
    QCOMPARE(log.readAll(), QByteArray("chmod 755 \"/searchroot/alpha.txt\"\n"));
    QTest::qWait(50);
    panel->close();
}

void TestSftpSearch::changePermissionsBatch()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    QModelIndex alpha = treeIndexNamed(tree, QStringLiteral("alpha.txt"));
    QModelIndex beta = treeIndexNamed(tree, QStringLiteral("beta.log"));
    QModelIndex directory = treeIndexNamed(tree, QStringLiteral("sub"));
    QModelIndex link = treeIndexNamed(tree, QStringLiteral("loop"));
    QVERIFY(alpha.isValid());
    QVERIFY(beta.isValid());
    QVERIFY(directory.isValid());
    QVERIFY(link.isValid());

    tree->setCurrentIndex(alpha);
    tree->clearSelection();
    setTreeIndexSelected(tree, alpha, true);
    setTreeIndexSelected(tree, beta, true);
    setTreeIndexSelected(tree, directory, true);
    setTreeIndexSelected(tree, link, true);

    QString dialogText;
    QTimer permissionsTimer;
    permissionsTimer.setInterval(10);
    QObject::connect(&permissionsTimer, &QTimer::timeout, &permissionsTimer, [&]() {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog)
            return;
        auto *edit = dialog->findChild<QLineEdit *>(QStringLiteral("sftpPermissionsEdit"));
        if (!edit)
            return;
        QStringList labels;
        for (QLabel *label : dialog->findChildren<QLabel *>())
            labels.append(label->text());
        dialogText = labels.join(QLatin1Char('\n'));
        edit->setText(QStringLiteral("0755"));
        for (QPushButton *button : dialog->findChildren<QPushButton *>()) {
            if (button->text() != QStringLiteral("修改"))
                continue;
            permissionsTimer.stop();
            button->click();
            return;
        }
    });
    permissionsTimer.start();

    bool triggered = false;
    scheduleTreeMenuAction(tree, alpha, QStringLiteral("修改权限… (3)"), &triggered,
                           false);
    QTRY_VERIFY(triggered);
    const QString logPath =
        QFileInfo(program).absolutePath() + QStringLiteral("/chmod.log");
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(logPath), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(fileContents(logPath).count("chmod 755 ") == 3, 5000);
    const QByteArray commands = fileContents(logPath);
    QVERIFY(commands.contains("/searchroot/alpha.txt"));
    QVERIFY(commands.contains("/searchroot/beta.log"));
    QVERIFY(commands.contains("/searchroot/sub"));
    QVERIFY(!commands.contains("/searchroot/loop"));
    QVERIFY2(dialogText.contains(QStringLiteral("将修改 3 个项目")),
             qPrintable(dialogText));
    QVERIFY2(dialogText.contains(QStringLiteral("已跳过 1 个符号链接")),
             qPrintable(dialogText));
    QTRY_VERIFY_WITH_TIMEOUT(statusText(*panel).contains(QStringLiteral("已修改 3 项权限")),
                             5000);
    QVERIFY(statusText(*panel).contains(QStringLiteral("跳过 1 个符号链接")));
    panel->close();
}

void TestSftpSearch::changePermissionsBatchPartialFailure()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program =
        writeFakeSftp(dir.path(), QStringLiteral("/searchroot/beta.log"));
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    QModelIndex alpha = treeIndexNamed(tree, QStringLiteral("alpha.txt"));
    QModelIndex beta = treeIndexNamed(tree, QStringLiteral("beta.log"));
    QVERIFY(alpha.isValid());
    QVERIFY(beta.isValid());
    tree->setCurrentIndex(alpha);
    tree->clearSelection();
    setTreeIndexSelected(tree, alpha, true);
    setTreeIndexSelected(tree, beta, true);

    QString errorText;
    bool submitted = false;
    QTimer dialogTimer;
    dialogTimer.setInterval(10);
    QObject::connect(&dialogTimer, &QTimer::timeout, &dialogTimer, [&]() {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog)
            return;
        if (auto *edit =
                dialog->findChild<QLineEdit *>(QStringLiteral("sftpPermissionsEdit"))) {
            edit->setText(QStringLiteral("0700"));
            for (QPushButton *button : dialog->findChildren<QPushButton *>()) {
                if (button->text() != QStringLiteral("修改"))
                    continue;
                submitted = true;
                button->click();
                return;
            }
            return;
        }
        if (!submitted)
            return;
        QStringList labels;
        for (QLabel *label : dialog->findChildren<QLabel *>())
            labels.append(label->text());
        errorText = labels.join(QLatin1Char('\n'));
        for (QPushButton *button : dialog->findChildren<QPushButton *>()) {
            if (button->text() != QStringLiteral("关闭"))
                continue;
            dialogTimer.stop();
            button->click();
            return;
        }
    });
    dialogTimer.start();

    bool triggered = false;
    scheduleTreeMenuAction(tree, alpha, QStringLiteral("修改权限… (2)"), &triggered,
                           false);
    QTRY_VERIFY(triggered);
    const QString logPath =
        QFileInfo(program).absolutePath() + QStringLiteral("/chmod.log");
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(logPath), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(fileContents(logPath).count("chmod 700 ") == 2, 5000);
    const QByteArray commands = fileContents(logPath);
    QVERIFY(commands.contains("/searchroot/alpha.txt"));
    QVERIFY(commands.contains("/searchroot/beta.log"));
    QTRY_VERIFY_WITH_TIMEOUT(!errorText.isEmpty(), 5000);
    QVERIFY2(errorText.contains(QStringLiteral("已成功修改 1 项")),
             qPrintable(errorText));
    QVERIFY2(errorText.contains(QStringLiteral("以下项目修改失败")),
             qPrintable(errorText));
    QVERIFY2(errorText.contains(QStringLiteral("/searchroot/beta.log")),
             qPrintable(errorText));
    QVERIFY2(!errorText.contains(QStringLiteral("/searchroot/alpha.txt")),
             qPrintable(errorText));
    QTRY_VERIFY_WITH_TIMEOUT(statusText(*panel).contains(QStringLiteral("部分权限修改失败")),
                             5000);
    panel->close();
}

void TestSftpSearch::editActionVisibility()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeFakeSftp(dir.path());
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);

    QModelIndex file = treeIndexNamed(tree, QStringLiteral("alpha.txt"));
    QModelIndex link = treeIndexNamed(tree, QStringLiteral("loop"));
    QVERIFY(file.isValid());
    QVERIFY(link.isValid());
    QVERIFY(treeMenuLabels(tree, file).contains(QStringLiteral("编辑")));
    QVERIFY(!treeMenuLabels(tree, link).contains(QStringLiteral("编辑")));
    panel->close();
}

void TestSftpSearch::cancelCopyJob()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString remoteRoot = dir.filePath(QStringLiteral("remote"));
    QVERIFY(QDir().mkpath(remoteRoot));
    QVERIFY(writeTestFile(remoteRoot + QStringLiteral("/alpha.txt"), "alpha"));

    const QString program = writeSlowCopyFakeSftp(dir.path(), remoteRoot);
    QVERIFY(!program.isEmpty());
    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    QTRY_VERIFY(resultNames(*panel).contains(QStringLiteral("alpha.txt")));

    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    QModelIndex source = treeIndexNamed(tree, QStringLiteral("alpha.txt"));
    QVERIFY(source.isValid());
    tree->clearSelection();
    setTreeIndexSelected(tree, source, true);
    tree->setCurrentIndex(source);

    bool triggered = false;
    scheduleTreeMenuAction(tree, source, QStringLiteral("复制"), &triggered);
    QTRY_VERIFY(triggered);

    panel->activateWindow();
    tree->setFocus();
    QTest::keyClick(tree, Qt::Key_V, Qt::ControlModifier);

    auto *cancel = panel->findChild<QPushButton *>(QStringLiteral("sftpCancelButton"));
    auto *status = panel->findChild<QLabel *>(QStringLiteral("sftpStatus"));
    QVERIFY(cancel);
    QVERIFY(status);
    QTRY_VERIFY_WITH_TIMEOUT(cancel->isVisible() && cancel->isEnabled(), 5000);
    cancel->click();
    QTRY_COMPARE_WITH_TIMEOUT(status->text(), QStringLiteral("复制已取消"), 10000);
    QVERIFY(!cancel->isVisible());
    QVERIFY(!QFileInfo::exists(remoteRoot + QStringLiteral("/alpha (副本).txt")));
    panel->shutdown();
    QTest::qWait(100);
    panel->close();
}

void TestSftpSearch::cancelFileUploadBatch()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString remoteRoot = dir.filePath(QStringLiteral("remote"));
    QVERIFY(QDir().mkpath(remoteRoot));
    const QString localOne = dir.filePath(QStringLiteral("one.txt"));
    const QString localTwo = dir.filePath(QStringLiteral("two.txt"));
    QVERIFY(writeTestFile(localOne, "one"));
    QVERIFY(writeTestFile(localTwo, "two"));

    const QString program = writeSlowPutFakeSftp(dir.path(), remoteRoot);
    QVERIFY(!program.isEmpty());
    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    auto *status = panel->findChild<QLabel *>(QStringLiteral("sftpStatus"));
    QVERIFY(status);
    QTRY_VERIFY_WITH_TIMEOUT(status->text().contains(QStringLiteral("已连接")), 10000);

    panel->uploadLocalFilesToDirectory(QStringList{localOne, localTwo}, remoteRoot);
    const QString startedMarker =
        QFileInfo(program).absolutePath() + QStringLiteral("/put-started");
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(startedMarker), 10000);

    auto *cancel = panel->findChild<QPushButton *>(QStringLiteral("sftpCancelButton"));
    QVERIFY(cancel);
    QTRY_VERIFY_WITH_TIMEOUT(cancel->isVisible() && cancel->isEnabled(), 5000);
    cancel->click();
    QTRY_COMPARE_WITH_TIMEOUT(status->text(), QStringLiteral("上传已取消"), 10000);
    QVERIFY(!cancel->isVisible());
    QVERIFY(!QFileInfo::exists(remoteRoot + QStringLiteral("/one.txt")));
    QVERIFY(!QFileInfo::exists(remoteRoot + QStringLiteral("/two.txt")));

    QFile log(QFileInfo(program).absolutePath() + QStringLiteral("/put.log"));
    QTRY_VERIFY(QFileInfo::exists(log.fileName()));
    QVERIFY(log.open(QIODevice::ReadOnly));
    const QList<QByteArray> lines = log.readAll().split('\n');
    int putCount = 0;
    for (const QByteArray &line : lines) {
        if (!line.trimmed().isEmpty())
            ++putCount;
    }
    QCOMPARE(putCount, 1);
    panel->shutdown();
    QTest::qWait(100);
    panel->close();
}

void TestSftpSearch::largeDirectoryFilterAndSort()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = writeManyFakeSftp(dir.path(), 650);
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    auto *loadMore =
        panel->findChild<QPushButton *>(QStringLiteral("sftpLoadMoreButton"));
    auto *filterEdit = panel->findChild<QLineEdit *>(QStringLiteral("sftpFilter"));
    QVERIFY(tree);
    QVERIFY(loadMore);
    QVERIFY(filterEdit);
    QTRY_COMPARE_WITH_TIMEOUT(treeRowCount(tree), 501, 15000);
    QCOMPARE(treeRowText(tree, 0), QStringLiteral("上一级"));
    QCOMPARE(treeRowText(tree, 1), QStringLiteral("entry-000.txt"));
    QVERIFY(loadMore->isVisible());
    QVERIFY(loadMore->text().contains(QStringLiteral("150")));

    filterEdit->setText(QStringLiteral("entry-6"));
    QTRY_COMPARE_WITH_TIMEOUT(treeRowCount(tree), 50, 5000);
    QCOMPARE(treeRowText(tree, 0), QStringLiteral("entry-600.txt"));
    QCOMPARE(treeRowText(tree, 49), QStringLiteral("entry-649.txt"));
    QVERIFY(!loadMore->isVisible());

    QVERIFY(triggerSortAction(*panel, QStringLiteral("降序")));
    QTRY_COMPARE_WITH_TIMEOUT(treeRowText(tree, 0), QStringLiteral("entry-649.txt"), 5000);
    QCOMPARE(treeRowText(tree, 49), QStringLiteral("entry-600.txt"));
    QCOMPARE(treeRowCount(tree), 50);
    QVERIFY(!loadMore->isVisible());
    QVERIFY(triggerSortAction(*panel, QStringLiteral("升序")));
    QTRY_COMPARE_WITH_TIMEOUT(treeRowText(tree, 0), QStringLiteral("entry-600.txt"), 5000);
    QCOMPARE(treeRowText(tree, 49), QStringLiteral("entry-649.txt"));

    if (QItemSelectionModel *selection = tree->selectionModel()) {
        selection->clearSelection();
        selection->clearCurrentIndex();
    }
    filterEdit->clear();
    QTRY_COMPARE_WITH_TIMEOUT(treeRowCount(tree), 501, 5000);
    QCOMPARE(treeRowText(tree, 1), QStringLiteral("entry-000.txt"));
    QVERIFY(loadMore->isVisible());
    QVERIFY(loadMore->text().contains(QStringLiteral("150")));
    loadMore->click();
    QTRY_COMPARE_WITH_TIMEOUT(treeRowCount(tree), 651, 5000);
    const QModelIndex last = tree->model()->index(treeRowCount(tree) - 1, 0);
    QCOMPARE(last.data(sftp_entry_model::RemotePathRole).toString(),
             QStringLiteral("/manyroot/entry-649.txt"));
    QVERIFY(!loadMore->isVisible());
    panel->close();
}

void TestSftpSearch::inlineRenameUpdatesModelView()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString remoteRoot = dir.filePath(QStringLiteral("remote"));
    QVERIFY(QDir().mkpath(remoteRoot));
    QVERIFY(writeTestFile(remoteRoot + QStringLiteral("/alpha.txt"), "alpha"));
    QVERIFY(writeTestFile(remoteRoot + QStringLiteral("/beta.txt"), "beta"));
    const QString program = writeCopyFakeSftp(dir.path(), remoteRoot);
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    QVERIFY(tree);
    QTRY_VERIFY_WITH_TIMEOUT(resultNames(*panel).contains(QStringLiteral("alpha.txt")),
                             10000);
    QModelIndex alpha = treeIndexNamed(tree, QStringLiteral("alpha.txt"));
    QVERIFY(alpha.isValid());
    QCOMPARE(alpha.data(sftp_entry_model::RemotePathRole).toString(),
             remoteRoot + QStringLiteral("/alpha.txt"));
    QVERIFY(alpha.data(sftp_entry_model::IsRegularFileRole).toBool());

    bool triggered = false;
    scheduleTreeMenuAction(tree, alpha, QStringLiteral("重命名"), &triggered);
    QTRY_VERIFY(triggered);
    QTRY_VERIFY(tree->findChild<QLineEdit *>() != nullptr);
    auto *editor = tree->findChild<QLineEdit *>();
    QVERIFY(editor);
    QTRY_COMPARE(editor->text(), QStringLiteral("alpha.txt"));
    editor->setText(QStringLiteral("renamed.txt"));
    QTest::keyClick(editor, Qt::Key_Return);

    const QString renamedPath = remoteRoot + QStringLiteral("/renamed.txt");
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(renamedPath), 10000);
    QVERIFY(!QFileInfo::exists(remoteRoot + QStringLiteral("/alpha.txt")));
    QTRY_VERIFY_WITH_TIMEOUT(resultNames(*panel).contains(QStringLiteral("renamed.txt")),
                             10000);
    QVERIFY(!resultNames(*panel).contains(QStringLiteral("alpha.txt")));
    QCOMPARE(tree->findChild<QLineEdit *>(), nullptr);
    QTRY_COMPARE_WITH_TIMEOUT(
        treeIndexNamed(tree, QStringLiteral("renamed.txt"))
            .data(sftp_entry_model::RemotePathRole).toString(),
        renamedPath, 10000);
    const QModelIndex renamed = treeIndexNamed(tree, QStringLiteral("renamed.txt"));
    QVERIFY(renamed.isValid());
    QCOMPARE(renamed.data(sftp_entry_model::RemotePathRole).toString(), renamedPath);
    QVERIFY(renamed.data(sftp_entry_model::IsRegularFileRole).toBool());
    panel->close();
}

void TestSftpSearch::batchOperationsUpdateModelView()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString remoteRoot = dir.filePath(QStringLiteral("remote"));
    QVERIFY(QDir().mkpath(remoteRoot));
    QVERIFY(writeTestFile(remoteRoot + QStringLiteral("/alpha.txt"), "alpha"));
    QVERIFY(writeTestFile(remoteRoot + QStringLiteral("/beta.txt"), "beta"));
    QVERIFY(writeTestFile(remoteRoot + QStringLiteral("/gamma.txt"), "gamma"));
    QVERIFY(writeTestFile(remoteRoot + QStringLiteral("/delta.txt"), "delta"));
    const QString program = writeCopyFakeSftp(dir.path(), remoteRoot);
    QVERIFY(!program.isEmpty());

    auto panel = createPanel(program);
    QVERIFY(QTest::qWaitForWindowExposed(panel.get()));
    auto *tree = panel->findChild<QTreeView *>(QStringLiteral("sftpList"));
    auto *status = panel->findChild<QLabel *>(QStringLiteral("sftpStatus"));
    QVERIFY(tree);
    QVERIFY(status);
    QTRY_VERIFY_WITH_TIMEOUT(resultNames(*panel).contains(QStringLiteral("alpha.txt")),
                             10000);
    QModelIndex alpha = treeIndexNamed(tree, QStringLiteral("alpha.txt"));
    QModelIndex beta = treeIndexNamed(tree, QStringLiteral("beta.txt"));
    QVERIFY(alpha.isValid());
    QVERIFY(beta.isValid());
    tree->clearSelection();
    setTreeIndexSelected(tree, alpha, true);
    setTreeIndexSelected(tree, beta, true);
    QCOMPARE(treeSelectedRows(tree).size(), 2);

    QString dialogText;
    QTimer confirmTimer;
    armDialogButtonClick(confirmTimer, QStringLiteral("删除"), &dialogText);
    tree->setFocus();
    QTest::keyClick(tree, Qt::Key_Delete);
    QTRY_VERIFY_WITH_TIMEOUT(!dialogText.isEmpty(), 5000);
    QVERIFY2(dialogText.contains(QStringLiteral("2 个项目")), qPrintable(dialogText));
    QTRY_VERIFY_WITH_TIMEOUT(
        !QFileInfo::exists(remoteRoot + QStringLiteral("/alpha.txt"))
            && !QFileInfo::exists(remoteRoot + QStringLiteral("/beta.txt")),
        10000);
    QTRY_VERIFY_WITH_TIMEOUT(
        !resultNames(*panel).contains(QStringLiteral("alpha.txt"))
            && !resultNames(*panel).contains(QStringLiteral("beta.txt")),
        10000);
    QCOMPARE(treeRowCount(tree), 3);
    QVERIFY(resultNames(*panel).contains(QStringLiteral("gamma.txt")));
    QVERIFY(resultNames(*panel).contains(QStringLiteral("delta.txt")));

    const QModelIndex gamma = treeIndexNamed(tree, QStringLiteral("gamma.txt"));
    const QModelIndex delta = treeIndexNamed(tree, QStringLiteral("delta.txt"));
    QVERIFY(gamma.isValid());
    QVERIFY(delta.isValid());
    tree->clearSelection();
    setTreeIndexSelected(tree, gamma, true);
    setTreeIndexSelected(tree, delta, true);
    tree->selectionModel()->setCurrentIndex(gamma, QItemSelectionModel::NoUpdate);
    QCOMPARE(treeSelectedRows(tree).size(), 2);

    QTimer permissionsTimer;
    permissionsTimer.setInterval(10);
    QObject::connect(&permissionsTimer, &QTimer::timeout, &permissionsTimer, [&]() {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog)
            return;
        auto *edit =
            dialog->findChild<QLineEdit *>(QStringLiteral("sftpPermissionsEdit"));
        if (!edit)
            return;
        edit->setText(QStringLiteral("0700"));
        for (QPushButton *button : dialog->findChildren<QPushButton *>()) {
            if (button->text() != QStringLiteral("修改"))
                continue;
            permissionsTimer.stop();
            button->click();
            return;
        }
    });
    permissionsTimer.start();
    bool triggered = false;
    scheduleTreeMenuAction(tree, gamma, QStringLiteral("修改权限… (2)"), &triggered,
                           false);
    QTRY_VERIFY(triggered);
    auto hasPrivateOwnerPermissions = [](const QString &path) {
        const QFileDevice::Permissions permissions = QFileInfo(path).permissions();
        return permissions.testFlag(QFileDevice::ReadOwner)
            && permissions.testFlag(QFileDevice::WriteOwner)
            && permissions.testFlag(QFileDevice::ExeOwner)
            && !permissions.testFlag(QFileDevice::ReadGroup)
            && !permissions.testFlag(QFileDevice::WriteGroup)
            && !permissions.testFlag(QFileDevice::ExeGroup)
            && !permissions.testFlag(QFileDevice::ReadOther)
            && !permissions.testFlag(QFileDevice::WriteOther)
            && !permissions.testFlag(QFileDevice::ExeOther);
    };
    QTRY_VERIFY_WITH_TIMEOUT(
        hasPrivateOwnerPermissions(remoteRoot + QStringLiteral("/gamma.txt")), 10000);
    QTRY_VERIFY_WITH_TIMEOUT(
        hasPrivateOwnerPermissions(remoteRoot + QStringLiteral("/delta.txt")), 10000);
    QTRY_VERIFY_WITH_TIMEOUT(
        status->text().contains(QStringLiteral("已修改 2 项权限")), 10000);
    QTRY_VERIFY_WITH_TIMEOUT(
        resultNames(*panel).contains(QStringLiteral("gamma.txt"))
            && resultNames(*panel).contains(QStringLiteral("delta.txt")),
        10000);
    QCOMPARE(treeRowCount(tree), 3);
    panel->close();
}

QTEST_MAIN(TestSftpSearch)
#include "test_sftpsearch.moc"
