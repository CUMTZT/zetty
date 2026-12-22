#include "core/QtCompat.h"
#include "core/SftpCopyJob.h"
#include "ui/SftpPanel.h"

#include "ui/IconButton.h"
#include "ui/IconPainter.h"
#include "ui/LocalFileDrop.h"
#include "ui/SftpEditManager.h"
#include "ui/Theme.h"
#include "ui/ZDialog.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScrollBar>
#include <QScopeGuard>
#include <QSet>
#include <QShortcut>
#include <QSignalBlocker>
#include <QTimer>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QTreeWidgetItemIterator>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QVariant>
#include <QVBoxLayout>
#include <QtConcurrent>

#include <sys/stat.h>

#include <algorithm>
#include <limits>
#include <memory>
#include <utility>

namespace zerminal {

namespace {

enum Role {
    IsDirectoryRole = Qt::UserRole,
    IsSymlinkRole,
    IsRegularFileRole,
    IsParentRole,
    IsNewEntryRole,
    EntrySizeRole,
    EntryMtimeRole,
    EntryModeRole,
    RemotePathRole,
};

constexpr int kSftpDisplayPageSize = 500;
constexpr int kSftpSelectAllMaterializeLimit = 5000;
constexpr int kSftpFilterDebounceMs = 120;
constexpr int kMaxUploadFiles = 200000;

qint64 clampRemoteSize(quint64 value)
{
    return value > static_cast<quint64>(std::numeric_limits<qint64>::max())
        ? std::numeric_limits<qint64>::max()
        : static_cast<qint64>(value);
}

QString joinRemotePath(const QString &directory, const QString &name)
{
    if (name.isEmpty())
        return directory;
    if (name.startsWith(QLatin1Char('/')))
        return name;
    if (directory.isEmpty() || directory == QLatin1String("/"))
        return QLatin1Char('/') + name;
    if (directory.endsWith(QLatin1Char('/')))
        return directory + name;
    return directory + QLatin1Char('/') + name;
}

QString parentRemotePath(const QString &path)
{
    if (path.isEmpty() || path == QLatin1String("/"))
        return QStringLiteral("/");
    const int slash = path.lastIndexOf(QLatin1Char('/'));
    if (slash <= 0)
        return QStringLiteral("/");
    return path.left(slash);
}

QString normalizedRemotePath(const QString &path)
{
    QString p = path.trimmed();
    if (p.isEmpty())
        return QStringLiteral("/");
    p.replace(QLatin1String("\\"), QLatin1String("/"));
    while (p.contains(QLatin1String("//")))
        p.replace(QLatin1String("//"), QLatin1String("/"));
    if (p.size() > 1 && p.endsWith(QLatin1Char('/')))
        p.chop(1);
    if (!p.startsWith(QLatin1Char('/')))
        p.prepend(QLatin1Char('/'));
    return p;
}

QString relativeRemotePath(const QString &root, const QString &path)
{
    if (path == root)
        return QString();
    if (root == QLatin1String("/"))
        return path.startsWith(QLatin1Char('/')) ? path.mid(1) : path;
    if (path.startsWith(root + QLatin1Char('/')))
        return path.mid(root.size() + 1);
    return QFileInfo(path).fileName();
}

QString resolveSftpStartPath(const QString &reported, const QString &home)
{
    const QString path = reported.trimmed();
    if (path.isEmpty())
        return home;
    if (path == QLatin1String("~"))
        return home;
    if (path.startsWith(QLatin1String("~/")))
        return home + path.mid(1);
    if (path.startsWith(QLatin1Char('/')))
        return normalizedRemotePath(path);
    return home;
}

QString resolveEnteredRemotePath(const QString &input, const QString &basePath,
                                 const QString &homePath)
{
    QString path = input.trimmed();
    if (path.isEmpty())
        return normalizedRemotePath(homePath.isEmpty() ? QStringLiteral("/") : homePath);
    path.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (path == QLatin1String("~"))
        path = homePath;
    else if (path.startsWith(QLatin1String("~/")))
        path = homePath + path.mid(1);
    else if (!path.startsWith(QLatin1Char('/')))
        path = joinRemotePath(basePath, path);
    path = normalizedRemotePath(path);

    QStringList parts = path.split(QLatin1Char('/'), ZERMINAL_SKIP_EMPTY_PARTS);
    QStringList resolved;
    for (const QString &part : parts) {
        if (part == QLatin1String("."))
            continue;
        if (part == QLatin1String("..")) {
            if (!resolved.isEmpty())
                resolved.removeLast();
            continue;
        }
        resolved.append(part);
    }
    if (resolved.isEmpty())
        return QStringLiteral("/");
    return QLatin1Char('/') + resolved.join(QLatin1Char('/'));
}

QString formatSize(quint64 size)
{
    if (size < 1024)
        return QString::number(size) + QStringLiteral(" B");
    const char *units[] = {"KB", "MB", "GB", "TB"};
    double value = static_cast<double>(size);
    int unit = -1;
    while (value >= 1024.0 && unit < 3) {
        value /= 1024.0;
        ++unit;
    }
    return QString::number(value, 'f', value >= 10.0 ? 0 : 1) + QLatin1Char(' ')
        + QString::fromLatin1(units[unit]);
}

QString formatDate(quint32 mtime)
{
    if (mtime == 0)
        return QStringLiteral("--");
    return QDateTime::fromSecsSinceEpoch(static_cast<qint64>(mtime)).toString(
        QStringLiteral("yyyy-MM-dd HH:mm"));
}

QString modeString(quint32 mode)
{
    QString result = QStringLiteral("----------");
    if (S_ISDIR(mode))
        result[0] = QLatin1Char('d');
    else if (S_ISLNK(mode))
        result[0] = QLatin1Char('l');
    const struct {
        mode_t bit;
        int index;
        char value;
    } flags[] = {
        {S_IRUSR, 1, 'r'}, {S_IWUSR, 2, 'w'}, {S_IXUSR, 3, 'x'},
        {S_IRGRP, 4, 'r'}, {S_IWGRP, 5, 'w'}, {S_IXGRP, 6, 'x'},
        {S_IROTH, 7, 'r'}, {S_IWOTH, 8, 'w'}, {S_IXOTH, 9, 'x'},
    };
    for (const auto &flag : flags) {
        if (mode & flag.bit)
            result[flag.index] = QLatin1Char(flag.value);
    }
    return result;
}

QIcon iconForEntry(bool isDirectory, bool isSymlink)
{
    const Theme &t = theme();
    if (isDirectory)
        return makeIcon(IconType::Folder, t.accent, 16);
    if (isSymlink)
        return makeIcon(IconType::Link, t.warning, 16);
    return makeIcon(IconType::File, t.textSecondary, 16);
}

QString limitedNameList(const QStringList &names, int limit = 6)
{
    QStringList shown = names.mid(0, limit);
    if (names.size() > shown.size())
        shown.append(QStringLiteral("…"));
    return shown.join(QLatin1Char('\n'));
}

bool directoryIsCaseInsensitive(const QString &directory)
{
    QTemporaryFile probe(QDir(directory).filePath(QStringLiteral(".zerminal-case-XXXXXX")));
    if (!probe.open())
        return true;
    const QFileInfo info(probe.fileName());
    QString alternate = info.fileName();
    bool toggled = false;
    for (QChar &ch : alternate) {
        if (!ch.isLetter())
            continue;
        const QChar replacement = ch.isUpper() ? ch.toLower() : ch.toUpper();
        if (replacement == ch)
            continue;
        ch = replacement;
        toggled = true;
        break;
    }
    if (!toggled)
        return false;
    return QFileInfo(QDir(directory).filePath(alternate)).exists();
}

} // namespace

SftpPanel::SftpPanel(const SftpLaunchSpec &spec, SftpPromptHandler promptHandler,
                     QWidget *parent)
    : SftpPanel(spec, std::move(promptHandler), SftpSearchLimits{}, parent)
{
}

SftpPanel::SftpPanel(const SftpLaunchSpec &spec, SftpPromptHandler promptHandler,
                     const SftpSearchLimits &searchLimits, QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("sftpPanel"));
    setAttribute(Qt::WA_StyledBackground, true);
    setAcceptDrops(true);
    setFocusPolicy(Qt::StrongFocus);
    searchLimits_ = searchLimits;
    searchLimits_.maxDirectories = qMax(1, searchLimits_.maxDirectories);
    searchLimits_.maxEntries = qMax(1, searchLimits_.maxEntries);
    searchLimits_.maxResults = qMax(1, searchLimits_.maxResults);
    spec_ = spec;
    initialDirectory_ = spec.initialDirectory;
    buildUi(spec.profile.host);
    applyTheme();
    qApp->installEventFilter(this);
    connect(qApp, &QApplication::focusChanged, this,
            [this](QWidget *oldWidget, QWidget *now) {
                if (shutdownRequested_ || !editingPath_ || !pathEditBar_ || !pathEdit_
                    || oldWidget != pathEdit_) {
                    return;
                }
                if (now
                    && (now == pathEdit_ || pathEditBar_->isAncestorOf(now))) {
                    return;
                }
                if (QApplication::activeModalWidget()
                    || QApplication::activePopupWidget()) {
                    return;
                }
                finishPathEdit();
            });

    const SftpPromptHandler editPromptHandler = promptHandler;
    client_ = SftpClient::create(spec, std::move(promptHandler), this);
    editManager_ = new SftpEditManager(
        [spec, editPromptHandler](QObject *parent) {
            return SftpClient::create(spec, editPromptHandler, parent);
        },
        this, {}, this);
    connect(editManager_, &SftpEditManager::statusChanged, this,
            [this](const QString &text) { setStatus(text); });
    connect(editManager_, &SftpEditManager::errorOccurred, this,
            [this](const QString &title, const QString &message) {
                QTimer::singleShot(0, this, [this, title, message]() {
                    if (!shutdownRequested_)
                        showError(title, message);
                });
            });
    connect(client_, &SftpClient::ready, this, [this](const QString &home) {
        if (everReady_) {
            handleConnectionRecovered(home);
            return;
        }
        ready_ = true;
        everReady_ = true;
        connectionClosed_ = false;
        reconnecting_ = false;
        if (reconnectButton_)
            reconnectButton_->hide();
        homePath_ = normalizedRemotePath(home);
        const QString path = normalizedRemotePath(resolveSftpStartPath(initialDirectory_, home));
        initialListingFallbacks_ = QStringList{homePath_, QStringLiteral("/")};
        initialListingFallbacks_.removeDuplicates();
        initialListingFallbacks_.removeAll(path);
        setBusy(false);
        navigate(path);
    });
    connect(client_, &SftpClient::directoryListed, this,
            [this](const QString &path, const QVector<SftpEntry> &entries, const QString &error) {
                QPointer<SftpPanel> guard(this);
                if (copyJob_) {
                    copyJob_->handleDirectoryListed(path, entries, error);
                    return;
                }
                if (deleteScanActive_ && path == deleteScanCurrentDir_) {
                    handleDeleteDirectoryListing(path, entries, error);
                    return;
                }
                if (directoryDownloadActive_
                    && path == directoryDownloadCurrentRemote_) {
                    handleDirectoryDownloadListing(path, entries, error);
                    return;
                }
                if (!searchPendingPath_.isEmpty() && path == searchPendingPath_) {
                    handleSearchDirectoryListed(path, entries, error);
                    return;
                }
                if (!ready_ || closedByUser_ || requestedPath_.isEmpty() || path != requestedPath_)
                    return;
                requestedPath_.clear();
                if (!error.isEmpty()) {
                    pendingNavigationStatus_.clear();
                    clearPendingViewState();
                    pendingHistoryIndex_ = -1;
                    const QString failedPath = normalizedRemotePath(path);
                    int failedBatches = 0;
                    int failedItems = 0;
                    removePendingUploadsForTarget(failedPath, &failedBatches, &failedItems);
                    QString uploadFailure;
                    if (failedBatches > 0) {
                        uploadFailure =
                            QStringLiteral("无法打开上传目标目录：\n%1\n\n%2")
                                .arg(failedPath, error);
                        if (failedBatches > 1) {
                            uploadFailure +=
                                QStringLiteral("\n\n已取消 %1 个上传批次（共 %2 项），"
                                               "不会改投到其它目录。")
                                    .arg(failedBatches)
                                    .arg(failedItems);
                        } else {
                            uploadFailure +=
                                QStringLiteral("\n\n已取消该上传批次（共 %1 项），"
                                               "不会改投到其它目录。")
                                    .arg(failedItems);
                        }
                        guard->setStatus(QStringLiteral("上传目标不可用"), true);
                        guard->showError(QStringLiteral("上传失败"), uploadFailure);
                        if (!guard)
                            return;
                    }
                    // Retry each initial fallback at most once.
                    guard->setBusy(false);
                    if (!guard->initialListingFallbacks_.isEmpty()) {
                        guard->navigate(guard->initialListingFallbacks_.takeFirst());
                        if (!uploadFailure.isEmpty()) {
                            guard->pendingNavigationStatus_ =
                                QStringLiteral("上传已取消：目标目录不可用");
                        }
                        return;
                    }
                    if (!uploadFailure.isEmpty())
                        return;
                    guard->setStatus(QStringLiteral("读取目录失败"), true);
                    guard->showError(QStringLiteral("无法读取目录"), error);
                    return;
                }
                initialListingFallbacks_.clear();
                const QString normalized = normalizedRemotePath(path);
                if (pendingHistoryIndex_ >= 0) {
                    if (pendingHistoryIndex_ < navigationHistory_.size()
                        && navigationHistory_.at(pendingHistoryIndex_) == normalized) {
                        navigationIndex_ = pendingHistoryIndex_;
                    }
                } else {
                    const QString historyPath =
                        (navigationIndex_ >= 0 && navigationIndex_ < navigationHistory_.size())
                            ? navigationHistory_.at(navigationIndex_)
                            : QString();
                    if (historyPath != normalized) {
                        while (navigationHistory_.size() > navigationIndex_ + 1)
                            navigationHistory_.removeLast();
                        if (navigationHistory_.isEmpty()
                            || navigationHistory_.last() != normalized) {
                            if (navigationHistory_.size() >= 200) {
                                navigationHistory_.removeFirst();
                                if (navigationIndex_ > 0)
                                    --navigationIndex_;
                            }
                            navigationHistory_.append(normalized);
                            navigationIndex_ = navigationHistory_.size() - 1;
                        }
                    }
                }
                pendingHistoryIndex_ = -1;
                currentPath_ = normalized;
                populate(path,
                         std::make_shared<QVector<SftpEntry>>(entries), true);
                updateBreadcrumb();
                if (pendingNavigationStatus_.isEmpty())
                    setStatus(QStringLiteral("已连接 · %1 项").arg(entries.size()));
                else {
                    setStatus(pendingNavigationStatus_);
                    pendingNavigationStatus_.clear();
                }
                if (!displayRefreshReleasesBusy_)
                    setBusy(false);
            });
    connect(client_, &SftpClient::symlinkResolved, this,
            [this](const QString &path, bool isDirectory, const QString &error) {
                if (resolvingSymlinkPath_.isEmpty() || path != resolvingSymlinkPath_)
                    return;
                resolvingSymlinkPath_.clear();
                setBusy(false);
                if (!error.isEmpty()) {
                    setStatus(QStringLiteral("无法解析符号链接"), true);
                    showError(QStringLiteral("无法解析符号链接"), error);
                    return;
                }
                QTreeWidgetItem *item = findItemForRemotePath(path);
                if (!item)
                    return;
                item->setData(0, IsDirectoryRole, isDirectory);
                item->setIcon(0, iconForEntry(isDirectory, true));
                if (isDirectory)
                    navigate(path);
                else
                    downloadItems({entrySelection(*item)});
            });
    connect(client_, &SftpClient::transferRetrying, this,
            [this](const QString &local, const QString &remote, int attempt,
                   int maxAttempts, const QString &error) {
                Q_UNUSED(local);
                Q_UNUSED(error);
                if (copyJob_)
                    return;
                const QString name = QFileInfo(remote).fileName();
                const QString direction = transfersAreUploads_
                    ? QStringLiteral("上传") : QStringLiteral("下载");
                QString status = QStringLiteral("%1失败，正在重试 %2/%3")
                                     .arg(direction)
                                     .arg(attempt)
                                     .arg(maxAttempts);
                if (!name.isEmpty())
                    status += QLatin1Char(' ') + name;
                setStatus(status);
            });
    connect(client_, &SftpClient::transferProgress, this,
            [this](const QString &local, const QString &remote, qint64 done, qint64 total) {
                if (copyJob_) {
                    copyJob_->handleTransferProgress(local, remote, done, total);
                    return;
                }
                Q_UNUSED(local);
                const QString name = QFileInfo(remote).fileName();
                const QString direction = transfersAreUploads_
                    ? QStringLiteral("正在上传") : QStringLiteral("正在下载");
                const QString queueSuffix =
                    transferPaused_ ? QStringLiteral(" · 队列已暂停") : QString();
                if (total > 0) {
                    const qint64 bounded = qBound<qint64>(0, done, total);
                    const int percent = static_cast<int>(100.0 * bounded / total);
                    progressBar_->setRange(0, 100);
                    progressBar_->setValue(percent);
                    QString label = direction;
                    if (!name.isEmpty())
                        label += QLatin1Char(' ') + name;
                    setStatus(QStringLiteral("%1 · %2% · %3 / %4")
                                  .arg(label, QString::number(percent),
                                       formatSize(static_cast<quint64>(qMax<qint64>(0, done))),
                                       formatSize(static_cast<quint64>(total)))
                              + queueSuffix);
                } else {
                    progressBar_->setRange(0, 0);
                    setStatus((name.isEmpty() ? direction
                                              : QStringLiteral("%1 %2").arg(direction, name))
                              + queueSuffix);
                }
            });
    connect(client_, &SftpClient::transferFinished, this,
            [this](bool success, const QString &local, const QString &remote, const QString &error) {
                if (copyJob_) {
                    copyJob_->handleTransferFinished(success, local, remote, error);
                    return;
                }
                const bool cancelRequested = transferCancelRequested_;
                if (!currentTransferTask_
                    || currentTransferTask_->upload != transfersAreUploads_
                    || currentTransferTask_->localPath != local
                    || currentTransferTask_->remotePath != remote) {
                    return;
                }
                TransferTask finished = *currentTransferTask_;
                currentTransferTask_.reset();
                if (success) {
                    finished.state = TransferTask::State::Succeeded;
                    ++transferSucceeded_;
                } else {
                    finished.state = cancelRequested ? TransferTask::State::Canceled
                                                     : TransferTask::State::Failed;
                    finished.error = error;
                    if (!cancelRequested) {
                        if (finished.error.isEmpty())
                            finished.error = QStringLiteral("传输失败");
                        transferError_ = finished.error;
                        failedTransferTasks_.append(finished);
                        if (failedTransferTasks_.size() > 500)
                            failedTransferTasks_.removeFirst();
                    }
                }
                appendFinishedTransfer(finished);
                --transferRemaining_;
                if (transferRemaining_ > 0) {
                    if (transferCancelRequested_) {
                        setStatus(QStringLiteral("正在取消传输 · 剩余 %1 / %2")
                                      .arg(transferRemaining_)
                                      .arg(transferTotal_));
                    } else if (transferPaused_) {
                        setStatus(QStringLiteral("传输已暂停 · 剩余 %1 / %2")
                                      .arg(transferRemaining_)
                                      .arg(transferTotal_));
                    } else if (transferTotal_ > 1) {
                        setStatus(QStringLiteral("%1 · 剩余 %2 / %3")
                                      .arg(transfersAreUploads_ ? QStringLiteral("上传中")
                                                                : QStringLiteral("下载中"))
                                      .arg(transferRemaining_)
                                      .arg(transferTotal_));
                    }
                    updateTransferControls();
                    emit transferQueueChanged();
                    if (!transferPaused_ && !transferCancelRequested_)
                        startNextTransferTask();
                    return;
                }
                finishTransferBatch(cancelRequested);
            });
    connect(client_, &SftpClient::operationFinished, this,
            [this](const QString &actionRef, bool success, const QString &pathRef,
                   const QString &errorRef) {
                if (copyJob_) {
                    copyJob_->handleOperationFinished(actionRef, success, pathRef, errorRef);
                    return;
                }
                const QString actionCopy = actionRef;
                const QString pathCopy = pathRef;
                const QString errorCopy = errorRef;
                QPointer<SftpPanel> guard(this);
                const QString &action = actionCopy;
                const QString &path = pathCopy;
                const QString &error = errorCopy;
                if (deleteBatchActive_
                    && (action == QLatin1String("unlink")
                        || action == QLatin1String("rmdir"))) {
                    --deleteRemaining_;
                    if (!success && deleteErrors_.size() < 200) {
                        deleteErrors_.append(
                            error.isEmpty()
                                ? path
                                : QStringLiteral("%1：%2").arg(path, error));
                    }
                    if (deleteSetupComplete_ && deleteRemaining_ == 0)
                        finishDeleteBatch();
                    return;
                }
                if (permissionBatchActive_ && action == QLatin1String("chmod")) {
                    --permissionRemaining_;
                    if (!success) {
                        ++permissionFailedCount_;
                        if (permissionErrors_.size() < 200) {
                            permissionErrors_.append(
                                error.isEmpty()
                                    ? path
                                    : QStringLiteral("%1：%2").arg(path, error));
                        }
                    }
                    if (permissionSetupComplete_ && permissionRemaining_ == 0)
                        finishPermissionBatch();
                    return;
                }
                if (uploadDirectoryActive_ && action == QLatin1String("mkdir")) {
                    if (uploadDirectoryCancelRequested_) {
                        clearUploadDirectoryState();
                        progressBar_->hide();
                        cancelButton_->hide();
                        setBusy(false);
                        setStatus(QStringLiteral("目录上传已取消"));
                        return;
                    }
                    if (!success) {
                        const QString message =
                            error.isEmpty()
                                ? QStringLiteral("无法创建远端目录：%1").arg(path)
                                : error;
                        clearUploadDirectoryState();
                        progressBar_->hide();
                        cancelButton_->hide();
                        setBusy(false);
                        setStatus(QStringLiteral("目录上传失败"), true);
                        showError(QStringLiteral("上传目录"), message);
                        return;
                    }
                    startUploadDirectoryNext();
                    return;
                }
                const bool moved = moveInProgress_;
                moveInProgress_ = false;
                setBusy(false);
                if (!success) {
                    if (action == QLatin1String("rename") && tree_) {
                        const QString originalName = QFileInfo(path).fileName();
                        for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
                            QTreeWidgetItem *item = tree_->topLevelItem(i);
                            if (!item
                                || item->data(0, RemotePathRole).toString() != path) {
                                continue;
                            }
                            QSignalBlocker blocker(tree_);
                            item->setText(0, originalName);
                            item->setFlags(item->flags() & ~Qt::ItemIsEditable);
                            break;
                        }
                        if (renamingSourcePath_ == path) {
                            renamingItem_ = nullptr;
                            renamingSourcePath_.clear();
                            renamingOriginalName_.clear();
                            creatingEntry_ = false;
                            creatingFile_ = false;
                        }
                    }
                    if (action == QLatin1String("mkdir"))
                        removeNewEntryPlaceholder();
                    if (moved && action == QLatin1String("rename")
                        && !moveDestinationPath_.isEmpty() && canOperate()) {
                        const QString retryDestination = moveDestinationPath_;
                        const QString message = error.isEmpty()
                            ? QStringLiteral("无法移动 %1").arg(path)
                            : error;
                        const bool retry = ZDialog::confirm(
                            this, QStringLiteral("移动失败"),
                            message + QStringLiteral("\n\n是否重试移动？"),
                            QStringLiteral("重试"));
                        if (!guard)
                            return;
                        if (retry && guard->canOperate() && guard->client_) {
                            guard->moveInProgress_ = true;
                            guard->setBusy(true);
                            guard->client_->renamePath(path, retryDestination);
                            return;
                        }
                    }
                    if (!guard)
                        return;
                    if (action == QLatin1String("rename"))
                        guard->moveDestinationPath_.clear();
                    const QString failureTitle =
                        action == QLatin1String("chmod")
                        ? QStringLiteral("修改权限失败")
                        : (moved ? QStringLiteral("移动失败")
                                 : QStringLiteral("SFTP 操作失败"));
                    guard->showError(failureTitle, error);
                    return;
                }
                if (!guard)
                    return;
                if (action == QLatin1String("mkdir"))
                    setStatus(QStringLiteral("目录已创建"));
                else if (action == QLatin1String("rename")) {
                    moveDestinationPath_.clear();
                    setStatus(moved ? QStringLiteral("已移动") : QStringLiteral("已重命名"));
                }
                else if (action == QLatin1String("chmod"))
                    setStatus(QStringLiteral("权限已修改"));
                else
                    setStatus(QStringLiteral("已删除"));
                navigate(currentPath_);
            });
    connect(client_, &SftpClient::connectionLost, this,
            [this](const QString &message) { handleConnectionLost(message); });
    connect(client_, &SftpClient::reconnectScheduled, this,
            [this](int attempt, int maxAttempts, int delayMs, const QString &reason) {
                handleReconnectScheduled(attempt, maxAttempts, delayMs, reason);
            });
    connect(client_, &SftpClient::connectionRecovered, this,
            [this](const QString &homePath) { handleConnectionRecovered(homePath); });
    connect(client_, &SftpClient::connectionClosed, this, [this](const QString &message) {
        if (closedByUser_ || shutdownRequested_)
            return;
        QPointer<SftpPanel> guard(this);
        connectionClosed_ = true;
        reconnecting_ = false;
        ready_ = false;
        const int pendingItems = pendingUploadItemCount();
        if (copyJob_) {
            copyJob_->abort();
            copyJob_->deleteLater();
            copyJob_ = nullptr;
        }
        progressBar_->hide();
        cancelButton_->hide();
        currentTransferTask_.reset();
        pendingTransferTasks_.clear();
        finishedTransferTasks_.clear();
        failedTransferTasks_.clear();
        transferRemaining_ = 0;
        transferTotal_ = 0;
        transferCancelRequested_ = false;
        transferPaused_ = false;
        transferRemovedCount_ = 0;
        if (transferQueueDialog_)
            transferQueueDialog_->close();
        transferSuccessStatus_.clear();
        directoryDownloadCancelRequested_ = false;
        uploadDirectoryCancelRequested_ = false;
        clipboardEntries_.clear();
        pendingNavigationStatus_.clear();
        requestedPath_.clear();
        clearPendingViewState();
        if (editingPath_)
            finishPathEdit();
        moveInProgress_ = false;
        moveDestinationPath_.clear();
        resolvingSymlinkPath_.clear();
        cancelDisplayRefresh();
        clearDirectoryDownloadScan();
        directoryDownloadBatch_ = false;
        directoryDownloadBatchSkipped_ = 0;
        clearUploadDirectoryState();
        uploadDirectoryBatch_ = false;
        uploadDirectoryBatchSkipped_ = 0;
        deleteBatchActive_ = false;
        deleteSetupComplete_ = false;
        deleteRemaining_ = 0;
        deleteTotalCount_ = 0;
        deleteErrors_.clear();
        permissionBatchActive_ = false;
        permissionSetupComplete_ = false;
        permissionRemaining_ = 0;
        permissionTotalCount_ = 0;
        permissionSkippedSymlinks_ = 0;
        permissionFailedCount_ = 0;
        permissionErrors_.clear();
        if (deleteScanActive_)
            progressBar_->hide();
        clearDeleteScanState();
        pendingUploads_.clear();
        navigationHistory_.clear();
        navigationIndex_ = -1;
        pendingHistoryIndex_ = -1;
        if (searchActive_)
            resetSearchState();
        const QString pendingNote = pendingItems > 0
            ? QStringLiteral("等待中的 %1 项上传已取消。").arg(pendingItems)
            : QString();
        if (!everReady_) {
            setBusy(true);
            setStatus(pendingItems > 0
                          ? QStringLiteral("连接失败，上传已取消")
                          : QStringLiteral("连接失败"),
                      true);
            QString text = message;
            if (!pendingNote.isEmpty())
                text = text.isEmpty() ? pendingNote : text + QStringLiteral("\n\n") + pendingNote;
            if (!text.isEmpty()) {
                showError(QStringLiteral("SFTP 连接失败"), text);
                if (!guard)
                    return;
            }
        } else {
            ready_ = false;
            setBusy(true);
            setStatus(pendingItems > 0
                          ? QStringLiteral("连接已断开，上传已取消")
                          : QStringLiteral("连接已断开"),
                      true);
            if (!pendingNote.isEmpty()) {
                showError(QStringLiteral("上传已取消"),
                          QStringLiteral("SFTP 连接已断开，%1").arg(pendingNote));
                if (!guard)
                    return;
            }
        }
        if (reconnectButton_) {
            reconnectButton_->setEnabled(true);
            reconnectButton_->show();
        }
    });
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            [this]() { applyTheme(); });

    setBusy(true);
    setStatus(QStringLiteral("正在连接 SFTP…"));
    QTimer::singleShot(0, this, [this]() { startConnection(); });
}

SftpPanel::~SftpPanel()
{
    shutdown();
}

void SftpPanel::shutdown()
{
    if (shutdownRequested_)
        return;
    shutdownRequested_ = true;
    closedByUser_ = true;
    ready_ = false;
    editingPath_ = false;
    moveSourcePath_.clear();
    moveSourceName_.clear();
    moveDestinationPath_.clear();
    moveSourceIsDirectory_ = false;
    renamingItem_ = nullptr;
    renamingSourcePath_.clear();
    renamingOriginalName_.clear();
    creatingEntry_ = false;
    creatingFile_ = false;

    if (qApp) {
        qApp->removeEventFilter(this);
        QObject::disconnect(qApp, nullptr, this, nullptr);
    }
    QObject::disconnect(&ThemeManager::instance(), nullptr, this, nullptr);
    if (contextMenu_) {
        contextMenu_->disconnect(this);
        contextMenu_->hide();
        contextMenu_->deleteLater();
        contextMenu_.clear();
    }
    if (tree_) {
        tree_->disconnect(this);
        if (auto *editor = activeInlineEditor_.data())
            editor->disconnect(this);
    }
    activeInlineEditor_.clear();
    if (pathEdit_)
        pathEdit_->disconnect(this);
    if (transferQueueDialog_) {
        QDialog *dialog = transferQueueDialog_.data();
        transferQueueDialog_.clear();
        if (dialog) {
            QObject::disconnect(dialog, nullptr, this, nullptr);
            QObject::disconnect(this, nullptr, dialog, nullptr);
            dialog->hide();
            dialog->deleteLater();
        }
    }
    cancelDisplayRefresh();
    if (copyJob_) {
        copyJob_->abort();
        copyJob_->deleteLater();
        copyJob_ = nullptr;
    }
    if (cancelButton_)
        cancelButton_->hide();
    if (editManager_)
        editManager_->shutdown();
    clipboardEntries_.clear();
    pendingNavigationStatus_.clear();
    clearPendingViewState();
    pendingUploads_.clear();
    clearDeleteScanState();
    clearDirectoryDownloadScan();
    clearUploadDirectoryState();
    deleteErrors_.clear();
    permissionErrors_.clear();
    permissionFailedCount_ = 0;
    pendingTransferTasks_.clear();
    finishedTransferTasks_.clear();
    failedTransferTasks_.clear();
    currentTransferTask_.reset();
    transferRemaining_ = 0;
    transferTotal_ = 0;
    uploadDirectoryPendingDirs_.clear();
    uploadDirectoryFiles_.clear();
    searchQueue_.clear();
    searchHits_.clear();
    navigationHistory_.clear();
    navigationIndex_ = -1;
    if (client_) {
        client_->disconnect(this);
        client_->stop();
    }
}

bool SftpPanel::hasPendingEdits() const
{
    return editManager_ && editManager_->hasPendingEdits();
}

int SftpPanel::pendingEditCount() const
{
    return editManager_ ? editManager_->pendingEditCount() : 0;
}

void SftpPanel::buildUi(const QString &host)
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    header_ = new QWidget(this);
    auto *headerLayout = new QHBoxLayout(header_);
    headerLayout->setContentsMargins(16, 8, 8, 6);
    headerLayout->setSpacing(2);
    auto *title = new QLabel(QStringLiteral("SFTP"), header_);
    title->setFont(uiFont(14, QFont::DemiBold));
    headerLayout->addWidget(title);
    headerLayout->addSpacing(8);
    auto *endpoint = new QLabel(header_);
    endpoint->setTextFormat(Qt::PlainText);
    endpoint->setProperty("role", "hint");
    endpoint->setText(QFontMetrics(uiFont(12)).elidedText(host, Qt::ElideMiddle, 98));
    endpoint->setToolTip(host);
    headerLayout->addWidget(endpoint);
    headerLayout->addStretch(1);

    const QSize buttonSize(28, 28);
    refreshButton_ = new IconButton(IconType::Refresh, IconButton::Variant::Normal,
                                    buttonSize, header_);
    refreshButton_->setToolTip(QStringLiteral("刷新 (F5)"));
    refreshButton_->setAccessibleName(QStringLiteral("刷新"));
    headerLayout->addWidget(refreshButton_);

    filterButton_ = new IconButton(IconType::Filter, IconButton::Variant::Normal,
                                   buttonSize, header_);
    filterButton_->setToolTip(QStringLiteral("筛选"));
    filterButton_->setAccessibleName(QStringLiteral("筛选"));
    filterButton_->setCheckable(true);
    headerLayout->addWidget(filterButton_);

    searchButton_ = new IconButton(IconType::Search, IconButton::Variant::Normal,
                                   buttonSize, header_);
    searchButton_->setToolTip(QStringLiteral("高级搜索（正则/通配符和子目录）"));
    searchButton_->setAccessibleName(QStringLiteral("高级搜索"));
    headerLayout->addWidget(searchButton_);

    newDirButton_ = new IconButton(IconType::Plus, IconButton::Variant::Normal,
                                   buttonSize, header_);
    newDirButton_->setToolTip(QStringLiteral("新建目录"));
    newDirButton_->setAccessibleName(QStringLiteral("新建目录"));
    headerLayout->addWidget(newDirButton_);

    newFileButton_ = new IconButton(IconType::File, IconButton::Variant::Normal,
                                    buttonSize, header_);
    newFileButton_->setToolTip(QStringLiteral("新建文件"));
    newFileButton_->setAccessibleName(QStringLiteral("新建文件"));
    headerLayout->addWidget(newFileButton_);

    uploadButton_ = new IconButton(IconType::Upload, IconButton::Variant::Normal,
                                   buttonSize, header_);
    uploadButton_->setToolTip(QStringLiteral("上传文件"));
    uploadButton_->setAccessibleName(QStringLiteral("上传文件"));
    headerLayout->addWidget(uploadButton_);

    uploadDirButton_ = new IconButton(IconType::UploadFolder, IconButton::Variant::Normal,
                                      buttonSize, header_);
    uploadDirButton_->setObjectName(QStringLiteral("sftpUploadDirButton"));
    uploadDirButton_->setToolTip(QStringLiteral("上传目录"));
    uploadDirButton_->setAccessibleName(QStringLiteral("上传目录"));
    headerLayout->addWidget(uploadDirButton_);

    downloadButton_ = new IconButton(IconType::Download, IconButton::Variant::Normal,
                                     buttonSize, header_);
    downloadButton_->setToolTip(QStringLiteral("下载所选文件或目录"));
    downloadButton_->setAccessibleName(QStringLiteral("下载所选文件或目录"));
    headerLayout->addWidget(downloadButton_);

    closeButton_ = new IconButton(IconType::Close, IconButton::Variant::Normal,
                                  buttonSize, header_);
    closeButton_->setToolTip(QStringLiteral("关闭 SFTP"));
    closeButton_->setAccessibleName(QStringLiteral("关闭 SFTP"));
    headerLayout->addWidget(closeButton_);
    root->addWidget(header_);

    crumbBar_ = new QWidget(this);
    crumbBar_->setObjectName(QStringLiteral("sftpPath"));
    crumbBar_->installEventFilter(this);
    crumbBar_->setFixedHeight(34);
    crumbLayout_ = new QHBoxLayout(crumbBar_);
    crumbLayout_->setContentsMargins(10, 0, 10, 5);
    crumbLayout_->setSpacing(2);
    backButton_ = new IconButton(IconType::ChevronLeft, IconButton::Variant::Normal,
                                 QSize(24, 24), crumbBar_);
    backButton_->setFocusPolicy(Qt::NoFocus);
    backButton_->setCursor(Qt::PointingHandCursor);
    backButton_->setAccessibleName(QStringLiteral("后退"));
    backButton_->setToolTip(QStringLiteral("后退 (Alt+←)"));
    backButton_->setEnabled(false);
    connect(backButton_, &QAbstractButton::clicked, this,
            [this]() { navigateHistory(-1); });
    crumbLayout_->addWidget(backButton_);
    forwardButton_ = new IconButton(IconType::ChevronRight, IconButton::Variant::Normal,
                                    QSize(24, 24), crumbBar_);
    forwardButton_->setFocusPolicy(Qt::NoFocus);
    forwardButton_->setCursor(Qt::PointingHandCursor);
    forwardButton_->setAccessibleName(QStringLiteral("前进"));
    forwardButton_->setToolTip(QStringLiteral("前进 (Alt+→)"));
    forwardButton_->setEnabled(false);
    connect(forwardButton_, &QAbstractButton::clicked, this,
            [this]() { navigateHistory(1); });
    crumbLayout_->addWidget(forwardButton_);
    openTerminalButton_ = new IconButton(IconType::Terminal, IconButton::Variant::Normal,
                                         QSize(24, 24), crumbBar_);
    openTerminalButton_->setObjectName(QStringLiteral("sftpOpenTerminalButton"));
    openTerminalButton_->setFocusPolicy(Qt::NoFocus);
    openTerminalButton_->setCursor(Qt::PointingHandCursor);
    openTerminalButton_->setAccessibleName(QStringLiteral("在当前终端切换目录"));
    openTerminalButton_->setToolTip(
        QStringLiteral("在当前终端切换目录（当前终端不可用或处于全屏程序时将在新标签页打开）"));
    openTerminalButton_->setEnabled(false);
    openTerminalButton_->hide();
    connect(openTerminalButton_, &QAbstractButton::clicked, this, [this]() {
        if (canOpenTerminal())
            emit switchTerminalDirectoryRequested(currentPath_);
    });
    bookmarkButton_ = new IconButton(IconType::Bookmark, IconButton::Variant::Normal,
                                     QSize(24, 24), crumbBar_);
    bookmarkButton_->setObjectName(QStringLiteral("sftpBookmarkButton"));
    bookmarkButton_->setFocusPolicy(Qt::NoFocus);
    bookmarkButton_->setCursor(Qt::PointingHandCursor);
    bookmarkButton_->setAccessibleName(QStringLiteral("常用目录书签"));
    bookmarkButton_->setToolTip(QStringLiteral("常用目录书签"));
    bookmarkButton_->setEnabled(false);
    bookmarkButton_->hide();
    connect(bookmarkButton_, &QAbstractButton::clicked, this,
            [this]() { showBookmarkMenu(); });
    root->addWidget(crumbBar_);

    pathEditBar_ = new QWidget(this);
    pathEditBar_->setObjectName(QStringLiteral("sftpPathEditBar"));
    pathEditBar_->setFixedHeight(34);
    auto *pathEditLayout = new QHBoxLayout(pathEditBar_);
    pathEditLayout->setContentsMargins(10, 2, 10, 4);
    pathEditLayout->setSpacing(6);
    pathEditPrompt_ = new QLabel(QStringLiteral("路径"), pathEditBar_);
    pathEditPrompt_->setObjectName(QStringLiteral("sftpPathPrompt"));
    pathEditPrompt_->setProperty("role", QStringLiteral("hint"));
    pathEditLayout->addWidget(pathEditPrompt_);
    pathEdit_ = new QLineEdit(pathEditBar_);
    pathEdit_->setObjectName(QStringLiteral("sftpPathEdit"));
    pathEdit_->setClearButtonEnabled(false);
    pathEdit_->setPlaceholderText(QStringLiteral("输入远程路径，回车跳转，Esc 取消"));
    pathEdit_->installEventFilter(this);
    pathEditPrompt_->setBuddy(pathEdit_);
    pathClearAction_ = pathEdit_->addAction(
        makeIcon(IconType::Close, theme().textSecondary, 14),
        QLineEdit::TrailingPosition);
    pathClearAction_->setToolTip(QStringLiteral("清空路径"));
    pathClearAction_->setVisible(false);
    connect(pathClearAction_, &QAction::triggered, this, [this]() {
        pathEdit_->clear();
        pathEdit_->setFocus(Qt::OtherFocusReason);
    });
    connect(pathEdit_, &QLineEdit::textChanged, this, [this](const QString &text) {
        if (pathClearAction_)
            pathClearAction_->setVisible(!text.isEmpty());
    });
    pathEditLayout->addWidget(pathEdit_, 1);
    pathEditBar_->hide();
    root->addWidget(pathEditBar_);

    pathShortcut_ = new QShortcut(QKeySequence(QStringLiteral("Ctrl+L")), this);
    pathShortcut_->setContext(Qt::WidgetWithChildrenShortcut);
    connect(pathShortcut_, &QShortcut::activated, this, [this]() { beginPathEdit(); });
    auto *refreshShortcut = new QShortcut(QKeySequence(Qt::Key_F5), this);
    refreshShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(refreshShortcut, &QShortcut::activated, this, [this]() {
        if (!QApplication::activeModalWidget() && !renamingItem_ && canOperate())
            navigate(currentPath_);
    });

    filterEdit_ = new QLineEdit(this);
    filterEdit_->setObjectName(QStringLiteral("sftpFilter"));
    filterEdit_->setPlaceholderText(QStringLiteral("按文件名筛选"));
    filterEdit_->hide();
    root->addWidget(filterEdit_);

    filterRefreshTimer_ = new QTimer(this);
    filterRefreshTimer_->setSingleShot(true);
    filterRefreshTimer_->setInterval(kSftpFilterDebounceMs);
    connect(filterRefreshTimer_, &QTimer::timeout, this, [this]() {
        if (searchActive_ || currentPath_.isEmpty() || !tree_
            || !requestedPath_.isEmpty()) {
            return;
        }
        if (busy_ && !displayRefreshOwnsBusy_)
            return;
        filterRefreshPending_ = false;
        populate(currentPath_, currentEntries_, false);
    });

    searchSummaryBar_ = new QWidget(this);
    searchSummaryBar_->setObjectName(QStringLiteral("sftpSearchSummary"));
    auto *summaryLayout = new QHBoxLayout(searchSummaryBar_);
    summaryLayout->setContentsMargins(14, 8, 12, 0);
    summaryLayout->setSpacing(8);
    searchSummaryLabel_ = new QLabel(searchSummaryBar_);
    searchSummaryLabel_->setObjectName(QStringLiteral("sftpSearchSummaryLabel"));
    searchSummaryLabel_->setTextFormat(Qt::PlainText);
    searchSummaryLabel_->setProperty("role", "hint");
    searchSummaryLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    summaryLayout->addWidget(searchSummaryLabel_, 1);
    searchReturnButton_ = new QPushButton(QStringLiteral("返回目录"), searchSummaryBar_);
    searchReturnButton_->setProperty("role", "small");
    searchReturnButton_->setAutoDefault(false);
    summaryLayout->addWidget(searchReturnButton_);
    searchSummaryBar_->hide();
    root->addWidget(searchSummaryBar_);

    tree_ = new QTreeWidget(this);
    tree_->setObjectName(QStringLiteral("sftpList"));
    tree_->setColumnCount(4);
    tree_->setHeaderHidden(true);
    tree_->setRootIsDecorated(false);
    tree_->setIndentation(0);
    tree_->setUniformRowHeights(true);
    tree_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    tree_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    tree_->setFocusPolicy(Qt::StrongFocus);
    tree_->setAcceptDrops(false);
    tree_->viewport()->setAcceptDrops(true);
    tree_->installEventFilter(this);
    tree_->viewport()->installEventFilter(this);
    tree_->header()->setStretchLastSection(false);
    tree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    tree_->header()->setSectionResizeMode(1, QHeaderView::Fixed);
    tree_->header()->setSectionResizeMode(2, QHeaderView::Fixed);
    tree_->header()->setSectionResizeMode(3, QHeaderView::Fixed);
    tree_->setIconSize(QSize(18, 18));
    tree_->setColumnWidth(1, 82);
    tree_->setColumnWidth(2, 148);
    tree_->setColumnWidth(3, 96);
    root->addWidget(tree_, 1);

    auto *footer = new QWidget(this);
    footer->setObjectName(QStringLiteral("sftpFooter"));
    auto *footerLayout = new QHBoxLayout(footer);
    footerLayout->setContentsMargins(16, 9, 16, 9);
    footerLayout->setSpacing(8);
    statusLabel_ = new QLabel(footer);
    statusLabel_->setTextFormat(Qt::PlainText);
    statusLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    statusLabel_->setObjectName(QStringLiteral("sftpStatus"));
    footerLayout->addWidget(statusLabel_, 1);
    loadMoreButton_ = new QPushButton(QStringLiteral("加载更多"), footer);
    loadMoreButton_->setObjectName(QStringLiteral("sftpLoadMoreButton"));
    loadMoreButton_->setProperty("role", "small");
    loadMoreButton_->setFixedHeight(24);
    loadMoreButton_->setFocusPolicy(Qt::NoFocus);
    loadMoreButton_->setCursor(Qt::PointingHandCursor);
    loadMoreButton_->setAccessibleName(QStringLiteral("加载更多目录条目"));
    loadMoreButton_->hide();
    footerLayout->addWidget(loadMoreButton_);
    reconnectButton_ = new QPushButton(QStringLiteral("重新连接"), footer);
    reconnectButton_->setObjectName(QStringLiteral("sftpReconnectButton"));
    reconnectButton_->setProperty("role", "small");
    reconnectButton_->setFixedHeight(24);
    reconnectButton_->setFocusPolicy(Qt::NoFocus);
    reconnectButton_->setCursor(Qt::PointingHandCursor);
    reconnectButton_->setAccessibleName(QStringLiteral("重新连接 SFTP"));
    reconnectButton_->hide();
    footerLayout->addWidget(reconnectButton_);
    retryFailedButton_ = new QPushButton(footer);
    retryFailedButton_->setObjectName(QStringLiteral("sftpRetryFailedButton"));
    retryFailedButton_->setProperty("role", "small");
    retryFailedButton_->setFixedHeight(24);
    retryFailedButton_->setFocusPolicy(Qt::NoFocus);
    retryFailedButton_->setCursor(Qt::PointingHandCursor);
    retryFailedButton_->hide();
    footerLayout->addWidget(retryFailedButton_);
    queueButton_ = new QPushButton(QStringLiteral("队列"), footer);
    queueButton_->setObjectName(QStringLiteral("sftpQueueButton"));
    queueButton_->setProperty("role", "small");
    queueButton_->setFixedHeight(24);
    queueButton_->setFocusPolicy(Qt::NoFocus);
    queueButton_->setCursor(Qt::PointingHandCursor);
    queueButton_->setAccessibleName(QStringLiteral("打开传输队列"));
    queueButton_->hide();
    footerLayout->addWidget(queueButton_);
    pauseButton_ = new QPushButton(QStringLiteral("暂停"), footer);
    pauseButton_->setObjectName(QStringLiteral("sftpPauseButton"));
    pauseButton_->setProperty("role", "small");
    pauseButton_->setFixedHeight(24);
    pauseButton_->setFocusPolicy(Qt::NoFocus);
    pauseButton_->setCursor(Qt::PointingHandCursor);
    pauseButton_->setToolTip(QStringLiteral("当前文件完成后暂停队列"));
    pauseButton_->setAccessibleName(QStringLiteral("暂停传输队列"));
    pauseButton_->hide();
    footerLayout->addWidget(pauseButton_);
    progressBar_ = new QProgressBar(footer);
    progressBar_->setObjectName(QStringLiteral("sftpProgress"));
    progressBar_->setTextVisible(false);
    progressBar_->setFixedWidth(100);
    progressBar_->setFixedHeight(4);
    progressBar_->hide();
    footerLayout->addWidget(progressBar_);
    cancelButton_ = new QPushButton(QStringLiteral("取消"), footer);
    cancelButton_->setObjectName(QStringLiteral("sftpCancelButton"));
    cancelButton_->setProperty("role", "small");
    cancelButton_->setFixedHeight(24);
    cancelButton_->setFocusPolicy(Qt::NoFocus);
    cancelButton_->setCursor(Qt::PointingHandCursor);
    cancelButton_->setToolTip(QStringLiteral("取消当前传输"));
    cancelButton_->setAccessibleName(QStringLiteral("取消当前传输"));
    cancelButton_->hide();
    footerLayout->addWidget(cancelButton_);
    root->addWidget(footer);

    connect(refreshButton_, &QAbstractButton::clicked, this,
            [this]() { if (ready_ && !busy_) navigate(currentPath_); });
    connect(filterButton_, &QAbstractButton::toggled, this, [this](bool checked) {
        filterEdit_->setVisible(checked);
        if (checked) {
            filterEdit_->setFocus();
        } else {
            filterEdit_->clear();
            filterText_.clear();
        }
    });
    connect(filterEdit_, &QLineEdit::textChanged, this, [this](const QString &text) {
        filterText_ = text.trimmed();
        if (searchActive_ || currentPath_.isEmpty() || !requestedPath_.isEmpty())
            return;
        if (busy_ && !displayRefreshOwnsBusy_) {
            filterRefreshPending_ = true;
            displayRefreshActive_ = true;
            ++displayGeneration_;
            updateLoadMoreButton();
            return;
        }
        filterRefreshPending_ = true;
        ++displayGeneration_;
        displayRefreshActive_ = true;
        updateLoadMoreButton();
        if (filterRefreshTimer_)
            filterRefreshTimer_->start();
    });
    connect(searchButton_, &QAbstractButton::clicked, this, [this]() { openAdvancedSearch(); });
    connect(cancelButton_, &QPushButton::clicked, this, [this]() { cancelActiveTransfers(); });
    connect(loadMoreButton_, &QPushButton::clicked, this, [this]() { renderNextPage(); });
    connect(reconnectButton_, &QPushButton::clicked, this, [this]() { manualReconnect(); });
    connect(retryFailedButton_, &QPushButton::clicked, this,
            [this]() { showFailedTransfersMenu(); });
    connect(queueButton_, &QPushButton::clicked, this,
            [this]() { showTransferQueueDialog(); });
    connect(pauseButton_, &QPushButton::clicked, this,
            [this]() { setTransferPaused(!transferPaused_); });
    connect(searchReturnButton_, &QPushButton::clicked, this, [this]() { stopOrLeaveSearch(); });
    connect(newDirButton_, &QAbstractButton::clicked, this, [this]() { createDirectory(); });
    connect(newFileButton_, &QAbstractButton::clicked, this, [this]() { createFile(); });
    connect(uploadButton_, &QAbstractButton::clicked, this, [this]() { uploadFiles(); });
    connect(uploadDirButton_, &QAbstractButton::clicked, this,
            [this]() { uploadDirectory(); });
    connect(downloadButton_, &QAbstractButton::clicked, this, [this]() {
        QList<EntrySelection> entries;
        for (const QTreeWidgetItem *item : tree_->selectedItems()) {
            if (!item->data(0, IsParentRole).toBool()
                && !item->data(0, IsNewEntryRole).toBool())
                entries.append(entrySelection(*item));
        }
        downloadItems(std::move(entries));
    });
    connect(closeButton_, &QAbstractButton::clicked, this,
            [this]() { requestUserClose(); });
    connect(tree_, &QTreeWidget::itemDoubleClicked, this,
            [this](QTreeWidgetItem *item, int) {
                activateItem(item);
            });
    connect(tree_, &QTreeWidget::itemChanged, this,
            [this](QTreeWidgetItem *item, int column) {
                commitInlineRename(item, column);
            });
    connect(tree_, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        if (!canOperate())
            return;
        QTreeWidgetItem *item = tree_->itemAt(pos);
        const bool validItem =
            item && !item->data(0, IsParentRole).toBool()
            && !item->data(0, IsNewEntryRole).toBool();
        const bool canPaste = !clipboardEntries_.isEmpty() && !searchActive_;
        if (validItem && !tree_->selectedItems().contains(item)) {
            tree_->clearSelection();
            item->setSelected(true);
            tree_->setCurrentItem(item);
        }
        QList<EntrySelection> selectedEntries;
        if (validItem)
            selectedEntries = this->selectedEntries();
        const EntrySelection entry = validItem ? entrySelection(*item) : EntrySelection();
        const bool multipleSelected = selectedEntries.size() > 1;
        if (contextMenu_) {
            contextMenu_->disconnect(this);
            contextMenu_->hide();
            contextMenu_->deleteLater();
            contextMenu_.clear();
        }
        auto *menu = new QMenu(this);
        contextMenu_ = menu;
        const Theme &t = theme();
        if (validItem) {
            QAction *download = menu->addAction(
                makeIcon(IconType::Download, t.textSecondary, 16),
                multipleSelected
                    ? QStringLiteral("下载所选 (%1)").arg(selectedEntries.size())
                    : (entry.directory ? QStringLiteral("下载目录…") : QStringLiteral("下载")));
            if (multipleSelected) {
                connect(download, &QAction::triggered, this,
                        [this, selectedEntries]() { downloadItems(selectedEntries); });
            } else {
                connect(download, &QAction::triggered, this,
                        [this, entry]() { downloadItems({entry}); });
            }
            if (!multipleSelected && entry.isRegularFile && !entry.isSymlink
                && editManager_) {
                QAction *edit = menu->addAction(
                    makeIcon(IconType::Edit, t.textSecondary, 16),
                    QStringLiteral("编辑"));
                connect(edit, &QAction::triggered, this, [this, entry]() {
                    editManager_->editFile(entry.remotePath,
                                           static_cast<quint64>(qMax<qint64>(0, entry.size)),
                                           entry.mtime);
                });
            }
            if (!searchActive_ && !multipleSelected) {
                QAction *rename = menu->addAction(makeIcon(IconType::Edit, t.textSecondary, 16),
                                                 QStringLiteral("重命名"));
                connect(rename, &QAction::triggered, this,
                        [this, entry]() { renameItem(entry); });
                QAction *move = menu->addAction(makeIcon(IconType::Folder, t.textSecondary, 16),
                                                QStringLiteral("移动到…"));
                connect(move, &QAction::triggered, this, [this, entry]() {
                    QTimer::singleShot(0, this, [this, entry]() {
                        beginPathEdit(true, entry.remotePath, entry.directory);
                    });
                });
            }
            if (!searchActive_) {
                QList<EntrySelection> permissionTargets;
                if (multipleSelected) {
                    for (const EntrySelection &selected : selectedEntries) {
                        if (!selected.isSymlink && !selected.remotePath.isEmpty())
                            permissionTargets.append(selected);
                    }
                } else if (!entry.isSymlink && !entry.remotePath.isEmpty()) {
                    permissionTargets.append(entry);
                }
                if (!permissionTargets.isEmpty()) {
                    QAction *permissions = menu->addAction(
                        makeIcon(IconType::Lock, t.textSecondary, 16),
                        multipleSelected
                            ? QStringLiteral("修改权限… (%1)").arg(permissionTargets.size())
                            : QStringLiteral("修改权限…"));
                    const QList<EntrySelection> permissionEntries =
                        multipleSelected ? selectedEntries : permissionTargets;
                    connect(permissions, &QAction::triggered, this,
                            [this, permissionEntries]() {
                                QTimer::singleShot(0, this, [this, permissionEntries]() {
                                    changePermissions(permissionEntries);
                                });
                            });
                }
            }
            QAction *copy = menu->addAction(
                makeIcon(IconType::Copy, t.textSecondary, 16),
                multipleSelected ? QStringLiteral("复制所选 (%1)").arg(selectedEntries.size())
                                 : QStringLiteral("复制"));
            connect(copy, &QAction::triggered, this,
                    [this, selectedEntries]() { copyEntries(selectedEntries); });
            QAction *copyPath = menu->addAction(
                makeIcon(IconType::Copy, t.textSecondary, 16),
                multipleSelected
                    ? QStringLiteral("复制路径 (%1)").arg(selectedEntries.size())
                    : QStringLiteral("复制路径"));
            connect(copyPath, &QAction::triggered, this,
                    [this, selectedEntries]() {
                        QStringList paths;
                        paths.reserve(selectedEntries.size());
                        for (const EntrySelection &selected : selectedEntries)
                            paths.append(selected.remotePath);
                        copyRemotePaths(paths);
                    });
        } else if (!currentPath_.isEmpty()) {
            QAction *copyCurrentPath = menu->addAction(
                makeIcon(IconType::Copy, t.textSecondary, 16),
                QStringLiteral("复制当前路径"));
            connect(copyCurrentPath, &QAction::triggered, this,
                    [this]() { copyRemotePaths({currentPath_}); });
        }
        if (!currentPath_.isEmpty()) {
            QAction *switchTerminalDir = menu->addAction(
                makeIcon(IconType::Terminal, t.textSecondary, 16),
                QStringLiteral("在当前终端切换目录"));
            switchTerminalDir->setEnabled(canOpenTerminal());
            connect(switchTerminalDir, &QAction::triggered, this,
                    [this]() {
                        if (canOpenTerminal())
                            emit switchTerminalDirectoryRequested(currentPath_);
                    });
            QAction *openTerminal = menu->addAction(
                makeIcon(IconType::Terminal, t.textSecondary, 16),
                QStringLiteral("在新标签页终端中打开当前目录"));
            openTerminal->setEnabled(canOpenTerminal());
            connect(openTerminal, &QAction::triggered, this,
                    [this]() {
                        if (canOpenTerminal())
                            emit openTerminalRequested(currentPath_);
                    });
        }
        if (canPaste) {
            QAction *paste = menu->addAction(makeIcon(IconType::Paste, t.textSecondary, 16),
                                             QStringLiteral("粘贴"));
            connect(paste, &QAction::triggered, this, [this]() {
                QTimer::singleShot(0, this, [this]() { pasteClipboard(); });
            });
        }
        if (validItem) {
            QAction *remove = menu->addAction(
                makeIcon(IconType::Trash, t.textSecondary, 16),
                multipleSelected
                    ? QStringLiteral("删除所选 (%1)").arg(selectedEntries.size())
                    : QStringLiteral("删除"));
            if (multipleSelected) {
                connect(remove, &QAction::triggered, this,
                        [this, selectedEntries]() { deleteItems(selectedEntries); });
            } else {
                connect(remove, &QAction::triggered, this,
                        [this, entry]() { deleteItems({entry}); });
            }
        }
        if (!menu->actions().isEmpty())
            menu->addSeparator();
        appendSortMenu(menu);
        menu->popup(tree_->viewport()->mapToGlobal(pos));
    });
}

void SftpPanel::applyTheme()
{
    const Theme &t = theme();
    const QString style = QStringLiteral(
        "QWidget#sftpPanel { background: %1; border-left: 1px solid %2; }\n"
        "QWidget#sftpPath { border-bottom: 1px solid %2; }\n"
        "QWidget#sftpPathEditBar { border-bottom: 1px solid %2; }\n"
        "QLineEdit#sftpPathEdit { padding: 2px 6px; min-height: 0; }\n"
        "QWidget#sftpFooter { border-top: 1px solid %2; }\n"
        "QPushButton#sftpCrumb[current=\"true\"] { color: %4; font-weight: 600; }\n"
        "QPushButton#sftpCrumb { background: transparent; border: none; color: %3; padding: 2px 5px;"
        " min-height: 0; font-size: 12px; }\n"
        "QPushButton#sftpCrumb:hover { color: %4; background: %5; border-radius: 4px; }\n"
        "QLineEdit#sftpFilter { margin: 8px 12px 0 12px; }\n"
        "QTreeWidget#sftpList { background: transparent; border: none; padding: 6px 8px; color: %4; font-size: 13px; outline: 0; }\n"
        "QTreeWidget#sftpList::item { padding: 6px; border-radius: 4px; }\n"
        "QTreeWidget#sftpList::item:hover { background: %5; }\n"
        "QTreeWidget#sftpList::item:selected { background: %7; color: %4; }\n"
        "QTreeWidget#sftpList QLineEdit { background: %1; color: %4; border: 1px solid %8;"
        " border-radius: 3px; padding: 1px 4px; min-height: 0; font-size: 13px; }\n"
        "QLabel#sftpStatus { color: %6; font-size: 12px; }\n"
        "QProgressBar#sftpProgress { border: none; background: %2; border-radius: 3px; }\n"
        "QProgressBar#sftpProgress::chunk { background: %8; border-radius: 3px; }\n")
        .arg(t.panelBg.name(), t.border.name(), t.textSecondary.name(), t.textPrimary.name(),
             t.hoverBg.name())
        .arg(t.textMuted.name(), t.activeBg.name(), t.accent.name());
    setStyleSheet(style);
    if (pathClearAction_)
        pathClearAction_->setIcon(makeIcon(IconType::Close, t.textSecondary, 14));
    if (!currentPath_.isEmpty())
        updateBreadcrumb();
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        auto *item = tree_->topLevelItem(i);
        item->setIcon(0, iconForEntry(item->data(0, IsDirectoryRole).toBool(),
                                      item->data(0, IsSymlinkRole).toBool()));
        for (int column = 1; column < 4; ++column)
            item->setForeground(column, t.textMuted);
    }
}

void SftpPanel::startConnection()
{
    if (closedByUser_ || shutdownRequested_ || !client_)
        return;
    QString error;
    if (!client_->start(&error)) {
        connectionClosed_ = true;
        const int pendingItems = pendingUploadItemCount();
        pendingUploads_.clear();
        setBusy(true);
        setStatus(pendingItems > 0
                      ? QStringLiteral("连接失败，上传已取消")
                      : QStringLiteral("连接失败"),
                  true);
        QString message = error;
        if (pendingItems > 0) {
            const QString note =
                QStringLiteral("等待中的 %1 项上传已取消。").arg(pendingItems);
            message = message.isEmpty() ? note : message + QStringLiteral("\n\n") + note;
        }
        if (!message.isEmpty())
            showError(QStringLiteral("SFTP 连接失败"), message);
    }
}

void SftpPanel::navigate(const QString &path)
{
    if (!canOperate())
        return;
    cancelDisplayRefresh();
    if (editingPath_)
        finishPathEdit();
    const QString target = normalizedRemotePath(path);
    if (!searchActive_ && !target.isEmpty() && target == currentPath_ && tree_) {
        captureCurrentViewState(target);
    } else {
        clearPendingViewState();
    }
    if (searchActive_)
        resetSearchState();
    requestedPath_ = target;
    setBusy(true);
    setStatus(QStringLiteral("读取目录…"));
    client_->listDirectory(requestedPath_, false);
}

void SftpPanel::activateItem(QTreeWidgetItem *item)
{
    if (!item || !canOperate())
        return;
    if (item->data(0, IsNewEntryRole).toBool())
        return;
    if (item->data(0, IsParentRole).toBool()) {
        navigate(parentRemotePath(currentPath_));
        return;
    }
    const QString remotePath = item->data(0, RemotePathRole).toString();
    if (remotePath.isEmpty())
        return;
    if (item->data(0, IsDirectoryRole).toBool()) {
        navigate(remotePath);
        return;
    }
    if (item->data(0, IsSymlinkRole).toBool()) {
        if (!client_ || !resolvingSymlinkPath_.isEmpty())
            return;
        resolvingSymlinkPath_ = remotePath;
        setBusy(true);
        setStatus(QStringLiteral("正在解析符号链接…"));
        client_->resolveSymlink(remotePath);
        return;
    }
    downloadItems({entrySelection(*item)});
}

QTreeWidgetItem *SftpPanel::findItemForRemotePath(const QString &remotePath)
{
    if (!tree_)
        return nullptr;
    auto findRendered = [this, &remotePath]() -> QTreeWidgetItem * {
        for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
            QTreeWidgetItem *item = tree_->topLevelItem(i);
            if (item && item->data(0, RemotePathRole).toString() == remotePath)
                return item;
        }
        return nullptr;
    };
    if (QTreeWidgetItem *found = findRendered())
        return found;

    int targetIndex = -1;
    if (displayShowsSearch_) {
        for (int i = 0; i < searchHits_.size(); ++i) {
            if (searchHits_.at(i).remotePath == remotePath) {
                targetIndex = i;
                break;
            }
        }
    } else {
        for (int i = 0; i < displayEntries_.size(); ++i) {
            if (joinRemotePath(displayPath_, displayEntries_.at(i).name) == remotePath) {
                targetIndex = i;
                break;
            }
        }
    }
    if (targetIndex < 0)
        return nullptr;
    const int total = displayShowsSearch_ ? searchHits_.size() : displayEntries_.size();
    while (renderedEntryCount_ <= targetIndex && renderedEntryCount_ < total) {
        const int before = renderedEntryCount_;
        renderNextPage();
        if (renderedEntryCount_ == before)
            break;
    }
    return findRendered();
}

void SftpPanel::collectCurrentRemoteEntryNames(QSet<QString> *files,
                                               QSet<QString> *directories) const
{
    if (!currentEntries_)
        return;
    for (const SftpEntry &entry : *currentEntries_) {
        if (entry.isDirectory) {
            if (directories)
                directories->insert(entry.name);
        } else if (files) {
            files->insert(entry.name);
        }
    }
}

bool SftpPanel::currentDirectoryHasEntry(const QString &name,
                                         const QString &exceptName) const
{
    if (!currentEntries_)
        return false;
    for (const SftpEntry &entry : *currentEntries_) {
        if (!exceptName.isEmpty() && entry.name == exceptName)
            continue;
        if (entry.name == name)
            return true;
    }
    return false;
}

void SftpPanel::clearPendingViewState()
{
    pendingViewRestore_ = false;
    pendingViewPath_.clear();
    pendingSelectedPaths_.clear();
    pendingCurrentPath_.clear();
    pendingScrollValue_ = 0;
}

void SftpPanel::navigateHistory(int delta)
{
    if (!canOperate() || delta == 0 || navigationHistory_.isEmpty()
        || navigationIndex_ < 0) {
        return;
    }
    const int target = navigationIndex_ + delta;
    if (target < 0 || target >= navigationHistory_.size())
        return;
    pendingHistoryIndex_ = target;
    navigate(navigationHistory_.at(target));
}

void SftpPanel::populate(const QString &path,
                         const std::shared_ptr<const QVector<SftpEntry>> &entries,
                         bool holdBusy)
{
    if (!tree_)
        return;
    if (filterRefreshTimer_)
        filterRefreshTimer_->stop();
    filterRefreshPending_ = false;
    if (currentEntries_.get() != entries.get())
        currentEntries_ = entries;
    const quint64 generation = ++displayGeneration_;
    displayRefreshActive_ = true;

    // Listings already hold busy; interactive sort/filter refreshes acquire it
    // and keep the filter editor enabled until the current generation applies.
    if (holdBusy) {
        displayRefreshOwnsBusy_ = false;
        displayRefreshReleasesBusy_ = true;
    } else if (!busy_ && !displayRefreshOwnsBusy_) {
        displayRefreshOwnsBusy_ = true;
        displayRefreshReleasesBusy_ = true;
        setBusy(true);
    } else if (displayRefreshOwnsBusy_) {
        displayRefreshReleasesBusy_ = true;
    } else {
        displayRefreshReleasesBusy_ = false;
    }
    updateLoadMoreButton();

    const QString needle = filterText_.trimmed();
    const bool directoriesFirst = directoriesFirst_;
    const SortColumn sortColumn = sortColumn_;
    const bool sortAscending = sortAscending_;
    auto *watcher = new QFutureWatcher<QVector<SftpEntry>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, path, generation]() {
                watcher->deleteLater();
                if (generation != displayGeneration_)
                    return;
                if (closedByUser_ || shutdownRequested_)
                    return;
                QVector<SftpEntry> sorted = watcher->result();
                applyDisplayResult(path, std::move(sorted));
            });
    watcher->setFuture(QtConcurrent::run(
        [entries, needle, directoriesFirst, sortColumn, sortAscending]() {
            if (!entries)
                return QVector<SftpEntry>();
            QVector<SftpEntry> filtered;
            filtered.reserve(entries->size());
            for (const SftpEntry &entry : *entries) {
                if (needle.isEmpty()
                    || entry.name.contains(needle, Qt::CaseInsensitive)) {
                    filtered.append(entry);
                }
            }
            std::sort(filtered.begin(), filtered.end(),
                      [directoriesFirst, sortColumn, sortAscending](
                          const SftpEntry &a, const SftpEntry &b) {
                          if (directoriesFirst && a.isDirectory != b.isDirectory)
                              return a.isDirectory;
                          int order = 0;
                          switch (sortColumn) {
                          case SortColumn::Name:
                              order = a.name.compare(b.name, Qt::CaseInsensitive);
                              break;
                          case SortColumn::Size:
                              order = a.size < b.size
                                  ? -1
                                  : (a.size > b.size ? 1 : 0);
                              break;
                          case SortColumn::Modified:
                              order = a.mtime < b.mtime
                                  ? -1
                                  : (a.mtime > b.mtime ? 1 : 0);
                              break;
                          }
                          if (order == 0)
                              order = a.name.compare(b.name, Qt::CaseInsensitive);
                          return sortAscending ? order < 0 : order > 0;
                      });
            return filtered;
        }));
}

void SftpPanel::applyDisplayResult(const QString &path, QVector<SftpEntry> entries)
{
    if (!tree_)
        return;
    renamingItem_ = nullptr;
    renamingSourcePath_.clear();
    renamingOriginalName_.clear();
    creatingEntry_ = false;
    creatingFile_ = false;
    const QString normalized = normalizedRemotePath(path);
    if (!(pendingViewRestore_ && pendingViewPath_ == normalized)
        && displayPath_ == path) {
        captureCurrentViewState(path);
    }
    tree_->clear();
    auto *parent = new QTreeWidgetItem(tree_);
    parent->setText(0, QStringLiteral("上一级"));
    parent->setIcon(0, iconForEntry(true, false));
    parent->setData(0, IsParentRole, true);
    parent->setData(0, IsDirectoryRole, true);
    parent->setToolTip(0, QStringLiteral("上一级"));
    parent->setHidden(!filterText_.isEmpty() || currentPath_ == QLatin1String("/"));

    displayPath_ = path;
    displayEntries_ = std::move(entries);
    displayShowsSearch_ = false;
    renderedEntryCount_ = 0;
    displayRefreshActive_ = false;
    renderNextPage();
    if (pendingViewRestore_ && pendingViewPath_ == normalized)
        restorePendingViewState();
    else if (filterText_.isEmpty())
        tree_->scrollToTop();
    clearPendingViewState();

    const bool releaseBusy = displayRefreshReleasesBusy_;
    displayRefreshOwnsBusy_ = false;
    displayRefreshReleasesBusy_ = false;
    if (releaseBusy)
        setBusy(false);
    else if (busy_)
        setBusy(true);
    updateLoadMoreButton();
}

void SftpPanel::renderNextPage()
{
    if (!tree_ || (!displayShowsSearch_ && displayPath_.isEmpty()))
        return;
    const int total = displayShowsSearch_ ? searchHits_.size()
                                          : displayEntries_.size();
    const int end = qMin(renderedEntryCount_ + kSftpDisplayPageSize,
                         total);
    if (end > renderedEntryCount_) {
        tree_->setUpdatesEnabled(false);
        for (; renderedEntryCount_ < end; ++renderedEntryCount_) {
            if (displayShowsSearch_) {
                const SearchHit &hit = searchHits_.at(renderedEntryCount_);
                addEntryItem(hit.relativePath, hit.entry, hit.remotePath);
            } else {
                const SftpEntry &entry = displayEntries_.at(renderedEntryCount_);
                addEntryItem(entry.name, entry,
                             joinRemotePath(displayPath_, entry.name));
            }
        }
        tree_->setUpdatesEnabled(true);
    }
    updateLoadMoreButton();
}

void SftpPanel::renderAllEntries()
{
    if (!tree_ || (!displayShowsSearch_ && displayPath_.isEmpty()))
        return;
    for (;;) {
        const int total = displayShowsSearch_ ? searchHits_.size()
                                              : displayEntries_.size();
        if (renderedEntryCount_ >= total)
            break;
        const int before = renderedEntryCount_;
        renderNextPage();
        if (renderedEntryCount_ == before)
            break;
    }
}

void SftpPanel::updateLoadMoreButton()
{
    if (!loadMoreButton_)
        return;
    const int total = displayShowsSearch_ ? searchHits_.size()
                                          : displayEntries_.size();
    const int remaining = total - renderedEntryCount_;
    const bool visible = displayShowsSearch_
        ? searchActive_ && !searchRunning_ && !displayRefreshActive_ && !busy_
            && remaining > 0
        : !searchActive_ && !displayRefreshActive_ && !busy_ && remaining > 0
            && !displayPath_.isEmpty() && displayPath_ == currentPath_;
    loadMoreButton_->setVisible(visible);
    if (!visible)
        return;
    loadMoreButton_->setText(
        QStringLiteral("加载更多（剩余 %1 项）").arg(remaining));
    loadMoreButton_->setEnabled(true);
}

void SftpPanel::captureCurrentViewState(const QString &path)
{
    if (!tree_)
        return;
    pendingViewRestore_ = true;
    pendingViewPath_ = normalizedRemotePath(path);
    pendingSelectedPaths_.clear();
    pendingCurrentPath_.clear();
    pendingScrollValue_ =
        tree_->verticalScrollBar() ? tree_->verticalScrollBar()->value() : 0;
    QTreeWidgetItem *current = tree_->currentItem();
    if (current && !current->data(0, IsParentRole).toBool()
        && !current->data(0, IsNewEntryRole).toBool()) {
        pendingCurrentPath_ = current->data(0, RemotePathRole).toString();
    }
    for (QTreeWidgetItem *item : tree_->selectedItems()) {
        if (!item || item->data(0, IsParentRole).toBool()
            || item->data(0, IsNewEntryRole).toBool()) {
            continue;
        }
        const QString remotePath = item->data(0, RemotePathRole).toString();
        if (!remotePath.isEmpty())
            pendingSelectedPaths_.append(remotePath);
    }
}

void SftpPanel::restorePendingViewState()
{
    if (!tree_ || !pendingViewRestore_
        || pendingViewPath_ != normalizedRemotePath(currentPath_)) {
        return;
    }
    const int total = displayShowsSearch_ ? searchHits_.size() : displayEntries_.size();
    QSet<QString> pendingSelected;
    for (const QString &path : pendingSelectedPaths_)
        pendingSelected.insert(path);
    int targetCount = qMin(renderedEntryCount_, total);
    if (displayShowsSearch_) {
        for (int i = 0; i < searchHits_.size(); ++i) {
            const QString &path = searchHits_.at(i).remotePath;
            if ((!pendingCurrentPath_.isEmpty() && path == pendingCurrentPath_)
                || pendingSelected.contains(path)) {
                targetCount = qMax(targetCount, qMin(i + 1, total));
            }
        }
    } else {
        for (int i = 0; i < displayEntries_.size(); ++i) {
            const QString path =
                joinRemotePath(displayPath_, displayEntries_.at(i).name);
            if ((!pendingCurrentPath_.isEmpty() && path == pendingCurrentPath_)
                || pendingSelected.contains(path)) {
                targetCount = qMax(targetCount, qMin(i + 1, total));
            }
        }
    }
    while (renderedEntryCount_ < targetCount) {
        const int before = renderedEntryCount_;
        renderNextPage();
        if (renderedEntryCount_ == before)
            break;
    }

    QTreeWidgetItem *current = nullptr;
    QList<QTreeWidgetItem *> selectedItems;
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        QTreeWidgetItem *item = tree_->topLevelItem(i);
        if (!item || item->data(0, IsParentRole).toBool()
            || item->data(0, IsNewEntryRole).toBool()) {
            continue;
        }
        const QString remotePath = item->data(0, RemotePathRole).toString();
        if (pendingSelected.contains(remotePath))
            selectedItems.append(item);
        if (!pendingCurrentPath_.isEmpty() && remotePath == pendingCurrentPath_)
            current = item;
    }
    {
        QSignalBlocker blocker(tree_);
        std::unique_ptr<QSignalBlocker> selectionBlocker;
        if (QItemSelectionModel *selection = tree_->selectionModel())
            selectionBlocker = std::make_unique<QSignalBlocker>(selection);
        if (current)
            tree_->setCurrentItem(current, 0, QItemSelectionModel::NoUpdate);
        for (QTreeWidgetItem *item : selectedItems)
            item->setSelected(true);
    }
    if (QScrollBar *bar = tree_->verticalScrollBar()) {
        bar->setValue(qBound(bar->minimum(), pendingScrollValue_, bar->maximum()));
    }
}

void SftpPanel::cancelDisplayRefresh()
{
    ++displayGeneration_;
    displayRefreshActive_ = false;
    displayRefreshOwnsBusy_ = false;
    displayRefreshReleasesBusy_ = false;
    filterRefreshPending_ = false;
    if (filterRefreshTimer_)
        filterRefreshTimer_->stop();
    if (loadMoreButton_)
        loadMoreButton_->hide();
}

void SftpPanel::applySftpSettings(const SftpSettings &settings)
{
    const bool previous = applyingSftpSettings_;
    applyingSftpSettings_ = true;
    if (settings.sortField == QLatin1String("size"))
        sortColumn_ = SortColumn::Size;
    else if (settings.sortField == QLatin1String("modified"))
        sortColumn_ = SortColumn::Modified;
    else
        sortColumn_ = SortColumn::Name;
    sortAscending_ = settings.sortAscending;
    directoriesFirst_ = settings.directoriesFirst;
    searchLimits_.maxDirectories = qBound(1, settings.searchMaxDirectories,
                                          kSftpSearchDirectoriesLimit);
    searchLimits_.maxEntries = qBound(1, settings.searchMaxEntries,
                                      kSftpSearchEntriesLimit);
    searchLimits_.maxResults = qBound(1, settings.searchMaxResults,
                                      kSftpSearchResultsLimit);
    bookmarks_.clear();
    for (const QString &path : settings.bookmarks) {
        if (!isValidSessionRemoteDirectory(path) || bookmarks_.contains(path))
            continue;
        bookmarks_.append(path);
        if (bookmarks_.size() >= kSftpBookmarksLimit)
            break;
    }
    if (!renamingItem_)
        applySort();
    applyingSftpSettings_ = previous;
}

bool SftpPanel::canReuseEndpoint(const SftpLaunchSpec &spec) const
{
    if (spec_.useSystemSftp != spec.useSystemSftp
        || spec_.profile.host != spec.profile.host
        || spec_.profile.user != spec.profile.user
        || spec_.profile.port != spec.profile.port
        || spec_.jumpHosts.size() != spec.jumpHosts.size()) {
        return false;
    }
    for (int i = 0; i < spec_.jumpHosts.size(); ++i) {
        const JumpHost &oldJump = spec_.jumpHosts.at(i);
        const JumpHost &newJump = spec.jumpHosts.at(i);
        if (oldJump.id != newJump.id || oldJump.host != newJump.host
            || oldJump.user != newJump.user || oldJump.port != newJump.port) {
            return false;
        }
    }
    return true;
}

void SftpPanel::updateLaunchSpec(const SftpLaunchSpec &spec)
{
    const bool retryClosed = connectionClosed_ && !closedByUser_ && !shutdownRequested_;
    spec_ = spec;
    if (!client_)
        return;
    client_->updateLaunchSpec(spec);
    if (!retryClosed)
        return;
    connectionClosed_ = false;
    reconnecting_ = true;
    setBusy(true);
    setStatus(QStringLiteral("正在重新连接 SFTP…"));
    QString error;
    if (!client_->reconnect(&error)) {
        connectionClosed_ = true;
        reconnecting_ = false;
        setStatus(QStringLiteral("重新连接 SFTP 失败"), true);
        if (!error.isEmpty() && statusLabel_)
            statusLabel_->setToolTip(error);
    }
}

void SftpPanel::openRemoteDirectory(const QString &remoteDirectory)
{
    const QString trimmed = remoteDirectory.trimmed();
    if (trimmed.isEmpty() || trimmed.contains(QLatin1Char('\0'))
        || trimmed.contains(QLatin1Char('\r')) || trimmed.contains(QLatin1Char('\n'))) {
        return;
    }
    if (!everReady_) {
        initialDirectory_ = trimmed;
        return;
    }
    if (!canOperate())
        return;
    const QString target =
        normalizedRemotePath(resolveSftpStartPath(trimmed, homePath_));
    if (!searchActive_ && target == currentPath_)
        return;
    navigate(target);
}

void SftpPanel::setReconnectPolicy(bool enabled, int maxAttempts, int intervalMs)
{
    spec_.autoReconnect = enabled;
    spec_.reconnectMaxAttempts = qBound(1, maxAttempts, 10);
    spec_.reconnectIntervalMs = qMax(1, intervalMs);
    if (client_)
        client_->updateLaunchSpec(spec_);
}

void SftpPanel::handleConnectionLost(const QString &message)
{
    if (closedByUser_ || shutdownRequested_ || reconnecting_)
        return;
    reconnecting_ = true;
    ready_ = false;
    connectionClosed_ = false;
    if (editingPath_)
        finishPathEdit();
    resolvingSymlinkPath_.clear();
    cancelDisplayRefresh();
    if (reconnectButton_)
        reconnectButton_->hide();
    setBusy(true);
    setStatus(QStringLiteral("SFTP 连接已断开，正在自动重连…"), true);
    if (!message.isEmpty() && statusLabel_)
        statusLabel_->setToolTip(message);
}

void SftpPanel::handleReconnectScheduled(int attempt, int maxAttempts, int delayMs,
                                         const QString &reason)
{
    if (closedByUser_ || shutdownRequested_)
        return;
    reconnecting_ = true;
    ready_ = false;
    if (reconnectButton_)
        reconnectButton_->hide();
    setBusy(true);
    const int delaySeconds = static_cast<int>(
        (qBound<qint64>(static_cast<qint64>(1), static_cast<qint64>(delayMs),
                        static_cast<qint64>(600000)) + 999) / 1000);
    if (!everReady_) {
        setStatus(QStringLiteral("正在连接 SFTP（第 %1/%2 次，%3 秒后）…")
                      .arg(attempt)
                      .arg(maxAttempts)
                      .arg(delaySeconds));
    } else {
        setStatus(QStringLiteral("SFTP 连接已断开 · 自动重连中（第 %1/%2 次，%3 秒后）")
                      .arg(attempt)
                      .arg(maxAttempts)
                      .arg(delaySeconds),
                  true);
    }
    if (!reason.isEmpty() && statusLabel_)
        statusLabel_->setToolTip(reason);
}

void SftpPanel::handleConnectionRecovered(const QString &homePath)
{
    if (closedByUser_ || shutdownRequested_)
        return;
    reconnecting_ = false;
    ready_ = true;
    connectionClosed_ = false;
    homePath_ = normalizedRemotePath(homePath);
    if (reconnectButton_)
        reconnectButton_->hide();
    if (hasActiveWork()) {
        setBusy(true);
        setStatus(QStringLiteral("SFTP 连接已恢复，继续当前操作…"));
        startNextTransferTask();
        return;
    }
    setBusy(false);
    if (!searchActive_ && !currentPath_.isEmpty()) {
        pendingNavigationStatus_ = QStringLiteral("SFTP 连接已恢复");
        navigate(currentPath_);
    } else {
        setStatus(QStringLiteral("SFTP 连接已恢复"));
    }
}

void SftpPanel::manualReconnect()
{
    if (!client_ || closedByUser_ || shutdownRequested_ || reconnecting_)
        return;
    if (reconnectButton_)
        reconnectButton_->hide();
    connectionClosed_ = false;
    reconnecting_ = true;
    setBusy(true);
    setStatus(QStringLiteral("正在重新连接 SFTP…"));
    QString error;
    if (!client_->reconnect(&error)) {
        connectionClosed_ = true;
        reconnecting_ = false;
        setStatus(QStringLiteral("重新连接 SFTP 失败"), true);
        if (reconnectButton_)
            reconnectButton_->show();
        if (!error.isEmpty() && statusLabel_)
            statusLabel_->setToolTip(error);
    }
}

bool SftpPanel::hasActiveWork() const
{
    return !requestedPath_.isEmpty()
        || searchRunning_
        || transferRemaining_ > 0
        || copyJob_
        || directoryDownloadActive_
        || uploadDirectoryActive_
        || deleteBatchActive_
        || deleteScanActive_
        || permissionBatchActive_
        || !resolvingSymlinkPath_.isEmpty();
}

SftpSettings SftpPanel::currentSettings() const
{
    SftpSettings settings;
    if (sortColumn_ == SortColumn::Size)
        settings.sortField = QStringLiteral("size");
    else if (sortColumn_ == SortColumn::Modified)
        settings.sortField = QStringLiteral("modified");
    else
        settings.sortField = QStringLiteral("name");
    settings.sortAscending = sortAscending_;
    settings.directoriesFirst = directoriesFirst_;
    settings.searchMaxDirectories = searchLimits_.maxDirectories;
    settings.searchMaxEntries = searchLimits_.maxEntries;
    settings.searchMaxResults = searchLimits_.maxResults;
    settings.bookmarks = bookmarks_;
    return settings;
}

void SftpPanel::appendSortMenu(QMenu *menu)
{
    QMenu *sortMenu = menu->addMenu(QStringLiteral("排序"));
    auto *fieldGroup = new QActionGroup(sortMenu);
    fieldGroup->setExclusive(true);
    auto addField = [this, sortMenu, fieldGroup](const QString &label, SortColumn column) {
        QAction *action = sortMenu->addAction(label);
        action->setCheckable(true);
        action->setChecked(sortColumn_ == column);
        fieldGroup->addAction(action);
        connect(action, &QAction::triggered, this,
                [this, column]() { setSort(column, sortAscending_); });
    };
    addField(QStringLiteral("名称"), SortColumn::Name);
    addField(QStringLiteral("大小"), SortColumn::Size);
    addField(QStringLiteral("修改时间"), SortColumn::Modified);

    sortMenu->addSeparator();
    QAction *directoriesFirst = sortMenu->addAction(QStringLiteral("目录优先"));
    directoriesFirst->setCheckable(true);
    directoriesFirst->setChecked(directoriesFirst_);
    connect(directoriesFirst, &QAction::toggled, this,
            [this](bool checked) { setDirectoriesFirst(checked); });

    sortMenu->addSeparator();
    auto *orderGroup = new QActionGroup(sortMenu);
    orderGroup->setExclusive(true);
    auto addOrder = [this, sortMenu, orderGroup](const QString &label, bool ascending) {
        QAction *action = sortMenu->addAction(label);
        action->setCheckable(true);
        action->setChecked(sortAscending_ == ascending);
        orderGroup->addAction(action);
        connect(action, &QAction::triggered, this,
                [this, ascending]() { setSort(sortColumn_, ascending); });
    };
    addOrder(QStringLiteral("升序"), true);
    addOrder(QStringLiteral("降序"), false);
}

void SftpPanel::setSort(SortColumn column, bool ascending)
{
    if (!canOperate() || renamingItem_ || creatingEntry_)
        return;
    if (sortColumn_ == column && sortAscending_ == ascending)
        return;
    sortColumn_ = column;
    sortAscending_ = ascending;
    applySort();
    if (!applyingSftpSettings_)
        emit settingsChanged(currentSettings());
}

void SftpPanel::setDirectoriesFirst(bool enabled)
{
    if (!canOperate() || renamingItem_ || creatingEntry_)
        return;
    if (directoriesFirst_ == enabled)
        return;
    directoriesFirst_ = enabled;
    applySort();
    if (!applyingSftpSettings_)
        emit settingsChanged(currentSettings());
}

void SftpPanel::applySort()
{
    if (!tree_)
        return;
    if (searchActive_) {
        if (searchRunning_)
            return;
        cancelDisplayRefresh();
        std::sort(searchHits_.begin(), searchHits_.end(),
                  [this](const SearchHit &a, const SearchHit &b) {
                      return searchHitLess(a, b);
                  });
        displayShowsSearch_ = true;
        renderedEntryCount_ = 0;
        tree_->clear();
        renderNextPage();
        tree_->scrollToTop();
        return;
    }
    if (!currentPath_.isEmpty()) {
        if (busy_ && !displayRefreshOwnsBusy_) {
            filterRefreshPending_ = true;
            displayRefreshActive_ = true;
            ++displayGeneration_;
            updateLoadMoreButton();
            return;
        }
        populate(currentPath_, currentEntries_, false);
    }
}

bool SftpPanel::searchHitLess(const SearchHit &a, const SearchHit &b) const
{
    if (directoriesFirst_ && a.entry.isDirectory != b.entry.isDirectory)
        return a.entry.isDirectory;
    int order = 0;
    switch (sortColumn_) {
    case SortColumn::Name:
        order = a.relativePath.compare(b.relativePath, Qt::CaseInsensitive);
        break;
    case SortColumn::Size:
        order = a.entry.size < b.entry.size
            ? -1
            : (a.entry.size > b.entry.size ? 1 : 0);
        break;
    case SortColumn::Modified:
        order = a.entry.mtime < b.entry.mtime
            ? -1
            : (a.entry.mtime > b.entry.mtime ? 1 : 0);
        break;
    }
    if (order == 0)
        order = a.relativePath.compare(b.relativePath, Qt::CaseInsensitive);
    if (order == 0)
        order = a.remotePath.compare(b.remotePath, Qt::CaseInsensitive);
    return sortAscending_ ? order < 0 : order > 0;
}

QTreeWidgetItem *SftpPanel::addEntryItem(const QString &displayName, const SftpEntry &entry,
                                         const QString &remotePath)
{
    auto *item = new QTreeWidgetItem(tree_);
    item->setText(0, displayName);
    item->setIcon(0, iconForEntry(entry.isDirectory, entry.isSymlink));
    item->setText(1, entry.isDirectory ? QString() : formatSize(entry.size));
    item->setText(2, formatDate(entry.mtime));
    item->setText(3, modeString(entry.permissions));
    item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
    item->setTextAlignment(2, Qt::AlignRight | Qt::AlignVCenter);
    item->setTextAlignment(3, Qt::AlignRight | Qt::AlignVCenter);
    QFont metaFont = uiFont(12);
    metaFont.setFamily(QStringLiteral("JetBrains Mono"));
    for (int column = 1; column <= 3; ++column) {
        item->setFont(column, metaFont);
        item->setForeground(column, QBrush(theme().textMuted));
    }
    item->setData(0, IsDirectoryRole, entry.isDirectory);
    item->setData(0, IsSymlinkRole, entry.isSymlink);
    item->setData(0, IsRegularFileRole, entry.isRegularFile);
    item->setData(0, EntrySizeRole, entry.size);
    item->setData(0, EntryMtimeRole, entry.mtime);
    item->setData(0, EntryModeRole, entry.permissions);
    item->setData(0, RemotePathRole, remotePath);
    item->setToolTip(0, remotePath);
    return item;
}

void SftpPanel::openAdvancedSearch()
{
    if (!canOperate() || searchActive_)
        return;

    ZDialog dialog(QStringLiteral("高级搜索"));
    dialog.setCenterAnchor(this);
    dialog.setFixedWidth(460);

    auto *scope = new QLabel(QStringLiteral("搜索位置：%1").arg(currentPath_), &dialog);
    scope->setTextFormat(Qt::PlainText);
    scope->setProperty("role", "hint");
    scope->setWordWrap(true);
    scope->setTextInteractionFlags(Qt::TextSelectableByMouse);

    auto *edit = new QLineEdit(&dialog);
    edit->setPlaceholderText(QStringLiteral("文件名、*.py 或正则表达式"));
    edit->setClearButtonEnabled(false);
    edit->setText(filterText_);
    edit->selectAll();
    QAction *clearSearch = edit->addAction(
        makeIcon(IconType::Close, theme().textSecondary, 14),
        QLineEdit::TrailingPosition);
    clearSearch->setToolTip(QStringLiteral("清空搜索内容"));
    clearSearch->setVisible(!filterText_.isEmpty());
    connect(clearSearch, &QAction::triggered, edit, [edit]() {
        edit->clear();
        edit->setFocus(Qt::OtherFocusReason);
    });
    connect(edit, &QLineEdit::textChanged, edit, [clearSearch](const QString &text) {
        clearSearch->setVisible(!text.isEmpty());
    });

    auto *regexBox = new QCheckBox(QStringLiteral("使用正则表达式"), &dialog);
    auto *recursiveBox = new QCheckBox(QStringLiteral("递归搜索子文件夹"), &dialog);
    recursiveBox->setChecked(true);
    auto *options = new QHBoxLayout;
    options->setContentsMargins(0, 0, 0, 0);
    options->setSpacing(18);
    options->addWidget(regexBox);
    options->addWidget(recursiveBox);
    options->addStretch(1);

    auto *hint = new QLabel(
        QStringLiteral("不区分大小写；普通模式按文件名包含匹配，正则模式也兼容 *.py 这类通配符。"),
        &dialog);
    hint->setProperty("role", "hint");
    hint->setWordWrap(true);

    auto *error = new QLabel(&dialog);
    error->setWordWrap(true);
    error->setStyleSheet(QStringLiteral("color: %1;").arg(theme().danger.name()));
    error->hide();

    dialog.bodyLayout()->addWidget(scope);
    dialog.bodyLayout()->addWidget(edit);
    dialog.bodyLayout()->addLayout(options);
    dialog.bodyLayout()->addWidget(hint);
    dialog.bodyLayout()->addWidget(error);

    auto *cancel = new QPushButton(QStringLiteral("取消"), &dialog);
    cancel->setProperty("role", "small");
    cancel->setAutoDefault(false);
    auto *search = new QPushButton(QStringLiteral("搜索"), &dialog);
    search->setProperty("role", "primarySmall");
    search->setDefault(true);
    dialog.footerLayout()->addStretch(1);
    dialog.footerLayout()->addWidget(cancel);
    dialog.footerLayout()->addWidget(search);
    connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);

    QString pattern;
    SearchMode mode = SearchMode::Substring;
    bool recursive = true;
    connect(search, &QPushButton::clicked, &dialog, [&]() {
        pattern = edit->text().trimmed();
        if (pattern.isEmpty()) {
            error->setText(QStringLiteral("请输入要搜索的文件名或正则表达式。"));
            error->show();
            edit->setFocus();
            return;
        }
        if (regexBox->isChecked()) {
            const QRegularExpression expression(pattern, QRegularExpression::CaseInsensitiveOption);
            if (expression.isValid()) {
                mode = SearchMode::Regex;
            } else if (pattern.contains(QLatin1Char('*')) || pattern.contains(QLatin1Char('?'))) {
                const QRegularExpression glob(
                    QRegularExpression::wildcardToRegularExpression(pattern),
                    QRegularExpression::CaseInsensitiveOption);
                if (!glob.isValid()) {
                    error->setText(QStringLiteral("通配符表达式无效：%1").arg(glob.errorString()));
                    error->show();
                    edit->setFocus();
                    return;
                }
                mode = SearchMode::Glob;
            } else {
                error->setText(QStringLiteral("正则表达式无效：%1\n可改用 .*\\.py 或 *.py。")
                                   .arg(expression.errorString()));
                error->show();
                edit->setFocus();
                return;
            }
        } else {
            mode = SearchMode::Substring;
        }
        recursive = recursiveBox->isChecked();
        dialog.accept();
    });
    connect(edit, &QLineEdit::returnPressed, search, &QPushButton::click);
    connect(edit, &QLineEdit::textChanged, &dialog, [error]() { error->hide(); });
    connect(regexBox, &QCheckBox::toggled, &dialog, [error]() { error->hide(); });
    connect(recursiveBox, &QCheckBox::toggled, &dialog, [error]() { error->hide(); });

    edit->setFocus();
    QPointer<SftpPanel> guard(this);
    if (dialog.exec() != QDialog::Accepted || pattern.isEmpty() || !guard)
        return;
    if (!guard->canOperate() || guard->searchActive_)
        return;
    guard->startSearch(pattern, mode, recursive);
}

void SftpPanel::startSearch(const QString &pattern, SearchMode mode, bool recursive)
{
    if (!canOperate() || pattern.trimmed().isEmpty())
        return;
    cancelDisplayRefresh();
    if (filterButton_ && filterButton_->isChecked())
        filterButton_->setChecked(false);
    cancelDisplayRefresh();

    searchActive_ = true;
    displayShowsSearch_ = false;
    searchRunning_ = true;
    searchCancelRequested_ = false;
    searchMode_ = mode;
    searchRecursive_ = recursive;
    searchPattern_ = pattern.trimmed();
    searchRoot_ = currentPath_;
    searchQueue_.clear();
    searchQueue_.append(searchRoot_);
    searchQueueIndex_ = 0;
    searchPendingPath_.clear();
    searchHits_.clear();
    searchFailedDirs_ = 0;
    searchDirectoriesStarted_ = 0;
    searchEntriesChecked_ = 0;
    searchTruncated_ = false;
    searchLimitReason_.clear();
    requestedPath_.clear();

    searchSummaryBar_->show();
    searchReturnButton_->setText(QStringLiteral("停止搜索"));
    searchReturnButton_->setEnabled(true);
    updateSearchSummary();
    setBusy(true);
    setStatus(QStringLiteral("正在搜索…"));
    requestNextSearchDirectory();
}

void SftpPanel::requestNextSearchDirectory()
{
    if (!searchRunning_)
        return;
    if (searchCancelRequested_) {
        resetSearchState();
        setBusy(false);
        setStatus(QStringLiteral("已停止搜索"));
        return;
    }
    while (searchQueueIndex_ < searchQueue_.size()) {
        const QString path = searchQueue_.at(searchQueueIndex_++);
        if (path.isEmpty())
            continue;
        if (searchDirectoriesStarted_ >= searchLimits_.maxDirectories) {
            searchTruncated_ = true;
            searchLimitReason_ =
                QStringLiteral("目录数达到上限（%1）").arg(searchLimits_.maxDirectories);
            finishSearch();
            return;
        }
        ++searchDirectoriesStarted_;
        searchPendingPath_ = path;
        client_->listDirectory(path, false);
        return;
    }
    finishSearch();
}

void SftpPanel::handleSearchDirectoryListed(const QString &path,
                                            const QVector<SftpEntry> &entries,
                                            const QString &error)
{
    if (!searchActive_ || !searchRunning_)
        return;
    searchPendingPath_.clear();
    if (searchCancelRequested_) {
        resetSearchState();
        setBusy(false);
        setStatus(QStringLiteral("已停止搜索"));
        return;
    }
    if (!error.isEmpty()) {
        if (path == searchRoot_) {
            const QString rootError = error;
            resetSearchState();
            setBusy(false);
            setStatus(QStringLiteral("搜索失败"), true);
            showError(QStringLiteral("搜索失败"), rootError);
            return;
        }
        ++searchFailedDirs_;
    } else {
        const QString parentRelative = relativeRemotePath(searchRoot_, path);
        const QString relativePrefix =
            parentRelative.isEmpty() ? QString() : parentRelative + QLatin1Char('/');
        QRegularExpression expression;
        if (searchMode_ == SearchMode::Regex) {
            expression = QRegularExpression(searchPattern_,
                                            QRegularExpression::CaseInsensitiveOption);
        } else if (searchMode_ == SearchMode::Glob) {
            expression = QRegularExpression(QRegularExpression::wildcardToRegularExpression(searchPattern_),
                                            QRegularExpression::CaseInsensitiveOption);
        }
        for (const SftpEntry &entry : entries) {
            if (entry.name == QLatin1String(".") || entry.name == QLatin1String(".."))
                continue;
            if (searchEntriesChecked_ >= searchLimits_.maxEntries) {
                searchTruncated_ = true;
                searchLimitReason_ =
                    QStringLiteral("已检查条目数达到上限（%1）")
                        .arg(searchLimits_.maxEntries);
                break;
            }
            ++searchEntriesChecked_;
            const QString remotePath = joinRemotePath(path, entry.name);
            const bool matched = searchMode_ == SearchMode::Substring
                ? entry.name.contains(searchPattern_, Qt::CaseInsensitive)
                : expression.match(entry.name).hasMatch();
            if (matched) {
                SearchHit hit;
                hit.entry = entry;
                hit.relativePath = relativePrefix + entry.name;
                hit.remotePath = remotePath;
                searchHits_.append(hit);
                if (searchHits_.size() >= searchLimits_.maxResults) {
                    searchTruncated_ = true;
                    searchLimitReason_ =
                        QStringLiteral("结果数达到上限（%1）")
                            .arg(searchLimits_.maxResults);
                    break;
                }
            }
            if (searchRecursive_ && entry.isDirectory && !entry.isSymlink)
                searchQueue_.append(remotePath);
        }
    }
    if (searchTruncated_) {
        finishSearch();
        return;
    }
    updateSearchSummary();
    setStatus(QStringLiteral("正在搜索… 已找到 %1 项").arg(searchHits_.size()));
    requestNextSearchDirectory();
}

void SftpPanel::finishSearch()
{
    cancelDisplayRefresh();
    searchRunning_ = false;
    searchPendingPath_.clear();
    searchCancelRequested_ = false;
    searchQueue_.clear();
    searchQueueIndex_ = 0;

    std::sort(searchHits_.begin(), searchHits_.end(),
              [this](const SearchHit &a, const SearchHit &b) {
                  return searchHitLess(a, b);
              });

    displayShowsSearch_ = true;
    renderedEntryCount_ = 0;
    tree_->clear();
    renderNextPage();
    tree_->scrollToTop();

    searchReturnButton_->setText(QStringLiteral("返回目录"));
    searchReturnButton_->setEnabled(true);
    updateSearchSummary();
    if (searchTruncated_) {
        QString status = QStringLiteral("搜索达到上限，结果可能不完整 · %1 项")
                             .arg(searchHits_.size());
        if (searchFailedDirs_ > 0) {
            status += QStringLiteral("，%1 个目录无法访问").arg(searchFailedDirs_);
        }
        setStatus(status, true);
    } else if (searchFailedDirs_ > 0) {
        setStatus(QStringLiteral("搜索完成 · %1 项，%2 个目录无法访问")
                      .arg(searchHits_.size())
                      .arg(searchFailedDirs_));
    } else {
        setStatus(QStringLiteral("搜索完成 · %1 项").arg(searchHits_.size()));
    }
    setBusy(false);
}

void SftpPanel::resetSearchState()
{
    searchActive_ = false;
    displayShowsSearch_ = false;
    searchRunning_ = false;
    searchCancelRequested_ = false;
    searchMode_ = SearchMode::Substring;
    searchRecursive_ = false;
    searchPattern_.clear();
    searchRoot_.clear();
    searchPendingPath_.clear();
    searchQueue_.clear();
    searchQueueIndex_ = 0;
    searchHits_.clear();
    searchFailedDirs_ = 0;
    searchDirectoriesStarted_ = 0;
    searchEntriesChecked_ = 0;
    searchTruncated_ = false;
    searchLimitReason_.clear();
    if (searchSummaryBar_)
        searchSummaryBar_->hide();
    if (searchReturnButton_) {
        searchReturnButton_->setText(QStringLiteral("返回目录"));
        searchReturnButton_->setEnabled(true);
    }
}

void SftpPanel::leaveSearchResults()
{
    if (!searchActive_ || searchRunning_)
        return;
    const QString root = searchRoot_.isEmpty() ? currentPath_ : searchRoot_;
    resetSearchState();
    navigate(root);
}

void SftpPanel::cancelSearch()
{
    if (!searchRunning_) {
        leaveSearchResults();
        return;
    }
    if (searchCancelRequested_)
        return;
    searchCancelRequested_ = true;
    if (searchReturnButton_) {
        searchReturnButton_->setText(QStringLiteral("正在停止…"));
        searchReturnButton_->setEnabled(false);
    }
    updateSearchSummary();
    if (searchPendingPath_.isEmpty()) {
        resetSearchState();
        setBusy(false);
        setStatus(QStringLiteral("已停止搜索"));
    }
}

void SftpPanel::stopOrLeaveSearch()
{
    if (searchRunning_)
        cancelSearch();
    else if (searchActive_)
        leaveSearchResults();
}

void SftpPanel::updateSearchSummary()
{
    if (!searchSummaryLabel_)
        return;
    QString text;
    if (searchCancelRequested_) {
        text = QStringLiteral("正在停止搜索 “%1”…").arg(searchPattern_);
    } else if (searchRunning_) {
        text = QStringLiteral("正在搜索 “%1”… 已找到 %2 项")
                   .arg(searchPattern_, QString::number(searchHits_.size()));
    } else {
        text = QStringLiteral("搜索 “%1” · %2 项")
                   .arg(searchPattern_, QString::number(searchHits_.size()));
        if (searchMode_ == SearchMode::Regex)
            text += QStringLiteral(" · 正则");
        else if (searchMode_ == SearchMode::Glob)
            text += QStringLiteral(" · 通配符");
        if (searchRecursive_)
            text += QStringLiteral(" · 递归");
        if (searchTruncated_ && !searchLimitReason_.isEmpty())
            text += QStringLiteral(" · %1").arg(searchLimitReason_);
        if (searchFailedDirs_ > 0)
            text += QStringLiteral(" · %1 个目录无法访问").arg(searchFailedDirs_);
    }
    searchSummaryLabel_->setText(text);
    searchSummaryLabel_->setToolTip(text);
}

void SftpPanel::updateBreadcrumb()
{
    while (QLayoutItem *entry = crumbLayout_->takeAt(0)) {
        QWidget *w = entry->widget();
        if (w && w != backButton_ && w != forwardButton_ && w != bookmarkButton_
            && w != openTerminalButton_) {
            w->hide();
            w->deleteLater();
        }
        delete entry;
    }
    crumbBar_->setToolTip(
        QStringLiteral("双击当前路径或空白处编辑路径（Ctrl+L）\n%1").arg(currentPath_));
    crumbLayout_->addWidget(backButton_);
    crumbLayout_->addWidget(forwardButton_);
    backButton_->setEnabled(navigationIndex_ > 0);
    forwardButton_->setEnabled(navigationIndex_ >= 0
                               && navigationIndex_ + 1 < navigationHistory_.size());
    auto addCrumb = [this](const QString &label, const QString &path) {
        const bool current = path == currentPath_;
        auto *button = new QPushButton(crumbBar_);
        button->setObjectName(QStringLiteral("sftpCrumb"));
        button->setProperty("current", current);
        button->setCursor(Qt::PointingHandCursor);
        button->setFocusPolicy(Qt::NoFocus);
        button->setToolTip(current ? QStringLiteral("双击编辑路径\n%1").arg(path) : path);
        const QFontMetrics metrics(uiFont(12, QFont::DemiBold));
        const QString text = metrics.elidedText(label, Qt::ElideMiddle, 72);
        button->setText(QString(text).replace(QLatin1Char('&'), QStringLiteral("&&")));
        connect(button, &QPushButton::clicked, this, [this, path, current]() {
            if (!current)
                navigate(path);
        });
        if (current)
            button->installEventFilter(this);
        crumbLayout_->addWidget(button);
    };
    addCrumb(QStringLiteral("/"), QStringLiteral("/"));
    const auto parts = currentPath_.split(QLatin1Char('/'), ZERMINAL_SKIP_EMPTY_PARTS);
    // Keep every ancestor reachable without forcing the terminal narrower.
    const int hidden = qMax(0, int(parts.size()) - 3);
    QMenu *ancestors = nullptr;
    if (hidden) {
        auto *more = new IconButton(IconType::More, IconButton::Variant::Normal,
                                    QSize(26, 26), crumbBar_);
        more->setAccessibleName(QStringLiteral("上级目录"));
        more->setToolTip(QStringLiteral("上级目录"));
        ancestors = new QMenu(more);
        connect(more, &QAbstractButton::clicked, ancestors, [more, ancestors]() {
            ancestors->popup(more->mapToGlobal(QPoint(0, more->height())));
        });
        crumbLayout_->addWidget(more);
    }
    QString prefix;
    for (int i = 0; i < parts.size(); ++i) {
        prefix += QLatin1Char('/') + parts.at(i);
        if (ancestors && i < hidden) {
            auto *action = ancestors->addAction(QString(prefix).replace(QLatin1Char('&'), QStringLiteral("&&")));
            connect(action, &QAction::triggered, this, [this, prefix]() { navigate(prefix); });
            continue;
        }
        if (i > 0) {
            auto *chevron = new QLabel(crumbBar_);
            chevron->setPixmap(makeIcon(IconType::ChevronRight, theme().textMuted, 12).pixmap(12));
            chevron->installEventFilter(this);
            crumbLayout_->addWidget(chevron);
        }
        addCrumb(parts.at(i), prefix);
    }
    crumbLayout_->addStretch(1);
    crumbLayout_->addWidget(bookmarkButton_);
    bookmarkButton_->show();
    bookmarkButton_->setEnabled(canBookmarkCurrent());
    crumbLayout_->addWidget(openTerminalButton_);
    openTerminalButton_->show();
    openTerminalButton_->setEnabled(canOpenTerminal());
    crumbBar_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

void SftpPanel::showBookmarkMenu()
{
    if (!canOperate() || !bookmarkButton_)
        return;
    auto *menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("sftpBookmarkMenu"));
    menu->setToolTipsVisible(true);
    connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
    const Theme &t = theme();
    const QFontMetrics metrics(uiFont(12));
    for (const QString &path : bookmarks_) {
        QAction *action = menu->addAction(
            makeIcon(IconType::Bookmark, t.textSecondary, 16),
            metrics.elidedText(path, Qt::ElideMiddle, 360));
        action->setData(path);
        action->setToolTip(path);
        connect(action, &QAction::triggered, this, [this, path]() {
            if (canOperate())
                navigate(path);
        });
    }
    if (!bookmarks_.isEmpty())
        menu->addSeparator();
    const bool bookmarked = bookmarks_.contains(currentPath_);
    const bool limitReached = !bookmarked && bookmarks_.size() >= kSftpBookmarksLimit;
    const bool canToggle = canBookmarkCurrent() && !limitReached;
    QAction *toggle = menu->addAction(
        makeIcon(bookmarked ? IconType::Trash : IconType::Plus, t.textSecondary, 16),
        bookmarked ? QStringLiteral("移除当前目录书签")
                   : (limitReached ? QStringLiteral("书签数量已达上限")
                                   : QStringLiteral("添加当前目录书签")));
    toggle->setEnabled(canToggle);
    if (limitReached)
        toggle->setToolTip(QStringLiteral("最多保存 %1 个书签").arg(kSftpBookmarksLimit));
    connect(toggle, &QAction::triggered, this,
            [this]() { toggleCurrentDirectoryBookmark(); });
    menu->popup(bookmarkButton_->mapToGlobal(QPoint(0, bookmarkButton_->height())));
}

void SftpPanel::toggleCurrentDirectoryBookmark()
{
    if (!canBookmarkCurrent())
        return;
    const bool remove = bookmarks_.contains(currentPath_);
    if (remove) {
        bookmarks_.removeAll(currentPath_);
    } else {
        if (bookmarks_.size() >= kSftpBookmarksLimit) {
            setStatus(QStringLiteral("书签数量已达上限"), true);
            return;
        }
        bookmarks_.append(currentPath_);
    }
    setStatus(remove ? QStringLiteral("已移除当前目录书签")
                     : QStringLiteral("已添加当前目录书签"));
    emit settingsChanged(currentSettings());
}

void SftpPanel::setBusy(bool busy)
{
    busy_ = busy;
    if (refreshButton_)
        refreshButton_->setEnabled(!busy && ready_);
    if (newDirButton_)
        newDirButton_->setEnabled(!busy && ready_);
    if (newFileButton_)
        newFileButton_->setEnabled(!busy && ready_);
    if (uploadButton_)
        uploadButton_->setEnabled(!busy && ready_);
    if (uploadDirButton_)
        uploadDirButton_->setEnabled(!busy && ready_);
    if (downloadButton_)
        downloadButton_->setEnabled(!busy && ready_);
    if (filterEdit_)
        filterEdit_->setEnabled(!busy || displayRefreshOwnsBusy_);
    if (filterButton_)
        filterButton_->setEnabled(!searchActive_ && (!busy || displayRefreshOwnsBusy_));
    if (searchButton_)
        searchButton_->setEnabled(!searchActive_ && !busy && ready_);
    if (bookmarkButton_)
        bookmarkButton_->setEnabled(canBookmarkCurrent());
    if (openTerminalButton_)
        openTerminalButton_->setEnabled(canOpenTerminal());
    if (tree_)
        tree_->setEnabled(!busy);
    crumbBar_->setEnabled(!busy);
    if (pathEditBar_)
        pathEditBar_->setEnabled(!busy);
    updateLoadMoreButton();
    if (!busy_ && !pendingUploads_.isEmpty()) {
        QTimer::singleShot(0, this, [this]() { maybeStartPendingUpload(); });
    }
    if (!busy_ && filterRefreshPending_ && !searchActive_
        && !currentPath_.isEmpty() && requestedPath_.isEmpty()
        && filterRefreshTimer_) {
        filterRefreshTimer_->start();
    }
    updateTransferControls();
}

void SftpPanel::setStatus(const QString &text, bool error)
{
    if (!statusLabel_)
        return;
    statusLabel_->setText(text);
    statusLabel_->setToolTip(text);
    const Theme &t = theme();
    // Keep the error color scoped to the label; an unscoped widget stylesheet
    // would also color the QToolTip child created for this label.
    statusLabel_->setStyleSheet(error
                                    ? QStringLiteral("QLabel#sftpStatus { color: %1; }")
                                          .arg(t.danger.name())
                                    : QString());
}

void SftpPanel::showError(const QString &title, const QString &message)
{
    if (message.isEmpty())
        return;
    ZDialog::warning(this, title, message);
}

void SftpPanel::cancelActiveTransfers()
{
    if (!cancelButton_ || !cancelButton_->isEnabled())
        return;
    if (copyJob_) {
        cancelButton_->setEnabled(false);
        setStatus(QStringLiteral("正在取消复制…"));
        copyJob_->cancel();
        return;
    }
    if (directoryDownloadActive_ && transferRemaining_ == 0) {
        cancelButton_->setEnabled(false);
        directoryDownloadCancelRequested_ = true;
        setStatus(QStringLiteral("正在取消目录下载…"));
        return;
    }
    if (uploadDirectoryActive_ && transferRemaining_ == 0) {
        cancelButton_->setEnabled(false);
        uploadDirectoryCancelRequested_ = true;
        setStatus(QStringLiteral("正在取消目录上传…"));
        return;
    }
    if (transferRemaining_ > 0) {
        cancelButton_->setEnabled(false);
        transferCancelRequested_ = true;
        transferPaused_ = false;
        const int canceledPending = pendingTransferTasks_.size();
        for (TransferTask &task : pendingTransferTasks_) {
            task.state = TransferTask::State::Canceled;
            appendFinishedTransfer(task);
        }
        pendingTransferTasks_.clear();
        transferRemaining_ -= canceledPending;
        setStatus(QStringLiteral("正在取消传输…"));
        updateTransferControls();
        emit transferQueueChanged();
        if (currentTransferTask_)
            client_->cancelTransfers();
        else if (transferRemaining_ == 0)
            finishTransferBatch(true);
        return;
    }
}

void SftpPanel::submitTransferBatch(const QVector<TransferTask> &tasks,
                                    const QString &status, bool clearFailed)
{
    if (!client_ || tasks.isEmpty())
        return;
    if (currentTransferTask_.has_value() || transferRemaining_ > 0) {
        setStatus(QStringLiteral("仍有传输任务进行中，无法覆盖当前队列"), true);
        return;
    }
    pendingTransferTasks_ = tasks;
    for (TransferTask &task : pendingTransferTasks_) {
        if (task.id == 0)
            task.id = nextTransferTaskId_++;
        task.state = TransferTask::State::Pending;
        task.error.clear();
    }
    currentTransferTask_.reset();
    finishedTransferTasks_.clear();
    transfersAreUploads_ = pendingTransferTasks_.first().upload;
    if (clearFailed)
        failedTransferTasks_.clear();
    transferRemaining_ = pendingTransferTasks_.size();
    transferTotal_ = pendingTransferTasks_.size();
    transferSucceeded_ = 0;
    transferError_.clear();
    transferCancelRequested_ = false;
    transferPaused_ = false;
    transferRemovedCount_ = 0;
    cancelButton_->setEnabled(true);
    cancelButton_->show();
    setBusy(true);
    progressBar_->setRange(0, 0);
    progressBar_->show();
    setStatus(status);
    updateTransferControls();
    emit transferQueueChanged();
    startNextTransferTask();
}

void SftpPanel::startNextTransferTask()
{
    if (!client_ || currentTransferTask_ || pendingTransferTasks_.isEmpty()
        || transferCancelRequested_ || transferPaused_ || !ready_ || reconnecting_
        || connectionClosed_ || closedByUser_ || shutdownRequested_) {
        return;
    }
    TransferTask task = pendingTransferTasks_.takeFirst();
    task.state = TransferTask::State::Active;
    transfersAreUploads_ = task.upload;
    currentTransferTask_ = task;
    const QString source = task.upload ? task.localPath : task.remotePath;
    const QString name = QFileInfo(source).fileName();
    setStatus(name.isEmpty()
                  ? (task.upload ? QStringLiteral("正在上传…")
                                 : QStringLiteral("正在下载…"))
                  : QStringLiteral("正在%1 %2…")
                        .arg(task.upload ? QStringLiteral("上传") : QStringLiteral("下载"),
                             name));
    if (task.upload)
        client_->uploadFile(task.localPath, task.remotePath, task.allowOverwrite);
    else
        client_->downloadFile(task.remotePath, task.localPath, task.totalSize,
                              task.allowOverwrite);
    updateTransferControls();
    emit transferQueueChanged();
}

void SftpPanel::finishTransferBatch(bool canceled)
{
    progressBar_->hide();
    if (cancelButton_)
        cancelButton_->hide();
    const QString errorText = transferError_;
    const bool directoryDownload = directoryDownloadBatch_;
    const int skippedEntries = directoryDownloadBatchSkipped_;
    directoryDownloadBatch_ = false;
    directoryDownloadBatchSkipped_ = 0;
    const bool directoryUpload = uploadDirectoryBatch_;
    const int skippedUploads = uploadDirectoryBatchSkipped_;
    uploadDirectoryBatch_ = false;
    uploadDirectoryBatchSkipped_ = 0;
    uploadPlanHasDirectories_ = false;
    const bool customSuccessStatus = !transferSuccessStatus_.isEmpty();
    const QString customSuccessText = transferSuccessStatus_;
    transferSuccessStatus_.clear();
    transferCancelRequested_ = false;
    transferPaused_ = false;
    transferRemaining_ = 0;
    transferTotal_ = 0;
    currentTransferTask_.reset();
    setBusy(false);
    QString completionStatus;
    if (canceled) {
        if (directoryUpload)
            completionStatus = QStringLiteral("目录上传已取消");
        else if (directoryDownload)
            completionStatus = QStringLiteral("目录下载已取消");
        else
            completionStatus =
                transfersAreUploads_ ? QStringLiteral("上传已取消")
                                     : QStringLiteral("下载已取消");
        if (transferSucceeded_ > 0) {
            completionStatus += QStringLiteral("（已完成 %1 个文件）")
                                    .arg(transferSucceeded_);
        }
    } else {
        completionStatus =
            transfersAreUploads_ ? QStringLiteral("上传完成")
                                 : QStringLiteral("下载完成");
        if (directoryUpload) {
            completionStatus = QStringLiteral("目录上传完成");
            if (skippedUploads > 0) {
                completionStatus +=
                    QStringLiteral("（跳过 %1 个符号链接或特殊文件）")
                        .arg(skippedUploads);
            }
        } else if (directoryDownload) {
            completionStatus = QStringLiteral("目录下载完成");
            if (skippedEntries > 0) {
                completionStatus +=
                    QStringLiteral("（跳过 %1 个符号链接或特殊文件）")
                        .arg(skippedEntries);
            }
        }
        if (!errorText.isEmpty()) {
            if (directoryUpload)
                completionStatus = QStringLiteral("目录上传失败");
            else if (directoryDownload)
                completionStatus = QStringLiteral("目录下载失败");
            else
                completionStatus =
                    transfersAreUploads_ ? QStringLiteral("上传失败")
                                         : QStringLiteral("下载失败");
            if (transferSucceeded_ > 0) {
                completionStatus +=
                    QStringLiteral("（已完成 %1 个文件）")
                        .arg(transferSucceeded_);
            }
        } else if (customSuccessStatus) {
            completionStatus = customSuccessText;
        }
    }
    if (!canceled && transferRemovedCount_ > 0) {
        completionStatus += QStringLiteral("（已移除 %1 个等待项）")
                                .arg(transferRemovedCount_);
    }
    transferRemovedCount_ = 0;
    const bool refresh =
        (transfersAreUploads_ && transferSucceeded_ > 0) || directoryUpload;
    QPointer<SftpPanel> guard(this);
    if (!canceled && !errorText.isEmpty()) {
        showError(QStringLiteral("传输失败"), errorText);
        if (!guard)
            return;
    }
    if (guard && refresh && (canceled || !errorText.isEmpty() || customSuccessStatus))
        guard->pendingNavigationStatus_ = completionStatus;
    if (guard && refresh)
        guard->navigate(guard->currentPath_);
    else if (guard)
        guard->setStatus(completionStatus);
    if (!guard)
        return;
    guard->updateTransferControls();
    emit guard->transferQueueChanged();
}

void SftpPanel::appendFinishedTransfer(const TransferTask &task)
{
    finishedTransferTasks_.append(task);
    if (finishedTransferTasks_.size() > 500)
        finishedTransferTasks_.removeFirst();
}

void SftpPanel::updateRetryFailedButton()
{
    if (!retryFailedButton_)
        return;
    const int count = failedTransferTasks_.size();
    if (count <= 0 || !ready_ || busy_ || reconnecting_ || connectionClosed_
        || closedByUser_ || shutdownRequested_) {
        retryFailedButton_->hide();
        return;
    }
    retryFailedButton_->setText(QStringLiteral("失败项（%1）").arg(count));
    QStringList lines;
    for (const TransferTask &task : failedTransferTasks_) {
        const QString source = task.upload ? task.localPath : task.remotePath;
        const QString target = task.upload ? task.remotePath : task.localPath;
        QString line = QStringLiteral("%1 → %2").arg(source, target);
        if (!task.error.isEmpty())
            line += QStringLiteral("\n  %1").arg(task.error);
        lines.append(line);
        if (lines.size() >= 5)
            break;
    }
    if (count > lines.size())
        lines.append(QStringLiteral("… 另有 %1 项").arg(count - lines.size()));
    retryFailedButton_->setToolTip(lines.join(QLatin1Char('\n')));
    retryFailedButton_->setEnabled(true);
    retryFailedButton_->show();
}

void SftpPanel::retryFailedTransfers(const QVector<TransferTask> &tasks)
{
    if (tasks.isEmpty() || !client_ || !ready_ || busy_ || reconnecting_
        || closedByUser_ || shutdownRequested_)
        return;
    const QVector<TransferTask> selected = tasks;
    for (const TransferTask &task : selected) {
        for (int i = 0; i < failedTransferTasks_.size(); ++i) {
            if (failedTransferTasks_.at(i).id == task.id) {
                failedTransferTasks_.removeAt(i);
                break;
            }
        }
    }
    transferSuccessStatus_.clear();
    directoryDownloadBatch_ = false;
    directoryDownloadBatchSkipped_ = 0;
    uploadDirectoryBatch_ = false;
    uploadDirectoryBatchSkipped_ = 0;
    uploadPlanHasDirectories_ = false;
    const QString status = selected.size() == 1
        ? QStringLiteral("正在重试失败项…")
        : QStringLiteral("正在重试 %1 个失败项…").arg(selected.size());
    submitTransferBatch(selected, status, false);
    updateRetryFailedButton();
}

void SftpPanel::showFailedTransfersMenu()
{
    if (failedTransferTasks_.isEmpty() || !ready_ || busy_ || reconnecting_
        || closedByUser_ || shutdownRequested_)
        return;
    auto *menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    const int count = failedTransferTasks_.size();
    for (int i = 0; i < count; ++i) {
        const TransferTask task = failedTransferTasks_.at(i);
        const QString source = task.upload ? task.localPath : task.remotePath;
        const QString target = task.upload ? task.remotePath : task.localPath;
        const QString name = QFileInfo(source).fileName();
        QAction *action = menu->addAction(
            (task.upload ? QStringLiteral("上传 ") : QStringLiteral("下载 "))
            + (name.isEmpty() ? target : name));
        action->setToolTip(task.error);
        const QVector<TransferTask> selected{task};
        QPointer<SftpPanel> guard(this);
        connect(action, &QAction::triggered, this, [guard, selected]() {
            if (guard)
                guard->retryFailedTransfers(selected);
        });
    }
    menu->addSeparator();
    QAction *retryAll =
        menu->addAction(QStringLiteral("重试全部失败项（%1）").arg(count));
    QPointer<SftpPanel> guard(this);
    connect(retryAll, &QAction::triggered, this, [guard]() {
        if (guard)
            guard->retryFailedTransfers(guard->failedTransferTasks_);
    });
    menu->popup(retryFailedButton_->mapToGlobal(QPoint(0, retryFailedButton_->height())));
}

void SftpPanel::updateTransferControls()
{
    const bool hasActiveBatch = transferRemaining_ > 0 && !copyJob_;
    if (pauseButton_) {
        pauseButton_->setVisible(hasActiveBatch && !connectionClosed_ && !closedByUser_
                                 && !shutdownRequested_);
        pauseButton_->setText(transferPaused_ ? QStringLiteral("继续")
                                              : QStringLiteral("暂停"));
        pauseButton_->setEnabled(hasActiveBatch && !transferCancelRequested_);
        pauseButton_->setToolTip(transferPaused_
                                     ? QStringLiteral("继续传输队列")
                                     : QStringLiteral("当前文件完成后暂停队列"));
    }
    if (queueButton_) {
        const bool hasQueue = hasActiveBatch || !failedTransferTasks_.isEmpty()
            || !finishedTransferTasks_.isEmpty()
            || (transferQueueDialog_ && transferQueueDialog_->isVisible());
        queueButton_->setVisible(hasQueue && !connectionClosed_ && !closedByUser_
                                 && !shutdownRequested_);
        const int pending =
            pendingTransferTasks_.size() + (currentTransferTask_ ? 1 : 0);
        queueButton_->setText(pending > 0
                                  ? QStringLiteral("队列（%1）").arg(pending)
                                  : QStringLiteral("队列"));
        queueButton_->setEnabled(!closedByUser_ && !shutdownRequested_);
    }
    updateRetryFailedButton();
}

void SftpPanel::setTransferPaused(bool paused)
{
    if (transferRemaining_ == 0)
        return;
    if (transferPaused_ == paused) {
        updateTransferControls();
        return;
    }
    transferPaused_ = paused;
    updateTransferControls();
    emit transferQueueChanged();
    if (paused) {
        if (currentTransferTask_) {
            setStatus(QStringLiteral("当前文件完成后暂停队列…"));
        } else {
            setStatus(QStringLiteral("传输已暂停 · 剩余 %1 / %2")
                          .arg(transferRemaining_)
                          .arg(transferTotal_));
        }
    } else if (currentTransferTask_) {
        setStatus(QStringLiteral("继续传输队列…"));
    } else if (ready_ && !reconnecting_ && !connectionClosed_) {
        startNextTransferTask();
    } else {
        setStatus(QStringLiteral("等待连接恢复后继续传输…"));
    }
}

void SftpPanel::movePendingTransfer(quint64 id, int delta)
{
    if (transferCancelRequested_)
        return;
    int index = -1;
    for (int i = 0; i < pendingTransferTasks_.size(); ++i) {
        if (pendingTransferTasks_.at(i).id == id) {
            index = i;
            break;
        }
    }
    if (index < 0)
        return;
    const int target = index + delta;
    if (target < 0 || target >= pendingTransferTasks_.size())
        return;
    const TransferTask task = pendingTransferTasks_.takeAt(index);
    pendingTransferTasks_.insert(target, task);
    updateTransferControls();
    emit transferQueueChanged();
}

void SftpPanel::removePendingTransfer(quint64 id)
{
    if (transferCancelRequested_)
        return;
    int index = -1;
    for (int i = 0; i < pendingTransferTasks_.size(); ++i) {
        if (pendingTransferTasks_.at(i).id == id) {
            index = i;
            break;
        }
    }
    if (index < 0)
        return;
    TransferTask task = pendingTransferTasks_.takeAt(index);
    task.state = TransferTask::State::Canceled;
    task.error.clear();
    appendFinishedTransfer(task);
    --transferRemaining_;
    ++transferRemovedCount_;
    if (transferRemaining_ == 0) {
        finishTransferBatch(true);
        return;
    }
    if (transferPaused_) {
        setStatus(QStringLiteral("传输已暂停 · 剩余 %1 / %2")
                      .arg(transferRemaining_)
                      .arg(transferTotal_));
    } else if (!currentTransferTask_) {
        startNextTransferTask();
    }
    updateTransferControls();
    emit transferQueueChanged();
}

quint64 SftpPanel::selectedTransferTaskId() const
{
    if (!transferQueueDialog_)
        return 0;
    auto *list =
        transferQueueDialog_->findChild<QListWidget *>(QStringLiteral("sftpTransferQueueList"));
    if (!list)
        return 0;
    const QList<QListWidgetItem *> selected = list->selectedItems();
    if (selected.isEmpty())
        return 0;
    return selected.first()->data(Qt::UserRole).toULongLong();
}

void SftpPanel::updateTransferQueueSelectionControls()
{
    if (!transferQueueDialog_)
        return;
    const quint64 selectedId = selectedTransferTaskId();
    int pendingIndex = -1;
    for (int i = 0; i < pendingTransferTasks_.size(); ++i) {
        if (pendingTransferTasks_.at(i).id == selectedId) {
            pendingIndex = i;
            break;
        }
    }
    const bool canModify =
        !transferCancelRequested_ && !closedByUser_ && !shutdownRequested_;
    auto updateButton = [this](const QString &name, bool enabled) {
        if (auto *button =
                transferQueueDialog_->findChild<QPushButton *>(name)) {
            button->setEnabled(enabled);
        }
    };
    updateButton(QStringLiteral("sftpQueueMoveUpButton"), canModify && pendingIndex > 0);
    updateButton(QStringLiteral("sftpQueueMoveDownButton"),
                 canModify && pendingIndex >= 0
                     && pendingIndex + 1 < pendingTransferTasks_.size());
    updateButton(QStringLiteral("sftpQueueRemoveButton"), canModify && pendingIndex >= 0);
}

void SftpPanel::refreshTransferQueueDialog()
{
    if (!transferQueueDialog_ || !transferQueueDialog_->isVisible())
        return;
    auto *list =
        transferQueueDialog_->findChild<QListWidget *>(QStringLiteral("sftpTransferQueueList"));
    auto *summary = transferQueueDialog_->findChild<QLabel *>(
        QStringLiteral("sftpTransferQueueSummary"));
    if (!list)
        return;
    const quint64 selectedId = selectedTransferTaskId();
    QSignalBlocker blocker(list);
    list->clear();
    QSet<quint64> shownIds;
    int activeCount = 0;
    int pendingCount = 0;
    int successCount = 0;
    int canceledCount = 0;
    auto addTask = [&](const TransferTask &task) {
        if (task.id != 0)
            shownIds.insert(task.id);
        QString stateText;
        switch (task.state) {
        case TransferTask::State::Pending:
            stateText = QStringLiteral("等待中");
            break;
        case TransferTask::State::Active:
            stateText = QStringLiteral("传输中");
            break;
        case TransferTask::State::Succeeded:
            stateText = QStringLiteral("成功");
            break;
        case TransferTask::State::Failed:
            stateText = QStringLiteral("失败");
            break;
        case TransferTask::State::Canceled:
            stateText = QStringLiteral("已取消");
            break;
        }
        const QString source = task.upload ? task.localPath : task.remotePath;
        const QString target = task.upload ? task.remotePath : task.localPath;
        const QString name = QFileInfo(source).fileName();
        auto *item = new QListWidgetItem(
            QStringLiteral("%1  %2  %3")
                .arg(stateText,
                     task.upload ? QStringLiteral("上传") : QStringLiteral("下载"),
                     name.isEmpty() ? target : name),
            list);
        item->setData(Qt::UserRole, QVariant::fromValue<qulonglong>(task.id));
        QString tip = task.upload
            ? QStringLiteral("本地：%1\n远端：%2").arg(task.localPath, task.remotePath)
            : QStringLiteral("远端：%1\n本地：%2").arg(task.remotePath, task.localPath);
        if (!task.error.isEmpty())
            tip += QStringLiteral("\n错误：%1").arg(task.error);
        item->setToolTip(tip);
        if (task.id == selectedId)
            list->setCurrentItem(item);
    };
    if (currentTransferTask_) {
        ++activeCount;
        addTask(*currentTransferTask_);
    }
    for (const TransferTask &task : pendingTransferTasks_) {
        ++pendingCount;
        addTask(task);
    }
    for (const TransferTask &task : finishedTransferTasks_) {
        if (task.state == TransferTask::State::Succeeded)
            ++successCount;
        else if (task.state == TransferTask::State::Canceled)
            ++canceledCount;
        addTask(task);
    }
    for (const TransferTask &task : failedTransferTasks_) {
        if (!shownIds.contains(task.id))
            addTask(task);
    }
    if (summary) {
        QString text =
            QStringLiteral("传输中 %1 · 等待 %2 · 成功 %3 · 失败 %4")
                .arg(activeCount)
                .arg(pendingCount)
                .arg(successCount)
                .arg(failedTransferTasks_.size());
        if (canceledCount > 0)
            text += QStringLiteral(" · 已取消 %1").arg(canceledCount);
        summary->setText(text);
    }

    updateTransferQueueSelectionControls();
    const bool canModify =
        !transferCancelRequested_ && !closedByUser_ && !shutdownRequested_;
    auto *pause =
        transferQueueDialog_->findChild<QPushButton *>(QStringLiteral("sftpQueuePauseButton"));
    auto *retry =
        transferQueueDialog_->findChild<QPushButton *>(QStringLiteral("sftpQueueRetryButton"));
    if (pause) {
        pause->setText(transferPaused_ ? QStringLiteral("继续")
                                       : QStringLiteral("暂停"));
        pause->setEnabled(canModify && transferRemaining_ > 0);
    }
    if (retry) {
        retry->setText(QStringLiteral("重试失败项（%1）")
                           .arg(failedTransferTasks_.size()));
        retry->setEnabled(!failedTransferTasks_.isEmpty() && ready_ && !busy_
                          && !reconnecting_ && !connectionClosed_ && !closedByUser_
                          && !shutdownRequested_);
    }
}

void SftpPanel::showTransferQueueDialog()
{
    if (closedByUser_ || shutdownRequested_)
        return;
    if (!transferQueueDialog_) {
        auto *dialog = new QDialog(this);
        dialog->setObjectName(QStringLiteral("sftpTransferQueueDialog"));
        dialog->setWindowTitle(QStringLiteral("传输队列"));
        dialog->setModal(false);
        dialog->resize(620, 360);
        auto *layout = new QVBoxLayout(dialog);
        layout->setContentsMargins(14, 12, 14, 12);
        layout->setSpacing(8);
        auto *summary = new QLabel(dialog);
        summary->setObjectName(QStringLiteral("sftpTransferQueueSummary"));
        summary->setTextFormat(Qt::PlainText);
        layout->addWidget(summary);
        auto *list = new QListWidget(dialog);
        list->setObjectName(QStringLiteral("sftpTransferQueueList"));
        list->setAlternatingRowColors(true);
        layout->addWidget(list, 1);
        auto *buttons = new QHBoxLayout;
        buttons->setSpacing(8);
        auto makeButton = [&](const QString &text, const QString &name) {
            auto *button = new QPushButton(text, dialog);
            button->setObjectName(name);
            button->setProperty("role", "small");
            button->setFixedHeight(24);
            button->setFocusPolicy(Qt::NoFocus);
            button->setCursor(Qt::PointingHandCursor);
            buttons->addWidget(button);
            return button;
        };
        auto *moveUp = makeButton(QStringLiteral("上移"),
                                  QStringLiteral("sftpQueueMoveUpButton"));
        auto *moveDown = makeButton(QStringLiteral("下移"),
                                    QStringLiteral("sftpQueueMoveDownButton"));
        auto *remove = makeButton(QStringLiteral("移除等待项"),
                                  QStringLiteral("sftpQueueRemoveButton"));
        auto *retry = makeButton(QStringLiteral("重试失败项"),
                                 QStringLiteral("sftpQueueRetryButton"));
        buttons->addStretch(1);
        auto *pause = makeButton(QStringLiteral("暂停"),
                                 QStringLiteral("sftpQueuePauseButton"));
        auto *close = makeButton(QStringLiteral("关闭"),
                                 QStringLiteral("sftpQueueCloseButton"));
        layout->addLayout(buttons);
        transferQueueDialog_ = dialog;
        connect(list, &QListWidget::itemSelectionChanged, this,
                [this]() { updateTransferQueueSelectionControls(); });
        connect(moveUp, &QPushButton::clicked, this, [this]() {
            const quint64 id = selectedTransferTaskId();
            if (id != 0)
                movePendingTransfer(id, -1);
        });
        connect(moveDown, &QPushButton::clicked, this, [this]() {
            const quint64 id = selectedTransferTaskId();
            if (id != 0)
                movePendingTransfer(id, 1);
        });
        connect(remove, &QPushButton::clicked, this, [this]() {
            const quint64 id = selectedTransferTaskId();
            if (id != 0)
                removePendingTransfer(id);
        });
        connect(retry, &QPushButton::clicked, this, [this]() {
            if (!failedTransferTasks_.isEmpty())
                retryFailedTransfers(failedTransferTasks_);
        });
        connect(pause, &QPushButton::clicked, this,
                [this]() { setTransferPaused(!transferPaused_); });
        connect(close, &QPushButton::clicked, dialog, &QDialog::close);
        connect(this, &SftpPanel::transferQueueChanged, dialog,
                [this]() { refreshTransferQueueDialog(); });
        updateTransferControls();
    }
    transferQueueDialog_->show();
    transferQueueDialog_->raise();
    transferQueueDialog_->activateWindow();
    refreshTransferQueueDialog();
}

bool SftpPanel::confirmCloseWithPendingEdits()
{
    if (!editManager_ || !editManager_->hasPendingEdits())
        return true;
    return ZDialog::confirm(
        this, QStringLiteral("关闭 SFTP"),
        QStringLiteral("仍有 %1 个文件的本地修改尚未上传完成。\n"
                       "关闭侧栏后将停止自动上传并清理临时文件。\n\n继续关闭？")
            .arg(editManager_->pendingEditCount()),
        QStringLiteral("继续关闭"));
}

void SftpPanel::requestUserClose()
{
    if (closedByUser_ || shutdownRequested_)
        return;
    QPointer<SftpPanel> guard(this);
    if (!confirmCloseWithPendingEdits() || !guard || guard->closedByUser_
        || guard->shutdownRequested_) {
        return;
    }
    guard->closedByUser_ = true;
    emit guard->closed();
}

SftpPanel::EntrySelection SftpPanel::entrySelection(const QTreeWidgetItem &item) const
{
    const QString storedPath = item.data(0, RemotePathRole).toString();
    const QString remotePath = storedPath.isEmpty()
        ? joinRemotePath(currentPath_, item.text(0))
        : storedPath;
    return {QFileInfo(remotePath).fileName(), remotePath,
            item.data(0, EntrySizeRole).toLongLong(),
            item.data(0, IsDirectoryRole).toBool(),
            item.data(0, IsSymlinkRole).toBool(),
            item.data(0, EntryModeRole).toUInt(),
            item.data(0, EntryMtimeRole).toUInt(),
            item.data(0, IsRegularFileRole).toBool()};
}

void SftpPanel::uploadFiles()
{
    if (!canOperate())
        return;
    if (searchActive_) {
        ZDialog::information(
            this, QStringLiteral("上传"),
            QStringLiteral("当前显示为搜索结果，请先点击“返回目录”后再上传，以便检查同名文件。"));
        return;
    }
    QPointer<SftpPanel> guard(this);
    setBusy(true);
    setStatus(QStringLiteral("选择要上传的文件…"));
    const QStringList files = QFileDialog::getOpenFileNames(
        this, QStringLiteral("选择要上传的文件"), QString(),
        QStringLiteral("所有文件 (*)"));
    if (!guard)
        return;
    setBusy(false);
    if (!canOperate() || files.isEmpty())
        return;
    startLocalUploads(files, QStringList());
}

void SftpPanel::uploadDirectory()
{
    if (!canOperate())
        return;
    if (searchActive_) {
        ZDialog::information(
            this, QStringLiteral("上传目录"),
            QStringLiteral("当前显示为搜索结果，请先点击“返回目录”后再上传目录。"));
        return;
    }
    QPointer<SftpPanel> guard(this);
    setBusy(true);
    setStatus(QStringLiteral("选择要上传的目录…"));
    const QString directory = QFileDialog::getExistingDirectory(
        this, QStringLiteral("选择要上传的目录"), QDir::homePath());
    if (!guard)
        return;
    setBusy(false);
    if (!canOperate() || directory.isEmpty())
        return;
    uploadLocalDirectoryTo(directory, currentPath_);
}

void SftpPanel::uploadLocalDirectoryTo(const QString &localDirectory,
                                       const QString &remoteDirectory)
{
    if (!canOperate() || !tree_)
        return;
    if (searchActive_) {
        ZDialog::information(
            this, QStringLiteral("上传目录"),
            QStringLiteral("当前显示为搜索结果，请先点击“返回目录”后再上传目录。"));
        return;
    }
    const QFileInfo localInfo(QDir::cleanPath(localDirectory));
    if (!localInfo.exists() || !localInfo.isDir()) {
        showError(QStringLiteral("上传目录"),
                  QStringLiteral("本地目录不存在或不是目录：\n%1").arg(localDirectory));
        return;
    }
    const QString remoteBase = normalizedRemotePath(remoteDirectory);
    if (remoteBase != currentPath_) {
        showError(QStringLiteral("上传目录"),
                  QStringLiteral("请先进入目标目录后再上传目录。"));
        return;
    }
    const QString topName = localInfo.fileName();
    if (topName.isEmpty()) {
        showError(QStringLiteral("上传目录"),
                  QStringLiteral("无法确定要上传的目录名称。"));
        return;
    }
    if (currentDirectoryHasEntry(topName)) {
        ZDialog::information(
            this, QStringLiteral("上传目录"),
            QStringLiteral("远端目录中已存在同名条目：\n%1").arg(topName));
        return;
    }

    QStringList remoteDirectories;
    QVector<LocalUploadFile> files;
    int skipped = 0;
    QString error;
    if (!collectLocalUploadDirectory(
            localInfo.absoluteFilePath(), joinRemotePath(remoteBase, topName),
            &remoteDirectories, &files, &skipped, &error)) {
        showError(QStringLiteral("上传目录"), error);
        return;
    }
    clearUploadDirectoryState();
    uploadDirectoryBatch_ = false;
    uploadDirectoryBatchSkipped_ = 0;
    uploadPlanHasDirectories_ = true;
    uploadDirectoryPendingDirs_ = remoteDirectories;
    uploadDirectoryFiles_ = files;
    uploadDirectorySkipped_ = skipped;
    uploadDirectoryActive_ = true;
    uploadDirectoryCancelRequested_ = false;
    transferCancelRequested_ = false;
    transferTotal_ = 0;
    cancelButton_->setEnabled(true);
    cancelButton_->show();
    progressBar_->setRange(0, 0);
    progressBar_->show();
    setBusy(true);
    setStatus(QStringLiteral("正在上传目录…"));
    startUploadDirectoryNext();
}

bool SftpPanel::collectLocalUploadDirectory(
    const QString &localDirectory, const QString &remoteDirectory,
    QStringList *remoteDirectories, QVector<LocalUploadFile> *files,
    int *skipped, QString *error)
{
    if (!remoteDirectories || !files || !skipped)
        return false;
    constexpr int kMaxUploadDepth = 64;
    constexpr int kMaxUploadDirs = 20000;

    const QFileInfo rootInfo(localDirectory);
    if (rootInfo.isSymLink()) {
        if (error)
            *error = QStringLiteral("不能上传符号链接目录：%1").arg(localDirectory);
        return false;
    }
    if (!rootInfo.isDir()) {
        if (error)
            *error = QStringLiteral("本地路径不是目录：%1").arg(localDirectory);
        return false;
    }

    struct DirFrame {
        QString localPath;
        QString remotePath;
        int depth = 0;
    };
    QSet<QPair<quint64, quint64>> visitedDirs;
    QVector<DirFrame> stack;
    stack.append(DirFrame{localDirectory, remoteDirectory, 0});

    while (!stack.isEmpty()) {
        const DirFrame frame = stack.takeLast();
        if (frame.depth > kMaxUploadDepth) {
            if (error) {
                *error = QStringLiteral("本地目录嵌套过深（超过 %1 层）")
                             .arg(kMaxUploadDepth);
            }
            return false;
        }
#ifdef Q_OS_UNIX
        struct stat st {};
        const QByteArray native = QFile::encodeName(frame.localPath);
        if (::lstat(native.constData(), &st) != 0) {
            if (error)
                *error = QStringLiteral("无法读取本地目录：%1").arg(frame.localPath);
            return false;
        }
        if (S_ISLNK(st.st_mode)) {
            if (frame.depth == 0) {
                if (error) {
                    *error = QStringLiteral("不能上传符号链接目录：%1")
                                 .arg(frame.localPath);
                }
                return false;
            }
            ++*skipped;
            continue;
        }
        if (!S_ISDIR(st.st_mode)) {
            if (frame.depth == 0) {
                if (error) {
                    *error = QStringLiteral("本地路径不是目录：%1")
                                 .arg(frame.localPath);
                }
                return false;
            }
            ++*skipped;
            continue;
        }
        const auto key = qMakePair(static_cast<quint64>(st.st_dev),
                                   static_cast<quint64>(st.st_ino));
        if (visitedDirs.contains(key)) {
            // A bind mount or FUSE directory loop resolves to an inode that
            // was already visited; skipping it prevents an infinite walk.
            ++*skipped;
            continue;
        }
        visitedDirs.insert(key);
#endif
        const QFileInfo directoryInfo(frame.localPath);
        if (!directoryInfo.isReadable() || !directoryInfo.isExecutable()) {
            if (error)
                *error = QStringLiteral("无法读取本地目录：%1").arg(frame.localPath);
            return false;
        }
        if (remoteDirectories->size() >= kMaxUploadDirs) {
            if (error) {
                *error = QStringLiteral("本地子目录数量超过上限（%1）").arg(kMaxUploadDirs);
            }
            return false;
        }
        remoteDirectories->append(frame.remotePath);
        const QFileInfoList entries =
            QDir(frame.localPath).entryInfoList(
                QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                QDir::DirsFirst | QDir::Name | QDir::IgnoreCase);
        QVector<DirFrame> childDirs;
        for (const QFileInfo &entry : entries) {
            if (entry.isSymLink()) {
                ++*skipped;
                continue;
            }
            const QString remoteChild =
                joinRemotePath(frame.remotePath, entry.fileName());
            if (entry.isDir()) {
                if (remoteDirectories->size() + stack.size() + childDirs.size()
                    >= static_cast<int>(kMaxUploadDirs)) {
                    if (error) {
                        *error = QStringLiteral("本地子目录数量超过上限（%1）")
                                     .arg(kMaxUploadDirs);
                    }
                    return false;
                }
                childDirs.append(DirFrame{entry.absoluteFilePath(), remoteChild,
                                          frame.depth + 1});
            } else if (entry.isFile()) {
                if (files->size() >= kMaxUploadFiles) {
                    if (error) {
                        *error = QStringLiteral("本地文件数量超过上限（%1）")
                                     .arg(kMaxUploadFiles);
                    }
                    return false;
                }
                LocalUploadFile file;
                file.localPath = entry.absoluteFilePath();
                file.remotePath = remoteChild;
                files->append(file);
            } else {
                ++*skipped;
            }
        }
        for (int i = childDirs.size() - 1; i >= 0; --i)
            stack.append(childDirs.at(i));
    }
    return true;
}

void SftpPanel::startUploadDirectoryNext()
{
    if (!uploadDirectoryActive_)
        return;
    if (uploadDirectoryPendingDirs_.isEmpty()) {
        if (uploadDirectoryFiles_.isEmpty()) {
            const bool hasDirectories = uploadPlanHasDirectories_;
            const int skipped = uploadDirectorySkipped_;
            clearUploadDirectoryState();
            progressBar_->hide();
            cancelButton_->hide();
            QString status = hasDirectories ? QStringLiteral("目录上传完成")
                                            : QStringLiteral("上传完成");
            if (skipped > 0) {
                status +=
                    QStringLiteral("（跳过 %1 个符号链接或特殊文件）").arg(skipped);
            }
            setStatus(status);
            setBusy(false);
            navigate(currentPath_);
            return;
        }
        startUploadDirectoryFiles();
        return;
    }
    const QString remoteDirectory = uploadDirectoryPendingDirs_.takeFirst();
    setStatus(QStringLiteral("正在创建目录 %1")
                  .arg(QFileInfo(remoteDirectory).fileName()));
    client_->createDirectory(remoteDirectory);
}

void SftpPanel::startUploadDirectoryFiles()
{
    if (!uploadDirectoryActive_)
        return;
    const QVector<LocalUploadFile> files = uploadDirectoryFiles_;
    const int skipped = uploadDirectorySkipped_;
    uploadDirectoryActive_ = false;
    uploadDirectoryPendingDirs_.clear();
    uploadDirectoryFiles_.clear();
    uploadDirectorySkipped_ = 0;
    uploadDirectoryBatch_ = uploadPlanHasDirectories_;
    uploadDirectoryBatchSkipped_ = skipped;
    transfersAreUploads_ = true;
    QVector<TransferTask> tasks;
    tasks.reserve(files.size());
    for (const LocalUploadFile &file : files) {
        TransferTask task;
        task.upload = true;
        task.localPath = file.localPath;
        task.remotePath = file.remotePath;
        task.allowOverwrite = file.allowOverwrite;
        tasks.append(task);
    }
    submitTransferBatch(tasks,
                        uploadPlanHasDirectories_ ? QStringLiteral("正在上传目录…")
                                                   : QStringLiteral("正在上传…"),
                        true);
}

void SftpPanel::clearUploadDirectoryState()
{
    uploadDirectoryActive_ = false;
    uploadDirectoryCancelRequested_ = false;
    uploadPlanHasDirectories_ = false;
    uploadDirectoryPendingDirs_.clear();
    uploadDirectoryFiles_.clear();
    uploadDirectorySkipped_ = 0;
}

void SftpPanel::startLocalFileUploads(const QStringList &files)
{
    if (!canOperate() || searchActive_ || files.isEmpty())
        return;
    QPointer<SftpPanel> guard(this);
    const QString directory = currentPath_;
    setBusy(true);
    setStatus(QStringLiteral("准备上传…"));
    bool keepBusy = false;
    const auto resetBusy = qScopeGuard([guard, &keepBusy]() {
        if (keepBusy || !guard || !guard->ready_)
            return;
        if (guard->connectionClosed_ || guard->reconnecting_
            || guard->uploadDirectoryActive_ || guard->directoryDownloadActive_
            || guard->deleteScanActive_ || guard->deleteBatchActive_
            || guard->permissionBatchActive_ || guard->copyJob_
            || guard->moveInProgress_ || guard->searchActive_
            || guard->searchRunning_ || guard->transferRemaining_ > 0
            || guard->currentTransferTask_.has_value()) {
            return;
        }
        guard->setBusy(false);
    });

    QStringList localNames;
    QSet<QString> seenLocalNames;
    QStringList duplicateNames;
    for (const QString &file : files) {
        const QString name = QFileInfo(file).fileName();
        if (seenLocalNames.contains(name)) {
            if (!duplicateNames.contains(name))
                duplicateNames.append(name);
        } else {
            seenLocalNames.insert(name);
            localNames.append(name);
        }
    }
    if (!duplicateNames.isEmpty()) {
        ZDialog::information(
            this, QStringLiteral("上传"),
            QStringLiteral("所选文件包含同名文件，无法上传到同一目录：\n%1")
                .arg(limitedNameList(duplicateNames)));
        return;
    }

    QSet<QString> existingRemoteNames;
    QSet<QString> existingRemoteDirectories;
    collectCurrentRemoteEntryNames(&existingRemoteNames, &existingRemoteDirectories);
    QStringList directoryConflicts;
    for (const QString &name : localNames) {
        if (existingRemoteDirectories.contains(name))
            directoryConflicts.append(name);
    }
    if (!directoryConflicts.isEmpty()) {
        ZDialog::information(
            this, QStringLiteral("上传"),
            QStringLiteral("远端目录中存在同名目录，无法用文件覆盖：\n%1")
                .arg(limitedNameList(directoryConflicts)));
        return;
    }
    QStringList conflicts;
    for (const QString &name : localNames) {
        if (existingRemoteNames.contains(name))
            conflicts.append(name);
    }
    if (!conflicts.isEmpty()
        && !ZDialog::confirm(
            this, QStringLiteral("上传"),
            QStringLiteral("远端目录中已存在以下文件：\n%1\n\n继续将覆盖这些文件，上传完成前原文件不会被修改。")
                .arg(limitedNameList(conflicts)),
            QStringLiteral("覆盖"))) {
        return;
    }
    if (!guard || !guard->ready_ || guard->closedByUser_ || guard->shutdownRequested_
        || guard->connectionClosed_ || guard->reconnecting_ || guard->searchActive_
        || guard->searchRunning_ || guard->uploadDirectoryActive_
        || guard->directoryDownloadActive_ || guard->deleteScanActive_
        || guard->deleteBatchActive_ || guard->permissionBatchActive_
        || guard->copyJob_ || guard->moveInProgress_
        || guard->currentPath_ != directory || guard->currentTransferTask_.has_value()
        || guard->transferRemaining_ > 0) {
        return;
    }
    QSet<QString> overwriteNames;
    for (const QString &name : conflicts)
        overwriteNames.insert(name);

    if (files.size() > kMaxUploadFiles) {
        showError(QStringLiteral("上传"),
                  QStringLiteral("所选文件数量超过上限（%1）").arg(kMaxUploadFiles));
        return;
    }
    transfersAreUploads_ = true;
    QVector<TransferTask> tasks;
    tasks.reserve(files.size());
    for (const QString &file : files) {
        const QString name = QFileInfo(file).fileName();
        const QString remote = joinRemotePath(directory, name);
        TransferTask task;
        task.upload = true;
        task.localPath = file;
        task.remotePath = remote;
        task.allowOverwrite = overwriteNames.contains(name);
        tasks.append(task);
    }
    submitTransferBatch(tasks, QStringLiteral("正在上传…"), true);
    keepBusy = true;
}

void SftpPanel::startLocalUploads(const QStringList &files,
                                  const QStringList &directories)
{
    if (!canOperate() || searchActive_ || (files.isEmpty() && directories.isEmpty()))
        return;
    if (directories.isEmpty()) {
        startLocalFileUploads(files);
        return;
    }
    QPointer<SftpPanel> guard(this);
    const QString targetDirectory = currentPath_;
    setBusy(true);
    setStatus(QStringLiteral("准备上传…"));
    bool keepBusy = false;
    const auto resetBusy = qScopeGuard([guard, &keepBusy]() {
        if (keepBusy || !guard || !guard->ready_)
            return;
        if (guard->connectionClosed_ || guard->reconnecting_
            || guard->uploadDirectoryActive_ || guard->directoryDownloadActive_
            || guard->deleteScanActive_ || guard->deleteBatchActive_
            || guard->permissionBatchActive_ || guard->copyJob_
            || guard->moveInProgress_ || guard->searchActive_
            || guard->searchRunning_ || guard->transferRemaining_ > 0
            || guard->currentTransferTask_.has_value()) {
            return;
        }
        guard->setBusy(false);
    });

    for (const QString &file : files) {
        const QFileInfo info(file);
        if (!info.exists() || !info.isFile())
            return;
    }
    for (const QString &directory : directories) {
        const QFileInfo info(directory);
        if (!info.exists() || !info.isDir())
            return;
    }

    QSet<QString> seenLocalNames;
    QStringList duplicateNames;
    for (const QString &path : files + directories) {
        const QString name = QFileInfo(path).fileName();
        if (seenLocalNames.contains(name)) {
            if (!duplicateNames.contains(name))
                duplicateNames.append(name);
        } else {
            seenLocalNames.insert(name);
        }
    }
    if (!duplicateNames.isEmpty()) {
        ZDialog::information(
            this, QStringLiteral("上传"),
            QStringLiteral("所选条目包含同名文件或目录，无法上传到同一目录：\n%1")
                .arg(limitedNameList(duplicateNames)));
        return;
    }

    QSet<QString> existingRemoteNames;
    QSet<QString> existingRemoteDirectories;
    collectCurrentRemoteEntryNames(&existingRemoteNames, &existingRemoteDirectories);
    QStringList directoryConflicts;
    for (const QString &directory : directories) {
        const QString name = QFileInfo(directory).fileName();
        if (existingRemoteNames.contains(name)
            || existingRemoteDirectories.contains(name)) {
            directoryConflicts.append(name);
        }
    }
    if (!directoryConflicts.isEmpty()) {
        ZDialog::information(
            this, QStringLiteral("上传"),
            QStringLiteral("远端目录中已存在同名条目，无法上传目录：\n%1")
                .arg(limitedNameList(directoryConflicts)));
        return;
    }
    QStringList directoryNameConflicts;
    for (const QString &file : files) {
        const QString name = QFileInfo(file).fileName();
        if (existingRemoteDirectories.contains(name))
            directoryNameConflicts.append(name);
    }
    if (!directoryNameConflicts.isEmpty()) {
        ZDialog::information(
            this, QStringLiteral("上传"),
            QStringLiteral("远端目录中存在同名目录，无法用文件覆盖：\n%1")
                .arg(limitedNameList(directoryNameConflicts)));
        return;
    }
    QStringList conflicts;
    for (const QString &file : files) {
        const QString name = QFileInfo(file).fileName();
        if (existingRemoteNames.contains(name))
            conflicts.append(name);
    }
    if (!conflicts.isEmpty()
        && !ZDialog::confirm(
            this, QStringLiteral("上传"),
            QStringLiteral("远端目录中已存在以下文件：\n%1\n\n继续将覆盖这些文件，上传完成前原文件不会被修改。")
                .arg(limitedNameList(conflicts)),
            QStringLiteral("覆盖"))) {
        return;
    }
    if (!guard || !guard->ready_ || guard->closedByUser_ || guard->shutdownRequested_
        || guard->connectionClosed_ || guard->reconnecting_ || guard->searchActive_
        || guard->searchRunning_ || guard->uploadDirectoryActive_
        || guard->directoryDownloadActive_ || guard->deleteScanActive_
        || guard->deleteBatchActive_ || guard->permissionBatchActive_
        || guard->copyJob_ || guard->moveInProgress_
        || guard->currentPath_ != targetDirectory
        || guard->currentTransferTask_.has_value() || guard->transferRemaining_ > 0) {
        return;
    }

    QSet<QString> overwriteNames;
    for (const QString &name : conflicts)
        overwriteNames.insert(name);

    QStringList remoteDirectories;
    QVector<LocalUploadFile> uploadFiles;
    int skipped = 0;
    QString error;
    for (const QString &directory : directories) {
        const QFileInfo info(directory);
        if (!collectLocalUploadDirectory(
                info.absoluteFilePath(),
                joinRemotePath(targetDirectory, info.fileName()),
                &remoteDirectories, &uploadFiles, &skipped, &error)) {
            showError(QStringLiteral("上传目录"), error);
            return;
        }
    }
    for (const QString &file : files) {
        if (uploadFiles.size() >= kMaxUploadFiles) {
            showError(QStringLiteral("上传"),
                      QStringLiteral("所选文件数量超过上限（%1）").arg(kMaxUploadFiles));
            return;
        }
        const QFileInfo info(file);
        LocalUploadFile upload;
        upload.localPath = info.absoluteFilePath();
        upload.remotePath = joinRemotePath(targetDirectory, info.fileName());
        upload.allowOverwrite = overwriteNames.contains(info.fileName());
        uploadFiles.append(upload);
    }

    clearUploadDirectoryState();
    uploadDirectoryBatch_ = false;
    uploadDirectoryBatchSkipped_ = 0;
    uploadPlanHasDirectories_ = !remoteDirectories.isEmpty();
    uploadDirectoryPendingDirs_ = remoteDirectories;
    uploadDirectoryFiles_ = uploadFiles;
    uploadDirectorySkipped_ = skipped;
    uploadDirectoryActive_ = true;
    uploadDirectoryCancelRequested_ = false;
    transferCancelRequested_ = false;
    transferTotal_ = 0;
    cancelButton_->setEnabled(true);
    cancelButton_->show();
    progressBar_->setRange(0, 0);
    progressBar_->show();
    setBusy(true);
    setStatus(QStringLiteral("正在上传…"));
    keepBusy = true;
    startUploadDirectoryNext();
}

void SftpPanel::uploadLocalFilesToDirectory(const QStringList &paths, const QString &directory)
{
    if (paths.isEmpty() || shutdownRequested_ || closedByUser_)
        return;
    const QString requestedDirectory = directory.trimmed();
    QStringList files;
    QStringList directories;
    for (const QString &path : paths) {
        const QFileInfo info(path);
        const QString absolutePath = localUploadPath(info);
        if (info.isFile())
            files.append(absolutePath);
        else if (info.isDir())
            directories.append(absolutePath);
        else
            return;
    }
    if (files.isEmpty() && directories.isEmpty())
        return;
    if (connectionClosed_) {
        const int items = files.size() + directories.size();
        setStatus(QStringLiteral("SFTP 连接已断开"), true);
        showError(QStringLiteral("上传失败"),
                  QStringLiteral("SFTP 连接已断开，无法上传 %1 项。\n"
                                 "请先重新连接当前会话。")
                      .arg(items));
        return;
    }
    if (!pendingUploads_.isEmpty()
        && pendingUploads_.last().directory == requestedDirectory) {
        pendingUploads_.last().files.append(files);
        pendingUploads_.last().directories.append(directories);
    } else {
        PendingUpload pending;
        pending.files = files;
        pending.directories = directories;
        pending.directory = requestedDirectory;
        pendingUploads_.append(pending);
    }
    maybeStartPendingUpload();
}

QString SftpPanel::pendingUploadTarget(const PendingUpload &pending) const
{
    return pending.directory.isEmpty()
        ? homePath_
        : normalizedRemotePath(resolveSftpStartPath(pending.directory, homePath_));
}

int SftpPanel::pendingUploadItemCount() const
{
    int total = 0;
    for (const PendingUpload &pending : pendingUploads_)
        total += pending.files.size() + pending.directories.size();
    return total;
}

void SftpPanel::removePendingUploadsForTarget(const QString &target, int *batches, int *items)
{
    if (batches)
        *batches = 0;
    if (items)
        *items = 0;
    const QString normalizedTarget = normalizedRemotePath(target);
    for (int i = 0; i < pendingUploads_.size();) {
        const PendingUpload &pending = pendingUploads_.at(i);
        if (pendingUploadTarget(pending) == normalizedTarget) {
            if (batches)
                ++*batches;
            if (items)
                *items += pending.files.size() + pending.directories.size();
            pendingUploads_.removeAt(i);
        } else {
            ++i;
        }
    }
}

void SftpPanel::maybeStartPendingUpload()
{
    if (pendingUploads_.isEmpty() || closedByUser_ || shutdownRequested_
        || searchRunning_) {
        return;
    }
    if (!ready_) {
        if (!connectionClosed_) {
            setStatus(QStringLiteral("等待 SFTP 连接后上传 %1 项…")
                          .arg(pendingUploadItemCount()));
        }
        return;
    }
    if (busy_)
        return;
    const bool hadSearch = searchActive_;
    if (hadSearch)
        resetSearchState();
    const PendingUpload &pending = pendingUploads_.first();
    const QString target = pendingUploadTarget(pending);
    if (target.isEmpty()) {
        const PendingUpload failed = pendingUploads_.takeFirst();
        Q_UNUSED(failed)
        setStatus(QStringLiteral("上传目标不可用"), true);
        QPointer<SftpPanel> guard(this);
        showError(QStringLiteral("上传失败"),
                  QStringLiteral("无法确定上传目标目录，上传已取消。"));
        if (!guard)
            return;
        QTimer::singleShot(0, guard.data(), [guard]() {
            if (guard)
                guard->maybeStartPendingUpload();
        });
        return;
    }
    if (hadSearch || currentPath_ != target) {
        navigate(target);
        if (busy_)
            setStatus(QStringLiteral("正在打开上传目标目录…"));
        return;
    }
    const PendingUpload request = pendingUploads_.takeFirst();
    startLocalUploads(request.files, request.directories);
}

bool SftpPanel::canAcceptLocalFileDrop() const
{
    return canOperate() && !searchActive_ && !searchRunning_;
}

void SftpPanel::dragEnterEvent(QDragEnterEvent *event)
{
    const QStringList files = localFilesFromDrop(event->mimeData());
    if (!canAcceptLocalFileDrop() || files.isEmpty() || !acceptLocalFileCopy(event))
        event->ignore();
}

void SftpPanel::dragMoveEvent(QDragMoveEvent *event)
{
    const QStringList files = localFilesFromDrop(event->mimeData());
    if (!canAcceptLocalFileDrop() || files.isEmpty() || !acceptLocalFileCopy(event))
        event->ignore();
}

void SftpPanel::dropEvent(QDropEvent *event)
{
    const QStringList files = localFilesFromDrop(event->mimeData());
    if (!canAcceptLocalFileDrop() || files.isEmpty()) {
        event->ignore();
        return;
    }
    if (!acceptLocalFileCopy(event)) {
        event->ignore();
        return;
    }
    uploadLocalFilesToDirectory(files, currentPath_);
}

bool SftpPanel::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::MouseButtonPress
        && tree_ && (watched == tree_ || watched == tree_->viewport())) {
        auto *mouseEvent = static_cast<QMouseEvent *>(event);
        if (mouseEvent->button() == Qt::BackButton) {
            navigateHistory(-1);
            return true;
        }
        if (mouseEvent->button() == Qt::ForwardButton) {
            navigateHistory(1);
            return true;
        }
    }
    if (event->type() == QEvent::MouseButtonPress && editingPath_ && pathEditBar_) {
        auto *mouseEvent = static_cast<QMouseEvent *>(event);
        const QPoint global = mouseGlobalPosition(mouseEvent);
        if (!pathEditBar_->rect().contains(pathEditBar_->mapFromGlobal(global))
            && !QApplication::activeModalWidget()
            && !QApplication::activePopupWidget()) {
            finishPathEdit();
        }
    }
    if (event->type() == QEvent::MouseButtonDblClick) {
        auto *mouseEvent = static_cast<QMouseEvent *>(event);
        auto *widget = qobject_cast<QWidget *>(watched);
        if (mouseEvent->button() == Qt::LeftButton && widget
            && (widget == crumbBar_
                || (crumbBar_ && crumbBar_->isAncestorOf(widget)))) {
            beginPathEdit();
            return true;
        }
    }
    if (pathEdit_ && watched == pathEdit_ && event->type() == QEvent::KeyPress) {
        auto *keyEvent = static_cast<QKeyEvent *>(event);
        if (keyEvent->key() == Qt::Key_Escape) {
            finishPathEdit();
            return true;
        }
        if (keyEvent->key() == Qt::Key_Return || keyEvent->key() == Qt::Key_Enter) {
            commitPathEdit();
            return true;
        }
    }
    if (tree_ && watched == tree_ && event->type() == QEvent::KeyPress) {
        auto *keyEvent = static_cast<QKeyEvent *>(event);
        if (keyEvent->modifiers() == Qt::AltModifier) {
            if (keyEvent->key() == Qt::Key_Left) {
                navigateHistory(-1);
                return true;
            }
            if (keyEvent->key() == Qt::Key_Right) {
                navigateHistory(1);
                return true;
            }
        }
        if (keyEvent->matches(QKeySequence::Copy) && canOperate()) {
            copySelectedEntries();
            return true;
        }
        if (keyEvent->matches(QKeySequence::Paste) && !clipboardEntries_.isEmpty()
            && canOperate()) {
            pasteClipboard();
            return true;
        }
        if (keyEvent->matches(QKeySequence::SelectAll) && !renamingItem_
            && canOperate()) {
            const int total = displayShowsSearch_ ? searchHits_.size()
                                                  : displayEntries_.size();
            if (total > kSftpSelectAllMaterializeLimit) {
                setStatus(displayShowsSearch_
                              ? QStringLiteral("搜索结果过多（%1 项），请缩小搜索条件后再全选")
                                    .arg(total)
                              : QStringLiteral("目录条目过多（%1 项），请先筛选后再全选")
                                    .arg(total),
                          true);
                return true;
            }
            // Paged listings only materialize the first 500 rows.  Materialize
            // all pages first so Ctrl+A covers entries beyond the first page.
            renderAllEntries();
            QSignalBlocker blocker(tree_);
            std::unique_ptr<QSignalBlocker> selectionBlocker;
            if (QItemSelectionModel *selection = tree_->selectionModel())
                selectionBlocker = std::make_unique<QSignalBlocker>(selection);
            tree_->setUpdatesEnabled(false);
            tree_->clearSelection();
            for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
                QTreeWidgetItem *item = tree_->topLevelItem(i);
                if (!item || item->data(0, IsParentRole).toBool()
                    || item->data(0, IsNewEntryRole).toBool() || item->isHidden()) {
                    continue;
                }
                item->setSelected(true);
            }
            tree_->setUpdatesEnabled(true);
            return true;
        }
        if (keyEvent->key() == Qt::Key_F5 && !renamingItem_ && canOperate()) {
            navigate(currentPath_);
            return true;
        }
        if (keyEvent->key() == Qt::Key_Delete && !renamingItem_ && canOperate()) {
            const QList<EntrySelection> entries = selectedEntries();
            if (!entries.isEmpty()) {
                deleteItems(entries);
                return true;
            }
        }
        if (keyEvent->key() == Qt::Key_F2 && !searchActive_ && canOperate()) {
            QTreeWidgetItem *item = tree_->currentItem();
            if (item && !item->data(0, IsParentRole).toBool()
                && !item->data(0, IsNewEntryRole).toBool()) {
                renameItem(entrySelection(*item));
                return true;
            }
        }
    }
    if (tree_ && watched == tree_->viewport()) {
        switch (event->type()) {
        case QEvent::DragEnter:
            dragEnterEvent(static_cast<QDragEnterEvent *>(event));
            return true;
        case QEvent::DragMove:
            dragMoveEvent(static_cast<QDragMoveEvent *>(event));
            return true;
        case QEvent::Drop:
            dropEvent(static_cast<QDropEvent *>(event));
            return true;
        default:
            break;
        }
    }
    return QWidget::eventFilter(watched, event);
}

QList<SftpPanel::EntrySelection> SftpPanel::selectedEntries() const
{
    QList<EntrySelection> entries;
    if (!tree_)
        return entries;
    for (QTreeWidgetItem *item : tree_->selectedItems()) {
        if (!item || item->data(0, IsParentRole).toBool()
            || item->data(0, IsNewEntryRole).toBool()) {
            continue;
        }
        entries.append(entrySelection(*item));
    }
    return entries;
}

void SftpPanel::copyEntries(const QList<EntrySelection> &entries)
{
    if (entries.isEmpty())
        return;
    clipboardEntries_ = entries;
    const QString pasteShortcut =
        QKeySequence(QKeySequence::Paste).toString(QKeySequence::NativeText);
    setStatus(QStringLiteral("已复制 %1 项，%2 粘贴")
                  .arg(entries.size())
                  .arg(pasteShortcut));
}

void SftpPanel::copyRemotePaths(const QStringList &paths)
{
    if (paths.isEmpty())
        return;
    QClipboard *clipboard = QApplication::clipboard();
    if (!clipboard)
        return;
    clipboard->setText(paths.join(QLatin1Char('\n')));
    setStatus(paths.size() > 1
                  ? QStringLiteral("已复制 %1 个路径").arg(paths.size())
                  : QStringLiteral("已复制路径"));
}

void SftpPanel::copySelectedEntries()
{
    if (!canOperate())
        return;
    copyEntries(selectedEntries());
}

void SftpPanel::pasteClipboard()
{
    if (!canOperate() || clipboardEntries_.isEmpty())
        return;
    if (searchActive_) {
        ZDialog::information(
            this, QStringLiteral("复制"),
            QStringLiteral("当前显示为搜索结果，请先返回目录后再粘贴。"));
        return;
    }

    QSet<QString> usedNames;
    if (currentEntries_) {
        for (const SftpEntry &entry : *currentEntries_)
            usedNames.insert(entry.name);
    }

    QVector<SftpCopyJob::Source> sources;
    int skipped = 0;
    for (const EntrySelection &entry : clipboardEntries_) {
        if (entry.isSymlink || entry.remotePath.isEmpty() || entry.name.isEmpty()) {
            ++skipped;
            continue;
        }
        if (entry.directory) {
            const QString prefix = entry.remotePath.endsWith(QLatin1Char('/'))
                ? entry.remotePath
                : entry.remotePath + QLatin1Char('/');
            if (currentPath_ == entry.remotePath || currentPath_.startsWith(prefix)) {
                showError(QStringLiteral("复制"),
                          QStringLiteral("不能把目录复制到自身或子目录：\n%1")
                              .arg(entry.remotePath));
                return;
            }
        }
        SftpCopyJob::Source source;
        source.remotePath = entry.remotePath;
        source.targetPath = joinRemotePath(
            currentPath_,
            SftpCopyJob::availableCopyName(entry.name, entry.directory, &usedNames));
        source.directory = entry.directory;
        source.size = clampRemoteSize(entry.size);
        sources.append(source);
    }
    if (sources.isEmpty()) {
        ZDialog::information(
            this, QStringLiteral("复制"),
            skipped > 0
                ? QStringLiteral("所选项目均为符号链接或特殊文件，暂不支持复制。")
                : QStringLiteral("所选项目中没有可复制的普通文件或目录。"));
        return;
    }

    startCopyJob(sources, skipped);
}

void SftpPanel::startCopyJob(const QVector<SftpCopyJob::Source> &sources, int skipped)
{
    if (!client_ || sources.isEmpty() || copyJob_ || !canOperate())
        return;
    auto *job = new SftpCopyJob(client_, sources, skipped, this);
    copyJob_ = job;
    connect(job, &SftpCopyJob::statusChanged, this,
            [this](const QString &status) { setStatus(status); });
    connect(job, &SftpCopyJob::progress, this,
            [this](const QString &name, qint64 done, qint64 total) {
                if (total > 0) {
                    const qint64 bounded = qBound<qint64>(0, done, total);
                    const int percent = static_cast<int>(100.0 * bounded / total);
                    progressBar_->setRange(0, 100);
                    progressBar_->setValue(percent);
                    QString label = QStringLiteral("正在复制");
                    if (!name.isEmpty())
                        label += QLatin1Char(' ') + name;
                    setStatus(QStringLiteral("%1 · %2% · %3 / %4")
                                  .arg(label, QString::number(percent),
                                       formatSize(static_cast<quint64>(qMax<qint64>(0, done))),
                                       formatSize(static_cast<quint64>(total))));
                } else {
                    progressBar_->setRange(0, 0);
                    setStatus(name.isEmpty() ? QStringLiteral("正在复制")
                                             : QStringLiteral("正在复制 %1").arg(name));
                }
            });
    connect(job, &SftpCopyJob::finished, this,
            [this, job, sources](bool success, const QString &message, int skippedCount) {
                if (copyJob_ == job) {
                    copyJob_ = nullptr;
                    job->deleteLater();
                }
                progressBar_->hide();
                cancelButton_->hide();
                setBusy(false);
                if (!success) {
                    setStatus(QStringLiteral("复制失败"), true);
                    QPointer<SftpPanel> guard(this);
                    if (!message.contains(QStringLiteral("未能自动清理"))
                        && canOperate()) {
                        const bool retry = ZDialog::confirm(
                            this, QStringLiteral("复制失败"),
                            message + QStringLiteral("\n\n是否重试复制？"),
                            QStringLiteral("重试"));
                        if (!guard)
                            return;
                        if (retry) {
                            if (guard->canOperate())
                                guard->startCopyJob(sources, skippedCount);
                            else
                                guard->showError(QStringLiteral("复制"), message);
                            return;
                        }
                    } else {
                        showError(QStringLiteral("复制"), message);
                    }
                    return;
                }
                pendingNavigationStatus_ = message;
                if (!currentPath_.isEmpty())
                    navigate(currentPath_);
                else
                    setStatus(message);
            });
    connect(job, &SftpCopyJob::canceled, this,
            [this, job](const QString &message, int skippedCount) {
                Q_UNUSED(skippedCount);
                if (copyJob_ == job) {
                    copyJob_ = nullptr;
                    job->deleteLater();
                }
                progressBar_->hide();
                cancelButton_->hide();
                setBusy(false);
                setStatus(QStringLiteral("复制已取消"));
                if (message.contains(QStringLiteral("未能自动清理")))
                    showError(QStringLiteral("取消复制"), message);
            });

    progressBar_->setRange(0, 0);
    progressBar_->show();
    setBusy(true);
    setStatus(QStringLiteral("正在复制…"));
    transferCancelRequested_ = false;
    cancelButton_->setEnabled(true);
    cancelButton_->show();
    job->start();
}

void SftpPanel::downloadItems(QList<EntrySelection> entries)
{
    if (!canOperate())
        return;
    QPointer<SftpPanel> guard(this);
    const auto firstDirectory =
        std::find_if(entries.cbegin(), entries.cend(),
                     [](const EntrySelection &entry) { return entry.directory; });
    if (firstDirectory != entries.cend()) {
        if (entries.size() == 1) {
            downloadDirectory(*firstDirectory);
            return;
        }
        entries.erase(std::remove_if(entries.begin(), entries.end(),
                                     [](const EntrySelection &entry) {
                                         return entry.directory;
                                     }),
                      entries.end());
        ZDialog::information(this, QStringLiteral("下载"),
                             QStringLiteral("暂不支持混合或批量下载目录，仅支持单独选择一个目录或文件。"));
    }
    if (!guard || !canOperate() || entries.isEmpty())
        return;

    const bool singleFile = entries.size() == 1;
    const QString destination = singleFile
        ? QFileDialog::getSaveFileName(this, QStringLiteral("保存文件"),
                                       QDir::home().filePath(entries.first().name),
                                       QString(), nullptr, QFileDialog::DontConfirmOverwrite)
        : QFileDialog::getExistingDirectory(this, QStringLiteral("选择下载目录"), QDir::homePath());
    if (!guard || !canOperate() || destination.isEmpty())
        return;
    bool singleOverwrite = false;
    QSet<QString> batchOverwriteNames;

    if (singleFile) {
        if (QFileInfo(destination).isDir()) {
            ZDialog::information(this, QStringLiteral("下载"),
                                 QStringLiteral("目标位置是一个目录，请选择文件名。"));
            return;
        }
        if (QFileInfo(destination).exists()) {
            QPointer<SftpPanel> confirmGuard(this);
            if (!ZDialog::confirm(
                    this, QStringLiteral("下载"),
                    QStringLiteral("目标文件已存在：\n%1\n\n继续将覆盖该文件，下载完成前原文件不会被修改。")
                        .arg(destination),
                    QStringLiteral("覆盖"))
                || !confirmGuard || !canOperate()) {
                return;
            }
            singleOverwrite = true;
        }
    } else {
        QSet<QString> seenNames;
        QStringList duplicateNames;
        QStringList existingNames;
        QStringList directoryNames;
        const bool caseInsensitive = directoryIsCaseInsensitive(destination);
        for (const EntrySelection &entry : entries) {
            const QString key = caseInsensitive ? entry.name.toCaseFolded() : entry.name;
            if (seenNames.contains(key)) {
                if (!duplicateNames.contains(entry.name))
                    duplicateNames.append(entry.name);
                continue;
            }
            seenNames.insert(key);
            const QString target = QDir(destination).filePath(entry.name);
            const QFileInfo info(target);
            if (info.isDir())
                directoryNames.append(entry.name);
            else if (info.exists())
                existingNames.append(entry.name);
        }
        if (!duplicateNames.isEmpty()) {
            ZDialog::information(
                this, QStringLiteral("下载"),
                QStringLiteral("所选文件包含同名文件，无法批量下载到同一目录：\n%1\n\n"
                               "请分批下载，或分别选择保存位置。")
                    .arg(limitedNameList(duplicateNames)));
            return;
        }
        if (!directoryNames.isEmpty()) {
            ZDialog::information(
                this, QStringLiteral("下载"),
                QStringLiteral("目标目录中存在同名目录，无法写入文件：\n%1")
                    .arg(limitedNameList(directoryNames)));
            return;
        }
        if (!existingNames.isEmpty()) {
            QPointer<SftpPanel> confirmGuard(this);
            if (!ZDialog::confirm(
                    this, QStringLiteral("下载"),
                    QStringLiteral("目标目录中已存在以下文件：\n%1\n\n继续将覆盖这些文件，下载完成前原文件不会被修改。")
                        .arg(limitedNameList(existingNames)),
                    QStringLiteral("覆盖"))
                || !confirmGuard || !canOperate()) {
                return;
            }
        }
        for (const QString &name : existingNames)
            batchOverwriteNames.insert(name);
    }

    transfersAreUploads_ = false;
    QVector<TransferTask> tasks;
    tasks.reserve(entries.size());
    for (const EntrySelection &entry : entries) {
        const QString target = singleFile ? destination : QDir(destination).filePath(entry.name);
        const bool overwrite = singleFile ? singleOverwrite
                                          : batchOverwriteNames.contains(entry.name);
        TransferTask task;
        task.upload = false;
        task.localPath = target;
        task.remotePath = entry.remotePath;
        task.totalSize = clampRemoteSize(entry.size);
        task.allowOverwrite = overwrite;
        tasks.append(task);
    }
    submitTransferBatch(tasks, QStringLiteral("正在下载…"), true);
}

void SftpPanel::downloadDirectory(const EntrySelection &entry)
{
    if (!canOperate() || !entry.directory)
        return;
    if (searchActive_) {
        ZDialog::information(
            this, QStringLiteral("下载目录"),
            QStringLiteral("当前显示为搜索结果，请先点击“返回目录”后再下载目录。"));
        return;
    }
    QPointer<SftpPanel> guard(this);
    const QString parent = QFileDialog::getExistingDirectory(
        this, QStringLiteral("选择下载目录"), QDir::homePath());
    if (!guard || !canOperate() || parent.isEmpty())
        return;
    const QString target = QDir(parent).filePath(entry.name);
    if (QFileInfo::exists(target)) {
        ZDialog::information(
            this, QStringLiteral("下载目录"),
            QStringLiteral("本地目标已存在：\n%1\n\n请选择其他位置或先移除现有条目。")
                .arg(target));
        return;
    }
    downloadDirectoryTo(entry.remotePath, target);
}

void SftpPanel::downloadDirectoryTo(const QString &remotePath, const QString &localPath)
{
    if (!canOperate() || remotePath.isEmpty() || localPath.isEmpty())
        return;
    if (searchActive_) {
        showError(QStringLiteral("下载目录"),
                  QStringLiteral("当前显示为搜索结果，请先返回目录后再下载目录。"));
        return;
    }
    const QString target = QDir::cleanPath(localPath);
    const QFileInfo targetInfo(target);
    if (targetInfo.exists()) {
        showError(QStringLiteral("下载目录"),
                  QStringLiteral("本地目标已存在：\n%1").arg(target));
        return;
    }
    if (!targetInfo.dir().exists()) {
        showError(QStringLiteral("下载目录"),
                  QStringLiteral("本地目标目录不存在：\n%1").arg(targetInfo.dir().path()));
        return;
    }
    clearDirectoryDownloadScan();
    directoryDownloadActive_ = true;
    DirectoryDownloadDirectory root;
    root.remotePath = normalizedRemotePath(remotePath);
    root.localPath = target;
    directoryDownloadPending_.append(root);
    directoryDownloadSeenDirs_.insert(root.remotePath);
    directoryDownloadLocalDirs_.append(target);
    directoryDownloadCancelRequested_ = false;
    transferCancelRequested_ = false;
    transferTotal_ = 0;
    cancelButton_->setEnabled(true);
    cancelButton_->show();
    progressBar_->setRange(0, 0);
    progressBar_->show();
    setBusy(true);
    setStatus(QStringLiteral("正在扫描目录…"));
    requestNextDirectoryDownload();
}

void SftpPanel::requestNextDirectoryDownload()
{
    if (!directoryDownloadActive_)
        return;
    if (directoryDownloadPending_.isEmpty()) {
        finishDirectoryDownloadScan();
        return;
    }
    const DirectoryDownloadDirectory directory = directoryDownloadPending_.takeFirst();
    directoryDownloadCurrentRemote_ = directory.remotePath;
    directoryDownloadCurrentLocal_ = directory.localPath;
    setStatus(QStringLiteral("正在扫描目录… 已发现 %1 个文件")
                  .arg(directoryDownloadFiles_.size()));
    client_->listDirectory(directory.remotePath, false);
}

void SftpPanel::handleDirectoryDownloadListing(
    const QString &path, const QVector<SftpEntry> &entries, const QString &error)
{
    if (!directoryDownloadActive_)
        return;
    if (directoryDownloadCancelRequested_) {
        clearDirectoryDownloadScan();
        progressBar_->hide();
        cancelButton_->hide();
        setBusy(false);
        setStatus(QStringLiteral("目录下载已取消"));
        return;
    }
    if (!error.isEmpty()) {
        abortDirectoryDownload(error);
        return;
    }
    for (const SftpEntry &entry : entries) {
        if (entry.name.isEmpty() || entry.name == QLatin1String(".")
            || entry.name == QLatin1String("..")) {
            continue;
        }
        if (entry.name.contains(QLatin1Char('/'))
            || entry.name.contains(QLatin1Char('\\'))) {
            ++directoryDownloadSkipped_;
            continue;
        }
        if (entry.isSymlink || (!entry.isDirectory && !entry.isRegularFile)) {
            ++directoryDownloadSkipped_;
            continue;
        }
        const QString remoteChild = joinRemotePath(path, entry.name);
        const QString localChild =
            QDir(directoryDownloadCurrentLocal_).filePath(entry.name);
        if (entry.isDirectory) {
            if (directoryDownloadSeenDirs_.contains(remoteChild)) {
                ++directoryDownloadSkipped_;
                continue;
            }
            if (directoryDownloadSeenDirs_.size() + directoryDownloadFiles_.size()
                >= 200000) {
                abortDirectoryDownload(
                    QStringLiteral("目录条目数量超过上限（200000）"));
                return;
            }
            directoryDownloadSeenDirs_.insert(remoteChild);
            DirectoryDownloadDirectory child;
            child.remotePath = remoteChild;
            child.localPath = localChild;
            directoryDownloadPending_.append(child);
            directoryDownloadLocalDirs_.append(localChild);
        } else {
            if (directoryDownloadSeenDirs_.size() + directoryDownloadFiles_.size()
                >= 200000) {
                abortDirectoryDownload(
                    QStringLiteral("目录条目数量超过上限（200000）"));
                return;
            }
            DirectoryDownloadFile file;
            file.remotePath = remoteChild;
            file.localPath = localChild;
            file.size = clampRemoteSize(entry.size);
            directoryDownloadFiles_.append(file);
        }
    }
    requestNextDirectoryDownload();
}

void SftpPanel::finishDirectoryDownloadScan()
{
    if (!directoryDownloadActive_)
        return;
    for (const QString &directory : directoryDownloadLocalDirs_) {
        if (!QDir().mkpath(directory)) {
            abortDirectoryDownload(
                QStringLiteral("无法创建本地目录：%1").arg(directory));
            return;
        }
    }
    const QVector<DirectoryDownloadFile> files = directoryDownloadFiles_;
    const int skipped = directoryDownloadSkipped_;
    clearDirectoryDownloadScan();
    if (files.isEmpty()) {
        progressBar_->hide();
        cancelButton_->hide();
        QString status = QStringLiteral("目录下载完成");
        if (skipped > 0) {
            status += QStringLiteral("（跳过 %1 个符号链接或特殊文件）").arg(skipped);
        }
        setStatus(status);
        setBusy(false);
        return;
    }
    directoryDownloadBatch_ = true;
    directoryDownloadBatchSkipped_ = skipped;
    transfersAreUploads_ = false;
    QVector<TransferTask> tasks;
    tasks.reserve(files.size());
    for (const DirectoryDownloadFile &file : files) {
        TransferTask task;
        task.upload = false;
        task.localPath = file.localPath;
        task.remotePath = file.remotePath;
        task.totalSize = file.size;
        tasks.append(task);
    }
    submitTransferBatch(tasks, QStringLiteral("正在下载目录…"), true);
}

void SftpPanel::abortDirectoryDownload(const QString &error)
{
    if (!directoryDownloadActive_)
        return;
    clearDirectoryDownloadScan();
    progressBar_->hide();
    cancelButton_->hide();
    setBusy(false);
    setStatus(QStringLiteral("目录下载失败"), true);
    showError(QStringLiteral("下载目录"), error);
}

void SftpPanel::clearDirectoryDownloadScan()
{
    directoryDownloadActive_ = false;
    directoryDownloadCancelRequested_ = false;
    directoryDownloadCurrentRemote_.clear();
    directoryDownloadCurrentLocal_.clear();
    directoryDownloadPending_.clear();
    directoryDownloadFiles_.clear();
    directoryDownloadSeenDirs_.clear();
    directoryDownloadLocalDirs_.clear();
    directoryDownloadSkipped_ = 0;
}

void SftpPanel::deleteItems(QList<EntrySelection> entries)
{
    if (!canOperate() || entries.isEmpty())
        return;
    const bool hasDirectory =
        std::any_of(entries.cbegin(), entries.cend(),
                    [](const EntrySelection &entry) {
                        return entry.directory && !entry.isSymlink;
                    });
    if (hasDirectory) {
        startDeleteScan(entries);
        return;
    }
    QPointer<SftpPanel> guard(this);
    if (!confirmDeleteEntries(entries, 0) || !guard || !canOperate())
        return;
    QStringList files;
    files.reserve(entries.size());
    for (const EntrySelection &entry : entries)
        files.append(entry.remotePath);
    beginDeletePlan(files, QStringList(), entries.size(), entries.size() > 1);
}

void SftpPanel::startDeleteScan(const QList<EntrySelection> &entries)
{
    clearDeleteScanState();
    deleteRequestedEntries_ = entries;
    for (const EntrySelection &entry : entries) {
        if (entry.directory && !entry.isSymlink) {
            if (deleteScanSeenDirs_.contains(entry.remotePath))
                continue;
            deleteScanSeenDirs_.insert(entry.remotePath);
            deleteScanTopLevelDirs_.insert(entry.remotePath);
            deleteScanDirectories_.append(entry.remotePath);
            deleteScanPendingDirs_.append(entry.remotePath);
        } else if (!deletePlanFileSet_.contains(entry.remotePath)) {
            deletePlanFileSet_.insert(entry.remotePath);
            deletePlanFiles_.append(entry.remotePath);
        }
    }
    deleteScanActive_ = true;
    setBusy(true);
    progressBar_->setRange(0, 0);
    progressBar_->show();
    setStatus(QStringLiteral("正在检查目录…"));
    requestNextDeleteScanDirectory();
}

void SftpPanel::requestNextDeleteScanDirectory()
{
    if (!deleteScanActive_)
        return;
    if (deleteScanPendingDirs_.isEmpty()) {
        finishDeleteScan();
        return;
    }
    deleteScanCurrentDir_ = deleteScanPendingDirs_.takeFirst();
    setStatus(QStringLiteral("正在检查目录…"));
    client_->listDirectory(deleteScanCurrentDir_, false);
}

void SftpPanel::handleDeleteDirectoryListing(
    const QString &path, const QVector<SftpEntry> &entries, const QString &error)
{
    if (!deleteScanActive_)
        return;
    if (!error.isEmpty()) {
        clearDeleteScanState();
        progressBar_->hide();
        setBusy(false);
        setStatus(QStringLiteral("检查目录失败"), true);
        showError(QStringLiteral("删除"),
                  QStringLiteral("无法读取目录 %1：\n%2").arg(path, error));
        return;
    }
    bool hasEntries = false;
    bool budgetExceeded = false;
    for (const SftpEntry &entry : entries) {
        if (entry.name.isEmpty() || entry.name == QLatin1String(".")
            || entry.name == QLatin1String("..")
            || entry.name.contains(QLatin1Char('/'))
            || entry.name.contains(QLatin1Char('\\'))) {
            continue;
        }
        if (deletePlanFiles_.size() + deleteScanDirectories_.size() >= 200000) {
            budgetExceeded = true;
            break;
        }
        hasEntries = true;
        const QString childPath = joinRemotePath(path, entry.name);
        if (entry.isSymlink || !entry.isDirectory) {
            if (!deletePlanFileSet_.contains(childPath)) {
                deletePlanFileSet_.insert(childPath);
                deletePlanFiles_.append(childPath);
            }
        } else if (!deleteScanSeenDirs_.contains(childPath)) {
            deleteScanSeenDirs_.insert(childPath);
            deleteScanDirectories_.append(childPath);
            deleteScanPendingDirs_.append(childPath);
        }
    }
    if (budgetExceeded) {
        clearDeleteScanState();
        progressBar_->hide();
        setBusy(false);
        setStatus(QStringLiteral("检查目录失败"), true);
        showError(QStringLiteral("删除"),
                  QStringLiteral("待删除项目数量超过上限（200000）。"));
        return;
    }
    if (hasEntries && deleteScanTopLevelDirs_.contains(path))
        ++deleteScanNonEmptySelectedDirs_;
    requestNextDeleteScanDirectory();
}

void SftpPanel::finishDeleteScan()
{
    if (!deleteScanActive_)
        return;
    const QList<EntrySelection> entries = deleteRequestedEntries_;
    const QStringList files = deletePlanFiles_;
    const QStringList directories = deleteScanDirectories_;
    const int nonEmptyDirectories = deleteScanNonEmptySelectedDirs_;
    clearDeleteScanState();
    QPointer<SftpPanel> guard(this);
    const bool confirmed = confirmDeleteEntries(entries, nonEmptyDirectories);
    if (!guard)
        return;
    if (!confirmed || !guard->ready_ || guard->closedByUser_ || guard->shutdownRequested_) {
        if (guard->progressBar_)
            guard->progressBar_->hide();
        if (guard->ready_ && !guard->closedByUser_ && !guard->shutdownRequested_) {
            guard->setBusy(false);
            guard->setStatus(QStringLiteral("已取消"));
        }
        return;
    }
    guard->setStatus(QStringLiteral("正在删除…"));
    guard->beginDeletePlan(files, directories, entries.size(), true);
}

void SftpPanel::clearDeleteScanState()
{
    deleteScanActive_ = false;
    deleteScanCurrentDir_.clear();
    deleteScanPendingDirs_.clear();
    deletePlanFiles_.clear();
    deleteScanDirectories_.clear();
    deleteScanSeenDirs_.clear();
    deletePlanFileSet_.clear();
    deleteScanTopLevelDirs_.clear();
    deleteScanNonEmptySelectedDirs_ = 0;
    deleteRequestedEntries_.clear();
}

bool SftpPanel::confirmDeleteEntries(const QList<EntrySelection> &entries,
                                     int nonEmptyDirectories)
{
    if (entries.isEmpty())
        return false;
    QString question;
    if (entries.size() == 1) {
        const EntrySelection &entry = entries.first();
        if (entry.isSymlink) {
            question = QStringLiteral("删除链接 %1？（不会删除链接目标）")
                           .arg(entry.remotePath);
        } else if (entry.directory) {
            question = QStringLiteral("删除目录 %1？").arg(entry.remotePath);
            if (nonEmptyDirectories > 0) {
                question += QStringLiteral("\n\n目录非空，将递归删除其中全部内容，且无法恢复。");
            }
        } else {
            question = QStringLiteral("删除文件 %1？").arg(entry.remotePath);
        }
    } else {
        QStringList paths;
        for (const EntrySelection &entry : entries)
            paths.append(entry.remotePath);
        question = QStringLiteral("删除所选的 %1 个项目？\n\n%2")
                       .arg(entries.size())
                       .arg(limitedNameList(paths));
        if (nonEmptyDirectories > 0) {
            question += QStringLiteral("\n\n其中 %1 个目录非空，将递归删除其全部内容，且无法恢复。")
                            .arg(nonEmptyDirectories);
        }
    }
    return ZDialog::confirm(this, QStringLiteral("删除"), question,
                            QStringLiteral("删除"));
}

void SftpPanel::beginDeletePlan(const QStringList &files, QStringList directories,
                                int selectedCount, bool showProgress)
{
    setBusy(true);
    if (showProgress) {
        progressBar_->setRange(0, 0);
        progressBar_->show();
        setStatus(QStringLiteral("正在删除…"));
    } else {
        progressBar_->hide();
    }
    deleteBatchActive_ = true;
    deleteSetupComplete_ = false;
    deleteRemaining_ = files.size() + directories.size();
    deleteTotalCount_ = selectedCount;
    deleteErrors_.clear();
    std::sort(directories.begin(), directories.end(),
              [](const QString &a, const QString &b) {
                  const int depthA = a.count(QLatin1Char('/'));
                  const int depthB = b.count(QLatin1Char('/'));
                  if (depthA != depthB)
                      return depthA > depthB;
                  return a > b;
              });
    for (const QString &file : files) {
        client_->removeFile(file);
        if (closedByUser_ || shutdownRequested_)
            return;
    }
    for (const QString &directory : directories) {
        client_->removeDirectory(directory);
        if (closedByUser_ || shutdownRequested_)
            return;
    }
    deleteSetupComplete_ = true;
    if (deleteRemaining_ == 0)
        finishDeleteBatch();
}

void SftpPanel::finishDeleteBatch()
{
    if (!deleteBatchActive_)
        return;
    const int total = deleteTotalCount_;
    const QStringList errors = deleteErrors_;
    deleteBatchActive_ = false;
    deleteSetupComplete_ = false;
    deleteRemaining_ = 0;
    deleteTotalCount_ = 0;
    deleteErrors_.clear();
    progressBar_->hide();
    setBusy(false);
    if (!errors.isEmpty()) {
        setStatus(QStringLiteral("部分删除失败"), true);
    } else if (total > 1) {
        setStatus(QStringLiteral("已删除 %1 项").arg(total));
    } else {
        setStatus(QStringLiteral("已删除"));
    }
    QPointer<SftpPanel> guard(this);
    if (!errors.isEmpty()) {
        showError(QStringLiteral("删除失败"),
                  QStringLiteral("以下项目删除失败：\n%1")
                      .arg(limitedNameList(errors, 8)));
    }
    if (guard)
        navigate(currentPath_);
}

void SftpPanel::changePermissions(const QList<EntrySelection> &entries)
{
    if (!canOperate() || searchActive_ || renamingItem_ || creatingEntry_)
        return;

    QList<EntrySelection> targets;
    int skippedSymlinks = 0;
    for (const EntrySelection &entry : entries) {
        if (entry.remotePath.isEmpty())
            continue;
        if (entry.isSymlink) {
            ++skippedSymlinks;
            continue;
        }
        targets.append(entry);
    }
    if (targets.isEmpty()) {
        if (!entries.isEmpty()) {
            ZDialog::information(
                this, QStringLiteral("修改权限"),
                QStringLiteral("符号链接不支持修改权限，未修改链接目标。"));
        }
        return;
    }

    const quint32 commonMode = targets.first().permissions & 07777;
    bool sameMode = true;
    for (const EntrySelection &entry : targets) {
        if ((entry.permissions & 07777) != commonMode) {
            sameMode = false;
            break;
        }
    }
    const QString commonModeText =
        QString::number(commonMode, 8).rightJustified(4, QLatin1Char('0'));
    QStringList paths;
    paths.reserve(targets.size());
    for (const EntrySelection &entry : targets)
        paths.append(entry.remotePath);

    ZDialog dialog(QStringLiteral("修改权限"));
    dialog.setCenterAnchor(this);
    dialog.setFixedWidth(430);

    auto *pathLabel = new QLabel(&dialog);
    pathLabel->setTextFormat(Qt::PlainText);
    pathLabel->setWordWrap(true);
    pathLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    pathLabel->setProperty("role", "hint");
    if (targets.size() == 1) {
        pathLabel->setText(targets.first().remotePath);
    } else {
        pathLabel->setText(QStringLiteral("将修改 %1 个项目：\n%2")
                               .arg(targets.size())
                               .arg(limitedNameList(paths, 8)));
    }

    auto *modeEdit = new QLineEdit(&dialog);
    modeEdit->setObjectName(QStringLiteral("sftpPermissionsEdit"));
    modeEdit->setMaxLength(4);
    modeEdit->setPlaceholderText(QStringLiteral("例如 644 或 0755"));
    if (sameMode)
        modeEdit->setText(commonModeText);
    modeEdit->selectAll();

    QString hintText = QStringLiteral(
        "使用 3–4 位八进制数字，例如 644、0755 或 1777。");
    if (targets.size() == 1) {
        hintText += QStringLiteral("当前权限：%1 (%2)")
                        .arg(commonModeText, modeString(targets.first().permissions));
    } else if (sameMode) {
        hintText += QStringLiteral("所选项目当前权限相同：%1").arg(commonModeText);
    } else {
        hintText += QStringLiteral("所选项目当前权限不同，将统一设置为输入值。");
    }
    if (skippedSymlinks > 0) {
        hintText += QStringLiteral("\n已跳过 %1 个符号链接，不会修改链接目标。")
                        .arg(skippedSymlinks);
    }
    auto *hint = new QLabel(hintText, &dialog);
    hint->setProperty("role", "hint");
    hint->setWordWrap(true);

    auto *error = new QLabel(&dialog);
    error->setWordWrap(true);
    error->setStyleSheet(QStringLiteral("color: %1;").arg(theme().danger.name()));
    error->hide();

    dialog.bodyLayout()->addWidget(pathLabel);
    dialog.bodyLayout()->addWidget(modeEdit);
    dialog.bodyLayout()->addWidget(hint);
    dialog.bodyLayout()->addWidget(error);

    auto *cancel = new QPushButton(QStringLiteral("取消"), &dialog);
    cancel->setProperty("role", "small");
    cancel->setAutoDefault(false);
    auto *modify = new QPushButton(QStringLiteral("修改"), &dialog);
    modify->setProperty("role", "primarySmall");
    modify->setDefault(true);
    dialog.footerLayout()->addStretch(1);
    dialog.footerLayout()->addWidget(cancel);
    dialog.footerLayout()->addWidget(modify);

    quint32 selectedMode = 0;
    bool acceptedMode = false;
    auto submit = [&]() {
        const QString text = modeEdit->text().trimmed();
        static const QRegularExpression octalMode(QStringLiteral("^[0-7]{3,4}$"));
        bool ok = false;
        const uint value = octalMode.match(text).hasMatch() ? text.toUInt(&ok, 8) : 0;
        if (!ok || value > 07777) {
            error->setText(QStringLiteral("请输入 3–4 位八进制权限，例如 644 或 0755。"));
            error->show();
            modeEdit->setFocus();
            return;
        }
        selectedMode = static_cast<quint32>(value);
        acceptedMode = true;
        dialog.accept();
    };
    connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);
    connect(modify, &QPushButton::clicked, &dialog, submit);
    connect(modeEdit, &QLineEdit::returnPressed, &dialog, submit);
    connect(modeEdit, &QLineEdit::textChanged, &dialog, [error]() { error->hide(); });

    modeEdit->setFocus();
    QPointer<SftpPanel> guard(this);
    if (dialog.exec() != QDialog::Accepted || !acceptedMode || !guard || !canOperate())
        return;

    permissionBatchActive_ = true;
    permissionSetupComplete_ = false;
    permissionRemaining_ = targets.size();
    permissionTotalCount_ = targets.size();
    permissionSkippedSymlinks_ = skippedSymlinks;
    permissionFailedCount_ = 0;
    permissionErrors_.clear();
    setBusy(true);
    progressBar_->hide();
    setStatus(targets.size() > 1
                  ? QStringLiteral("正在修改 %1 项权限…").arg(targets.size())
                  : QStringLiteral("正在修改权限…"));
    for (const EntrySelection &target : targets) {
        if (!guard)
            return;
        guard->client_->chmodPath(target.remotePath, selectedMode);
        if (!guard || guard->closedByUser_ || guard->shutdownRequested_
            || guard->connectionClosed_) {
            return;
        }
    }
    permissionSetupComplete_ = true;
    if (permissionRemaining_ == 0)
        finishPermissionBatch();
}

void SftpPanel::finishPermissionBatch()
{
    if (!permissionBatchActive_)
        return;
    const int total = permissionTotalCount_;
    const int skipped = permissionSkippedSymlinks_;
    const int failedCount = permissionFailedCount_;
    const QStringList errors = permissionErrors_;
    const int succeeded = qMax(0, total - failedCount);
    permissionBatchActive_ = false;
    permissionSetupComplete_ = false;
    permissionRemaining_ = 0;
    permissionTotalCount_ = 0;
    permissionSkippedSymlinks_ = 0;
    permissionFailedCount_ = 0;
    permissionErrors_.clear();

    const bool failed = failedCount > 0;
    QString status;
    if (failed) {
        status = succeeded > 0 ? QStringLiteral("部分权限修改失败")
                               : QStringLiteral("修改权限失败");
    } else if (total > 1) {
        status = QStringLiteral("已修改 %1 项权限").arg(total);
    } else {
        status = QStringLiteral("权限已修改");
    }
    if (skipped > 0)
        status += QStringLiteral("（跳过 %1 个符号链接）").arg(skipped);

    setBusy(false);
    setStatus(status, failed);
    QPointer<SftpPanel> guard(this);
    if (failed) {
        QString message;
        if (succeeded > 0) {
            message =
                QStringLiteral("已成功修改 %1 项，以下项目修改失败：\n%2")
                    .arg(succeeded)
                    .arg(limitedNameList(errors, 8));
        } else {
            message = QStringLiteral("以下项目修改失败：\n%1")
                          .arg(limitedNameList(errors, 8));
        }
        if (skipped > 0) {
            message += QStringLiteral("\n\n已跳过 %1 个符号链接，未修改链接目标。")
                           .arg(skipped);
        }
        showError(QStringLiteral("修改权限失败"), message);
    }
    if (!guard)
        return;
    guard->pendingNavigationStatus_ = status;
    guard->navigate(guard->currentPath_);
}

void SftpPanel::renameItem(EntrySelection entry)
{
    if (!canOperate() || searchActive_ || !tree_)
        return;
    QTreeWidgetItem *item = nullptr;
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        QTreeWidgetItem *candidate = tree_->topLevelItem(i);
        if (candidate
            && candidate->data(0, RemotePathRole).toString() == entry.remotePath) {
            item = candidate;
            break;
        }
    }
    if (!item)
        return;
    if (renamingItem_ && renamingItem_ != item) {
        QSignalBlocker blocker(tree_);
        renamingItem_->setFlags(renamingItem_->flags() & ~Qt::ItemIsEditable);
    }
    renamingItem_ = item;
    renamingSourcePath_ = entry.remotePath;
    renamingOriginalName_ = entry.name;
    creatingEntry_ = false;
    creatingFile_ = false;
    beginInlineEdit(item);
}

void SftpPanel::beginInlineEdit(QTreeWidgetItem *item)
{
    if (!tree_ || !item || shutdownRequested_ || closedByUser_)
        return;
    if (activeInlineEditor_) {
        activeInlineEditor_->disconnect(this);
        activeInlineEditor_.clear();
    }
    tree_->clearSelection();
    tree_->setCurrentItem(item);
    tree_->scrollToItem(item);
    tree_->setFocus(Qt::OtherFocusReason);
    {
        QSignalBlocker blocker(tree_);
        item->setFlags(item->flags() | Qt::ItemIsEditable);
    }
    tree_->editItem(item, 0);
    QPointer<SftpPanel> self(this);
    QTimer::singleShot(0, tree_, [self, item]() {
        if (!self || self->shutdownRequested_ || !self->tree_
            || self->renamingItem_ != item) {
            return;
        }
        QLineEdit *editor = nullptr;
        for (QLineEdit *candidate : self->tree_->findChildren<QLineEdit *>()) {
            if (candidate->isVisible()) {
                editor = candidate;
                break;
            }
        }
        if (!editor)
            editor = self->tree_->findChild<QLineEdit *>();
        if (!editor)
            return;
        self->activeInlineEditor_ = editor;
        editor->selectAll();
        QPointer<SftpPanel> guard(self);
        connect(editor, &QObject::destroyed, self, [guard, item, editor]() {
            if (!guard || guard->shutdownRequested_ || !guard->tree_)
                return;
            if (guard->activeInlineEditor_.data() == editor)
                guard->activeInlineEditor_.clear();
            if (guard->renamingItem_ != item)
                return;
            if (guard->creatingEntry_) {
                guard->removeNewEntryPlaceholder();
                return;
            }
            bool itemAlive = false;
            for (QTreeWidgetItemIterator it(guard->tree_); *it; ++it) {
                if (*it == item) {
                    itemAlive = true;
                    break;
                }
            }
            if (!itemAlive) {
                guard->renamingItem_ = nullptr;
                guard->renamingSourcePath_.clear();
                guard->renamingOriginalName_.clear();
                guard->creatingEntry_ = false;
                guard->creatingFile_ = false;
                return;
            }
            QSignalBlocker blocker(guard->tree_);
            item->setFlags(item->flags() & ~Qt::ItemIsEditable);
            guard->renamingItem_ = nullptr;
            guard->renamingSourcePath_.clear();
            guard->renamingOriginalName_.clear();
            guard->creatingEntry_ = false;
            guard->creatingFile_ = false;
        });
    });
}

void SftpPanel::commitInlineRename(QTreeWidgetItem *item, int column)
{
    if (shutdownRequested_ || closedByUser_ || !canOperate() || !tree_ || column != 0
        || !renamingItem_ || item != renamingItem_) {
        return;
    }
    const bool creatingPlaceholder = creatingEntry_;
    const bool creatingFile = creatingFile_;
    const QString sourcePath = renamingSourcePath_;
    const QString originalName = renamingOriginalName_;
    const QString newName = item->text(0).trimmed();

    auto finish = [&]() {
        QSignalBlocker blocker(tree_);
        item->setFlags(item->flags() & ~Qt::ItemIsEditable);
        renamingItem_ = nullptr;
        renamingSourcePath_.clear();
        renamingOriginalName_.clear();
        creatingEntry_ = false;
        creatingFile_ = false;
    };
    auto revertAndFinish = [&]() {
        if (creatingPlaceholder) {
            removeNewEntryPlaceholder();
            return;
        }
        QSignalBlocker blocker(tree_);
        item->setText(0, originalName);
        item->setFlags(item->flags() & ~Qt::ItemIsEditable);
        renamingItem_ = nullptr;
        renamingSourcePath_.clear();
        renamingOriginalName_.clear();
        creatingEntry_ = false;
        creatingFile_ = false;
    };

    if (newName.isEmpty() || (!creatingPlaceholder && newName == originalName)) {
        revertAndFinish();
        return;
    }
    QString validationError;
    if (newName.contains(QLatin1Char('/')) || newName == QLatin1String(".")
        || newName == QLatin1String("..")) {
        validationError = QStringLiteral("名称不能包含 /，也不能是 . 或 ..");
    } else if (currentDirectoryHasEntry(newName, originalName)) {
        validationError = QStringLiteral("目标名称已存在，未覆盖。");
    }
    if (!validationError.isEmpty()) {
        if (creatingPlaceholder)
            removeNewEntryPlaceholder();
        else
            revertAndFinish();
        const QString title = creatingFile
            ? QStringLiteral("新建文件")
            : (creatingPlaceholder ? QStringLiteral("新建目录")
                                   : QStringLiteral("重命名"));
        QTimer::singleShot(0, this, [this, title, validationError]() {
            showError(title, validationError);
        });
        return;
    }
    {
        QSignalBlocker blocker(tree_);
        if (item->text(0) != newName)
            item->setText(0, newName);
    }
    finish();
    if (creatingPlaceholder) {
        const QString targetPath = joinRemotePath(currentPath_, newName);
        if (targetPath.isEmpty())
            return;
        if (creatingFile) {
            removeNewEntryPlaceholder();
            startNewFileUpload(targetPath, newName);
            return;
        }
        setBusy(true);
        progressBar_->hide();
        client_->createDirectory(targetPath);
        return;
    }
    const QString targetPath = joinRemotePath(parentRemotePath(sourcePath), newName);
    if (targetPath == sourcePath)
        return;
    setBusy(true);
    progressBar_->hide();
    client_->renamePath(sourcePath, targetPath);
}

void SftpPanel::removeNewEntryPlaceholder()
{
    if (tree_) {
        for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
            QTreeWidgetItem *item = tree_->topLevelItem(i);
            if (!item || !item->data(0, IsNewEntryRole).toBool())
                continue;
            QSignalBlocker blocker(tree_);
            delete tree_->takeTopLevelItem(i);
            break;
        }
    }
    renamingItem_ = nullptr;
    renamingSourcePath_.clear();
    renamingOriginalName_.clear();
    creatingEntry_ = false;
    creatingFile_ = false;
}

void SftpPanel::createDirectory()
{
    if (!canOperate() || !tree_)
        return;
    if (searchActive_) {
        ZDialog::information(
            this, QStringLiteral("新建目录"),
            QStringLiteral("当前显示为搜索结果，请先点击“返回目录”后再新建目录。"));
        return;
    }
    if (renamingItem_)
        return;

    auto nameExists = [this](const QString &name) {
        return currentDirectoryHasEntry(name);
    };
    const QString baseName = QStringLiteral("新建目录");
    QString name = baseName;
    int suffix = 2;
    while (nameExists(name))
        name = QStringLiteral("%1 %2").arg(baseName).arg(suffix++);

    auto *item = new QTreeWidgetItem;
    item->setText(0, name);
    item->setIcon(0, iconForEntry(true, false));
    item->setData(0, IsDirectoryRole, true);
    item->setData(0, IsNewEntryRole, true);
    item->setToolTip(0, name);
    int insertIndex = 0;
    if (tree_->topLevelItemCount() > 0
        && tree_->topLevelItem(0)->data(0, IsParentRole).toBool()) {
        insertIndex = 1;
    }
    {
        QSignalBlocker blocker(tree_);
        tree_->insertTopLevelItem(insertIndex, item);
    }
    renamingItem_ = item;
    renamingSourcePath_.clear();
    renamingOriginalName_ = name;
    creatingEntry_ = true;
    creatingFile_ = false;
    beginInlineEdit(item);
}

void SftpPanel::createFile()
{
    if (!canOperate() || !tree_)
        return;
    if (searchActive_) {
        ZDialog::information(
            this, QStringLiteral("新建文件"),
            QStringLiteral("当前显示为搜索结果，请先点击“返回目录”后再新建文件。"));
        return;
    }
    if (renamingItem_)
        return;

    auto nameExists = [this](const QString &name) {
        return currentDirectoryHasEntry(name);
    };
    const QString baseName = QStringLiteral("新建文件");
    QString name = baseName;
    int suffix = 2;
    while (nameExists(name))
        name = QStringLiteral("%1 %2").arg(baseName).arg(suffix++);

    auto *item = new QTreeWidgetItem;
    item->setText(0, name);
    item->setIcon(0, iconForEntry(false, false));
    item->setData(0, IsDirectoryRole, false);
    item->setData(0, IsNewEntryRole, true);
    item->setToolTip(0, name);
    int insertIndex = 0;
    if (tree_->topLevelItemCount() > 0
        && tree_->topLevelItem(0)->data(0, IsParentRole).toBool()) {
        insertIndex = 1;
    }
    {
        QSignalBlocker blocker(tree_);
        tree_->insertTopLevelItem(insertIndex, item);
    }
    renamingItem_ = item;
    renamingSourcePath_.clear();
    renamingOriginalName_ = name;
    creatingEntry_ = true;
    creatingFile_ = true;
    beginInlineEdit(item);
}

void SftpPanel::startNewFileUpload(const QString &remotePath, const QString &fileName)
{
    if (!newFileTempDir_) {
        newFileTempDir_ = std::make_unique<QTemporaryDir>();
        if (!newFileTempDir_->isValid()) {
            newFileTempDir_.reset();
            setStatus(QStringLiteral("新建文件失败"), true);
            showError(QStringLiteral("新建文件"),
                      QStringLiteral("无法创建本地临时目录。"));
            return;
        }
    }
    const QString directory =
        QDir(newFileTempDir_->path()).filePath(QString::number(++newFileCounter_));
    if (!QDir().mkpath(directory)) {
        setStatus(QStringLiteral("新建文件失败"), true);
        showError(QStringLiteral("新建文件"),
                  QStringLiteral("无法创建本地临时文件。"));
        return;
    }
    const QString localPath = QDir(directory).filePath(fileName);
    QFile file(localPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        setStatus(QStringLiteral("新建文件失败"), true);
        showError(QStringLiteral("新建文件"),
                  QStringLiteral("无法创建本地临时文件：%1").arg(file.errorString()));
        return;
    }
    file.close();
    QFile::setPermissions(localPath,
                          QFileDevice::ReadOwner | QFileDevice::WriteOwner
                              | QFileDevice::ReadGroup | QFileDevice::ReadOther);

    transfersAreUploads_ = true;
    transferSuccessStatus_ = QStringLiteral("文件已创建");
    TransferTask task;
    task.upload = true;
    task.localPath = localPath;
    task.remotePath = remotePath;
    submitTransferBatch({task}, QStringLiteral("正在创建文件…"), true);
}

void SftpPanel::beginPathEdit(bool moving, const QString &sourcePath,
                              bool sourceIsDirectory)
{
    if (!pathEditBar_ || !pathEdit_ || !canOperate())
        return;
    if (moving && (searchActive_ || sourcePath.isEmpty()))
        return;
    if (editingPath_) {
        if (!moving) {
            pathEdit_->setFocus(Qt::OtherFocusReason);
            pathEdit_->selectAll();
            return;
        }
        finishPathEdit();
    }

    editingPath_ = true;
    moveSourcePath_ = moving ? sourcePath : QString();
    moveSourceName_ = moving ? QFileInfo(sourcePath).fileName() : QString();
    moveSourceIsDirectory_ = moving && sourceIsDirectory;
    pathEditPrompt_->setText(moving ? QStringLiteral("移动到") : QStringLiteral("路径"));
    pathEdit_->setPlaceholderText(
        moving ? QStringLiteral("输入目标目录，回车移动，Esc 取消")
               : QStringLiteral("输入远程路径，回车跳转，Esc 取消"));
    pathEdit_->setToolTip(moving ? QStringLiteral("移动到的远程目录")
                                 : QStringLiteral("远程路径，支持 ~ 和相对路径"));
    pathEdit_->setText(currentPath_.isEmpty() ? homePath_ : currentPath_);
    crumbBar_->hide();
    pathEditBar_->show();
    pathEdit_->setFocus(Qt::OtherFocusReason);
    pathEdit_->selectAll();
}

void SftpPanel::finishPathEdit()
{
    if (!pathEditBar_ || shutdownRequested_)
        return;
    const bool hadFocus = pathEdit_ && pathEdit_->hasFocus();
    editingPath_ = false;
    moveSourcePath_.clear();
    moveSourceName_.clear();
    moveSourceIsDirectory_ = false;
    pathEditBar_->hide();
    if (crumbBar_)
        crumbBar_->show();
    if (hadFocus && tree_)
        tree_->setFocus(Qt::OtherFocusReason);
}

void SftpPanel::commitPathEdit()
{
    if (!editingPath_ || !pathEdit_ || shutdownRequested_ || closedByUser_
        || !canOperate()) {
        return;
    }
    const QString input = pathEdit_->text();
    const bool moving = !moveSourcePath_.isEmpty();
    const QString sourcePath = moveSourcePath_;
    const QString sourceName = moveSourceName_;
    const bool sourceIsDirectory = moveSourceIsDirectory_;
    if (moving && input.trimmed().isEmpty()) {
        finishPathEdit();
        return;
    }

    const QString destination =
        resolveEnteredRemotePath(input, currentPath_, homePath_);
    if (moving) {
        if (sourcePath.isEmpty() || sourceName.isEmpty()) {
            finishPathEdit();
            return;
        }
        if (sourceIsDirectory
            && (destination == sourcePath
                || destination.startsWith(sourcePath + QLatin1Char('/')))) {
            showError(QStringLiteral("移动到"),
                      QStringLiteral("不能把目录移动到自身或子目录。"));
            return;
        }
        const QString targetPath = joinRemotePath(destination, sourceName);
        if (targetPath == sourcePath) {
            finishPathEdit();
            return;
        }
        finishPathEdit();
        progressBar_->hide();
        moveInProgress_ = true;
        moveDestinationPath_ = targetPath;
        setBusy(true);
        client_->renamePath(sourcePath, targetPath);
        return;
    }

    finishPathEdit();
    navigate(destination);
}

void SftpPanel::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    if (!tree_)
        return;
    // In a narrow sidebar, metadata columns would squeeze the file name to
    // nothing. Drop them progressively; widening the sidebar brings them back.
    const int width = event->size().width();
    tree_->setColumnHidden(3, width < 600);
    tree_->setColumnHidden(2, width < 440);
}

void SftpPanel::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Escape) {
        requestUserClose();
        return;
    }
    QWidget::keyPressEvent(event);
}

} // namespace zerminal
