#include "core/QtCompat.h"
#include "core/Logging.h"
#include "core/SftpCopyJob.h"
#include "core/SftpEntryFormat.h"
#include "core/SftpPathUtils.h"
#include "ui/SftpPanel.h"
#include "ui/SftpPanelInternal.h"

#include "ui/IconButton.h"
#include "ui/IconPainter.h"
#include "ui/LocalFileDrop.h"
#include "ui/SftpEditManager.h"
#include "ui/SftpEntryViewProxy.h"
#include "ui/SftpTransferQueueDialog.h"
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
#include <QItemSelection>
#include <QItemSelectionModel>
#include <QTimer>
#include <QTreeView>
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

namespace sftp_panel {

QString formatSize(quint64 size)
{
    return sftpFormatSize(size);
}

QString formatDate(quint32 mtime)
{
    return sftpFormatDate(mtime);
}

QString modeString(quint32 mode)
{
    return sftpModeString(mode);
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

QString limitedNameList(const QStringList &names, int limit)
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

} // namespace sftp_panel

using namespace sftp_panel;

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
    searchEngine_.setLimits(searchLimits);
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
        operation_.setConnectionState(SftpConnectionState::Ready);
        everReady_ = true;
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
            [this](const QString &path, const QVector<SftpEntry> &entries,
                   const QString &error, SftpRequestId requestId) {
                QPointer<SftpPanel> guard(this);
                if (SftpCopyWork *copyWork = operation_.workAs<SftpCopyWork>()) {
                    if (copyWork->job)
                        copyWork->job->handleDirectoryListed(path, entries, error, requestId);
                    return;
                }
                SftpDeleteWork *deleteWork = operation_.workAs<SftpDeleteWork>();
                if (deleteScan_.isActive() && deleteWork
                    && deleteWork->phase == SftpDeleteWork::Phase::Scanning
                    && requestId != kInvalidSftpRequestId
                    && requestId == deleteWork->scanRequestId) {
                    deleteWork->scanRequestId = kInvalidSftpRequestId;
                    handleDeleteDirectoryListing(path, entries, error);
                    return;
                }
                SftpDirectoryDownloadWork *downloadWork =
                    operation_.workAs<SftpDirectoryDownloadWork>();
                if (downloadWork && downloadWork->scan.isActive()
                    && requestId != kInvalidSftpRequestId
                    && requestId == downloadWork->requestId) {
                    downloadWork->requestId = kInvalidSftpRequestId;
                    handleDirectoryDownloadListing(path, entries, error);
                    return;
                }
                SftpSearchingWork *searchWork =
                    operation_.workAs<SftpSearchingWork>();
                if (searchWork && !searchEngine_.pendingPath().isEmpty()
                    && requestId != kInvalidSftpRequestId
                    && requestId == searchWork->requestId) {
                    searchWork->requestId = kInvalidSftpRequestId;
                    handleSearchDirectoryListed(path, entries, error);
                    return;
                }
                SftpNavigatingWork *navigation =
                    operation_.workAs<SftpNavigatingWork>();
                if (!operation_.isConnected() || closedByUser_ || !navigation
                    || requestId == kInvalidSftpRequestId
                    || requestId != navigation->requestId) {
                    return;
                }
                operation_.finishWork();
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
                if (!operation_.displayRefreshReleasesBusy())
                    setBusy(false);
            });
    connect(client_, &SftpClient::symlinkResolved, this,
            [this](const QString &path, bool isDirectory, const QString &error,
                   SftpRequestId requestId) {
                SftpResolvingLinkWork *resolving =
                    operation_.workAs<SftpResolvingLinkWork>();
                if (!resolving || requestId == kInvalidSftpRequestId
                    || requestId != resolving->requestId
                    || path != resolving->remotePath) {
                    return;
                }
                operation_.finishWork();
                setBusy(false);
                if (!error.isEmpty()) {
                    setStatus(QStringLiteral("无法解析符号链接"), true);
                    showError(QStringLiteral("无法解析符号链接"), error);
                    return;
                }
                const int sourceRow = findSourceRowForRemotePath(path);
                if (sourceRow < 0)
                    return;
                SftpEntry updated = entryModel_->rowAt(sourceRow).entry;
                updated.isDirectory = isDirectory;
                entryModel_->updateEntry(path, updated);
                if (isDirectory)
                    navigate(path);
                else
                    downloadItems({entrySelection(sourceRow)});
            });
    connect(client_, &SftpClient::transferRetrying, this,
            [this](const QString &local, const QString &remote, int attempt,
                   int maxAttempts, const QString &error, SftpRequestId requestId) {
                Q_UNUSED(local);
                Q_UNUSED(error);
                if (operation_.is<SftpCopyWork>())
                    return;
                SftpTransferWork *transferWork =
                    operation_.workAs<SftpTransferWork>();
                if (!transferWork || requestId == kInvalidSftpRequestId
                    || requestId != transferWork->requestId) {
                    return;
                }
                const QString name = QFileInfo(remote).fileName();
                const QString direction = transferWork->uploads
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
            [this](const QString &local, const QString &remote, qint64 done,
                   qint64 total, SftpRequestId requestId) {
                if (SftpCopyWork *copyWork = operation_.workAs<SftpCopyWork>()) {
                    if (copyWork->job)
                        copyWork->job->handleTransferProgress(local, remote, done,
                                                              total, requestId);
                    return;
                }
                SftpTransferWork *transferWork =
                    operation_.workAs<SftpTransferWork>();
                if (!transferWork || requestId == kInvalidSftpRequestId
                    || requestId != transferWork->requestId) {
                    return;
                }
                Q_UNUSED(local);
                const QString name = QFileInfo(remote).fileName();
                const QString direction = transferWork->uploads
                    ? QStringLiteral("正在上传") : QStringLiteral("正在下载");
                const QString queueSuffix =
                    transferWork->paused ? QStringLiteral(" · 队列已暂停") : QString();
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
            [this](bool success, const QString &local, const QString &remote,
                   const QString &error, SftpRequestId requestId) {
                if (SftpCopyWork *copyWork = operation_.workAs<SftpCopyWork>()) {
                    if (copyWork->job)
                        copyWork->job->handleTransferFinished(success, local, remote,
                                                             error, requestId);
                    return;
                }
                SftpTransferWork *transferWork =
                    operation_.workAs<SftpTransferWork>();
                if (!transferWork || requestId == kInvalidSftpRequestId
                    || requestId != transferWork->requestId) {
                    return;
                }
                transferWork->requestId = kInvalidSftpRequestId;
                const bool cancelRequested = transferWork->cancelRequested;
                const auto &active = transferQueue_.current();
                if (!active
                    || active->upload != transferWork->uploads
                    || active->localPath != local
                    || active->remotePath != remote) {
                    return;
                }
                TransferTask::State finalState = TransferTask::State::Succeeded;
                QString finalError = error;
                if (success) {
                    ++transferWork->succeeded;
                    finalError.clear();
                } else {
                    finalState = cancelRequested ? TransferTask::State::Canceled
                                                 : TransferTask::State::Failed;
                    if (!cancelRequested) {
                        if (finalError.isEmpty())
                            finalError = QStringLiteral("传输失败");
                        transferWork->error = finalError;
                    }
                }
                transferQueue_.finishCurrent(finalState, finalError);
                --transferWork->remaining;
                if (transferWork->remaining > 0) {
                    if (transferWork->cancelRequested) {
                        setStatus(QStringLiteral("正在取消传输 · 剩余 %1 / %2")
                                      .arg(transferWork->remaining)
                                      .arg(transferWork->total));
                    } else if (transferWork->paused) {
                        setStatus(QStringLiteral("传输已暂停 · 剩余 %1 / %2")
                                      .arg(transferWork->remaining)
                                      .arg(transferWork->total));
                    } else if (transferWork->total > 1) {
                        setStatus(QStringLiteral("%1 · 剩余 %2 / %3")
                                      .arg(transferWork->uploads
                                               ? QStringLiteral("上传中")
                                               : QStringLiteral("下载中"))
                                      .arg(transferWork->remaining)
                                      .arg(transferWork->total));
                    }
                    updateTransferControls();
                    emit transferQueueChanged();
                    if (!transferWork->paused && !transferWork->cancelRequested)
                        startNextTransferTask();
                    return;
                }
                finishTransferBatch(cancelRequested);
            });
    connect(client_, &SftpClient::operationFinished, this,
            [this](const QString &actionRef, bool success, const QString &pathRef,
                   const QString &errorRef, SftpRequestId requestId) {
                if (SftpCopyWork *copyWork = operation_.workAs<SftpCopyWork>()) {
                    if (copyWork->job)
                        copyWork->job->handleOperationFinished(actionRef, success,
                                                               pathRef, errorRef,
                                                               requestId);
                    return;
                }
                const QString actionCopy = actionRef;
                const QString pathCopy = pathRef;
                const QString errorCopy = errorRef;
                QPointer<SftpPanel> guard(this);
                const QString &action = actionCopy;
                const QString &path = pathCopy;
                const QString &error = errorCopy;
                if (SftpDeleteWork *deleteWork = operation_.workAs<SftpDeleteWork>();
                    deleteWork && deleteWork->phase == SftpDeleteWork::Phase::Batch
                    && (action == QLatin1String("unlink")
                        || action == QLatin1String("rmdir"))
                    && requestId != kInvalidSftpRequestId
                    && deleteWork->requestIds.remove(requestId)) {
                    --deleteWork->remaining;
                    if (!success && deleteWork->errors.size() < 200) {
                        deleteWork->errors.append(
                            error.isEmpty()
                                ? path
                                : QStringLiteral("%1：%2").arg(path, error));
                    }
                    if (deleteWork->setupComplete && deleteWork->remaining == 0)
                        finishDeleteBatch();
                    return;
                }
                if (SftpPermissionWork *permission =
                        operation_.workAs<SftpPermissionWork>();
                    permission && action == QLatin1String("chmod")
                    && requestId != kInvalidSftpRequestId
                    && permission->requestIds.remove(requestId)) {
                    --permission->remaining;
                    if (!success) {
                        ++permission->failedCount;
                        if (permission->errors.size() < 200) {
                            permission->errors.append(
                                error.isEmpty()
                                    ? path
                                    : QStringLiteral("%1：%2").arg(path, error));
                        }
                    }
                    if (permission->setupComplete && permission->remaining == 0)
                        finishPermissionBatch();
                    return;
                }
                SftpDirectoryUploadWork *uploadWork =
                    operation_.workAs<SftpDirectoryUploadWork>();
                if (uploadWork && uploadWork->planner.isActive()
                    && action == QLatin1String("mkdir")
                    && requestId != kInvalidSftpRequestId
                    && requestId == uploadWork->requestId) {
                    uploadWork->requestId = kInvalidSftpRequestId;
                    if (uploadWork->planner.isCancelRequested()) {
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
                bool moved = false;
                QString moveDestination;
                if (SftpMovingWork *moving = operation_.workAs<SftpMovingWork>()) {
                    if (requestId == kInvalidSftpRequestId
                        || requestId != moving->requestId) {
                        return;
                    }
                    moved = true;
                    moveDestination = moving->destinationPath;
                    operation_.finishWork();
                } else if (SftpFileOperationWork *fileOperation =
                               operation_.workAs<SftpFileOperationWork>()) {
                    if (requestId == kInvalidSftpRequestId
                        || requestId != fileOperation->requestId) {
                        return;
                    }
                    operation_.finishWork();
                } else {
                    return;
                }
                setBusy(false);
                if (!success) {
                    if (action == QLatin1String("rename") && entryModel_) {
                        const QString originalName = QFileInfo(path).fileName();
                        const int sourceRow = entryModel_->rowForRemotePath(path);
                        if (sourceRow >= 0)
                            entryModel_->setDisplayName(sourceRow, originalName);
                        if (renamingSourcePath_ == path)
                            clearRenameState();
                    }
                    if (action == QLatin1String("mkdir"))
                        removeNewEntryPlaceholder();
                    if (moved && action == QLatin1String("rename")
                        && !moveDestination.isEmpty() && canOperate()) {
                        const QString retryDestination = moveDestination;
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
                            SftpMovingWork *retryWork = guard->operation_.beginWork(
                                SftpMovingWork{path, retryDestination,
                                               kInvalidSftpRequestId});
                            if (retryWork) {
                                guard->setBusy(true);
                                retryWork->requestId =
                                    guard->client_->renamePath(path, retryDestination);
                                return;
                            }
                        }
                    }
                    if (!guard)
                        return;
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
        SftpCopyJob *copyJob = nullptr;
        if (SftpCopyWork *copyWork = operation_.workAs<SftpCopyWork>())
            copyJob = copyWork->job;
        operation_.setConnectionState(SftpConnectionState::Closed);
        const int pendingItems = pendingUploadItemCount();
        if (copyJob) {
            copyJob->abort();
            copyJob->deleteLater();
        }
        progressBar_->hide();
        cancelButton_->hide();
        transferQueue_.clearAll();
        if (transferQueueDialog_)
            transferQueueDialog_->close();
        clipboardEntries_.clear();
        pendingNavigationStatus_.clear();
        clearPendingViewState();
        if (editingPath_)
            finishPathEdit();
        cancelDisplayRefresh();
        clearDirectoryDownloadScan();
        cancelUploadScan();
        clearUploadDirectoryState();
        if (deleteScan_.isActive())
            progressBar_->hide();
        clearDeleteScanState();
        pendingUploads_.clear();
        navigationHistory_.clear();
        navigationIndex_ = -1;
        pendingHistoryIndex_ = -1;
        if (searchEngine_.isActive())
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
    SftpCopyJob *copyJob = nullptr;
    if (SftpCopyWork *copyWork = operation_.workAs<SftpCopyWork>())
        copyJob = copyWork->job;
    operation_.setConnectionState(SftpConnectionState::Closed);
    editingPath_ = false;
    moveSourcePath_.clear();
    moveSourceName_.clear();
    moveSourceIsDirectory_ = false;
    clearRenameState();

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
    if (entryProxy_)
        entryProxy_->disconnect(this);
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
    if (copyJob) {
        copyJob->abort();
        copyJob->deleteLater();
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
    cancelUploadScan();
    clearUploadDirectoryState();
    transferQueue_.clearAll();
    searchEngine_.reset();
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
        if (!QApplication::activeModalWidget() && !renamingIndex_.isValid() && canOperate())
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
        if (searchEngine_.isActive() || currentPath_.isEmpty() || !tree_
            || operation_.is<SftpNavigatingWork>()) {
            return;
        }
        if (busy_ && !operation_.displayRefreshOwnsBusy())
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

    entryModel_ = new SftpEntryModel(this);
    entryProxy_ = new SftpEntryViewProxy(this);
    entryProxy_->setSourceModel(entryModel_);

    tree_ = new QTreeView(this);
    tree_->setObjectName(QStringLiteral("sftpList"));
    tree_->setModel(entryProxy_);
    tree_->setHeaderHidden(true);
    tree_->setRootIsDecorated(false);
    tree_->setIndentation(0);
    tree_->setUniformRowHeights(true);
    tree_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    tree_->setSelectionBehavior(QAbstractItemView::SelectRows);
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
            [this]() { if (operation_.isConnected() && !busy_) navigate(currentPath_); });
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
        if (searchEngine_.isActive() || currentPath_.isEmpty()
            || operation_.is<SftpNavigatingWork>()) {
            return;
        }
        if (busy_ && !operation_.displayRefreshOwnsBusy()) {
            filterRefreshPending_ = true;
            operation_.setDisplayRefreshActive(true);
            ++displayGeneration_;
            updateLoadMoreButton();
            return;
        }
        filterRefreshPending_ = true;
        ++displayGeneration_;
        operation_.setDisplayRefreshActive(true);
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
    connect(pauseButton_, &QPushButton::clicked, this, [this]() {
        const SftpTransferWork *transferWork =
            operation_.workAs<SftpTransferWork>();
        setTransferPaused(!(transferWork && transferWork->paused));
    });
    connect(searchReturnButton_, &QPushButton::clicked, this, [this]() { stopOrLeaveSearch(); });
    connect(newDirButton_, &QAbstractButton::clicked, this, [this]() { createDirectory(); });
    connect(newFileButton_, &QAbstractButton::clicked, this, [this]() { createFile(); });
    connect(uploadButton_, &QAbstractButton::clicked, this, [this]() { uploadFiles(); });
    connect(uploadDirButton_, &QAbstractButton::clicked, this,
            [this]() { uploadDirectory(); });
    connect(downloadButton_, &QAbstractButton::clicked, this, [this]() {
        downloadItems(selectedEntries());
    });
    connect(closeButton_, &QAbstractButton::clicked, this,
            [this]() { requestUserClose(); });
    connect(tree_, &QAbstractItemView::doubleClicked, this,
            [this](const QModelIndex &index) {
                activateItem(index);
            });
    connect(entryProxy_, &SftpEntryViewProxy::inlineEditCommitted, this,
            [this](int sourceRow, const QString &editedName) {
                commitInlineRename(sourceRow, editedName);
            });
    connect(tree_, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        if (!canOperate())
            return;
        const QModelIndex index = tree_->indexAt(pos);
        const int sourceRow = sourceRowForViewIndex(index);
        const bool validItem = sourceRow >= 0
            && entryModel_->rowAt(sourceRow).kind == SftpEntryRow::Kind::Entry;
        const bool canPaste = !clipboardEntries_.isEmpty() && !searchEngine_.isActive();
        if (validItem && tree_->selectionModel()
            && !tree_->selectionModel()->isRowSelected(index.row(), index.parent())) {
            tree_->selectionModel()->select(
                index, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
            tree_->setCurrentIndex(index);
        }
        QList<EntrySelection> selectedEntries;
        if (validItem)
            selectedEntries = this->selectedEntries();
        const EntrySelection entry =
            validItem ? entrySelection(sourceRow) : EntrySelection();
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
            if (!searchEngine_.isActive() && !multipleSelected) {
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
            if (!searchEngine_.isActive()) {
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
        "QTreeView#sftpList { background: transparent; border: none; padding: 6px 8px; color: %4; font-size: 13px; outline: 0; }\n"
        "QTreeView#sftpList::item { padding: 6px; border-radius: 4px; }\n"
        "QTreeView#sftpList::item:hover { background: %5; }\n"
        "QTreeView#sftpList::item:selected { background: %7; color: %4; }\n"
        "QTreeView#sftpList QLineEdit { background: %1; color: %4; border: 1px solid %8;"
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
    if (entryProxy_)
        entryProxy_->refreshTheme(t);
}

void SftpPanel::startConnection()
{
    if (closedByUser_ || shutdownRequested_ || !client_)
        return;
    operation_.setConnectionState(SftpConnectionState::Connecting);
    QString error;
    if (!client_->start(&error)) {
        operation_.setConnectionState(SftpConnectionState::Closed);
        qCWarning(lcSftp) << "SFTP start failed:" << error;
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
    if (!searchEngine_.isActive() && !target.isEmpty() && target == currentPath_ && tree_) {
        captureCurrentViewState(target);
    } else {
        clearPendingViewState();
    }
    if (searchEngine_.isActive())
        resetSearchState();
    SftpNavigatingWork *navigation =
        operation_.beginWork(SftpNavigatingWork{target, kInvalidSftpRequestId});
    if (!navigation)
        return;
    setBusy(true);
    setStatus(QStringLiteral("读取目录…"));
    navigation->requestId = client_->listDirectory(target, false);
}

void SftpPanel::activateItem(const QModelIndex &viewIndex)
{
    const int sourceRow = sourceRowForViewIndex(viewIndex);
    if (sourceRow < 0 || !canOperate())
        return;
    const SftpEntryRow &row = entryModel_->rowAt(sourceRow);
    if (row.kind == SftpEntryRow::Kind::Placeholder)
        return;
    if (row.kind == SftpEntryRow::Kind::Parent) {
        navigate(parentRemotePath(currentPath_));
        return;
    }
    const QString remotePath = row.remotePath;
    if (remotePath.isEmpty())
        return;
    if (row.entry.isDirectory) {
        navigate(remotePath);
        return;
    }
    if (row.entry.isSymlink) {
        if (!client_ || operation_.hasActiveWork())
            return;
        SftpResolvingLinkWork *resolving = operation_.beginWork(
            SftpResolvingLinkWork{remotePath, kInvalidSftpRequestId});
        if (!resolving)
            return;
        setBusy(true);
        setStatus(QStringLiteral("正在解析符号链接…"));
        resolving->requestId = client_->resolveSymlink(remotePath);
        return;
    }
    downloadItems({entrySelection(sourceRow)});
}

int SftpPanel::findSourceRowForRemotePath(const QString &remotePath)
{
    if (!entryModel_)
        return -1;
    const int found = entryModel_->rowForRemotePath(remotePath);
    if (found >= 0)
        return found;

    int targetIndex = -1;
    if (displayShowsSearch_) {
        for (int i = 0; i < searchEngine_.hits().size(); ++i) {
            if (searchEngine_.hits().at(i).remotePath == remotePath) {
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
        return -1;
    const int total = displayShowsSearch_ ? searchEngine_.hits().size() : displayEntries_.size();
    while (renderedEntryCount_ <= targetIndex && renderedEntryCount_ < total) {
        const int before = renderedEntryCount_;
        renderNextPage();
        if (renderedEntryCount_ == before)
            break;
    }
    return entryModel_->rowForRemotePath(remotePath);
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

    // Listings already hold busy; interactive sort/filter refreshes acquire it
    // and keep the filter editor enabled until the current generation applies.
    const bool acquireBusy = operation_.beginDisplayRefresh(holdBusy, busy_);
    if (acquireBusy)
        setBusy(true);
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
    if (!tree_ || !entryModel_)
        return;
    clearRenameState();
    const QString normalized = normalizedRemotePath(path);
    if (!(pendingViewRestore_ && pendingViewPath_ == normalized)
        && displayPath_ == path) {
        captureCurrentViewState(path);
    }

    displayPath_ = path;
    displayEntries_ = std::move(entries);
    displayShowsSearch_ = false;
    renderedEntryCount_ = 0;

    QVector<SftpEntryRow> initialRows;
    const bool showParent = filterText_.isEmpty() && currentPath_ != QLatin1String("/");
    const int firstPageEnd = qMin(kSftpDisplayPageSize, displayEntries_.size());
    initialRows.reserve((showParent ? 1 : 0) + firstPageEnd);
    if (showParent)
        initialRows.append(SftpEntryRow::parentRow());
    for (int i = 0; i < firstPageEnd; ++i) {
        const SftpEntry &entry = displayEntries_.at(i);
        initialRows.append(makeEntryRow(entry.name, entry,
                                        joinRemotePath(displayPath_, entry.name)));
    }
    renderedEntryCount_ = firstPageEnd;
    entryModel_->setRows(std::move(initialRows));

    operation_.setDisplayRefreshActive(false);
    if (pendingViewRestore_ && pendingViewPath_ == normalized)
        restorePendingViewState();
    else if (filterText_.isEmpty())
        tree_->scrollToTop();
    clearPendingViewState();

    const bool releaseBusy = operation_.finishDisplayRefresh();
    if (releaseBusy)
        setBusy(false);
    else if (busy_)
        setBusy(true);
    updateLoadMoreButton();
}

void SftpPanel::renderNextPage()
{
    if (!tree_ || !entryModel_ || (!displayShowsSearch_ && displayPath_.isEmpty()))
        return;
    const int total = displayShowsSearch_ ? searchEngine_.hits().size()
                                          : displayEntries_.size();
    const int end = qMin(renderedEntryCount_ + kSftpDisplayPageSize,
                         total);
    if (end > renderedEntryCount_) {
        QVector<SftpEntryRow> batch;
        batch.reserve(end - renderedEntryCount_);
        for (; renderedEntryCount_ < end; ++renderedEntryCount_) {
            if (displayShowsSearch_) {
                const SearchHit &hit = searchEngine_.hits().at(renderedEntryCount_);
                batch.append(makeEntryRow(hit.relativePath, hit.entry, hit.remotePath));
            } else {
                const SftpEntry &entry = displayEntries_.at(renderedEntryCount_);
                batch.append(makeEntryRow(entry.name, entry,
                                          joinRemotePath(displayPath_, entry.name)));
            }
        }
        entryModel_->appendEntryRows(batch);
    }
    updateLoadMoreButton();
}

void SftpPanel::renderAllEntries()
{
    if (!tree_ || (!displayShowsSearch_ && displayPath_.isEmpty()))
        return;
    for (;;) {
        const int total = displayShowsSearch_ ? searchEngine_.hits().size()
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
    const int total = displayShowsSearch_ ? searchEngine_.hits().size()
                                          : displayEntries_.size();
    const int remaining = total - renderedEntryCount_;
    const bool refreshing = operation_.displayRefreshActive();
    const bool visible = displayShowsSearch_
        ? searchEngine_.isActive() && !searchEngine_.isRunning() && !refreshing && !busy_
            && remaining > 0
        : !searchEngine_.isActive() && !refreshing && !busy_ && remaining > 0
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
    if (!tree_ || !entryModel_)
        return;
    pendingViewRestore_ = true;
    pendingViewPath_ = normalizedRemotePath(path);
    pendingSelectedPaths_.clear();
    pendingCurrentPath_.clear();
    pendingScrollValue_ =
        tree_->verticalScrollBar() ? tree_->verticalScrollBar()->value() : 0;
    const int currentRow = sourceRowForViewIndex(tree_->currentIndex());
    if (currentRow >= 0) {
        const SftpEntryRow &row = entryModel_->rowAt(currentRow);
        if (row.kind == SftpEntryRow::Kind::Entry)
            pendingCurrentPath_ = row.remotePath;
    }
    for (int sourceRow : selectedSourceRows()) {
        const SftpEntryRow &row = entryModel_->rowAt(sourceRow);
        if (!row.remotePath.isEmpty())
            pendingSelectedPaths_.append(row.remotePath);
    }
}

void SftpPanel::restorePendingViewState()
{
    if (!tree_ || !entryModel_ || !pendingViewRestore_
        || pendingViewPath_ != normalizedRemotePath(currentPath_)) {
        return;
    }
    const int total = displayShowsSearch_ ? searchEngine_.hits().size() : displayEntries_.size();
    QSet<QString> pendingSelected;
    for (const QString &path : pendingSelectedPaths_)
        pendingSelected.insert(path);
    int targetCount = qMin(renderedEntryCount_, total);
    if (displayShowsSearch_) {
        for (int i = 0; i < searchEngine_.hits().size(); ++i) {
            const QString &path = searchEngine_.hits().at(i).remotePath;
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

    QItemSelection selection;
    for (const QString &path : pendingSelectedPaths_) {
        const int sourceRow = entryModel_->rowForRemotePath(path);
        if (sourceRow < 0)
            continue;
        selection.select(viewIndexForSourceRow(sourceRow, 0),
                         viewIndexForSourceRow(sourceRow, SftpEntryModel::ColumnCount - 1));
    }
    const int currentSourceRow = pendingCurrentPath_.isEmpty()
        ? -1
        : entryModel_->rowForRemotePath(pendingCurrentPath_);
    if (QItemSelectionModel *selectionModel = tree_->selectionModel()) {
        selectionModel->clearSelection();
        if (!selection.isEmpty())
            selectionModel->select(selection, QItemSelectionModel::Select);
        if (currentSourceRow >= 0) {
            selectionModel->setCurrentIndex(
                viewIndexForSourceRow(currentSourceRow, 0),
                QItemSelectionModel::NoUpdate);
        }
    }
    if (QScrollBar *bar = tree_->verticalScrollBar()) {
        bar->setValue(qBound(bar->minimum(), pendingScrollValue_, bar->maximum()));
    }
}

void SftpPanel::cancelDisplayRefresh()
{
    ++displayGeneration_;
    operation_.clearDisplayRefresh();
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
    switch (settings.sortField) {
    case SftpSortField::Size:
        sortColumn_ = SortColumn::Size;
        break;
    case SftpSortField::Modified:
        sortColumn_ = SortColumn::Modified;
        break;
    case SftpSortField::Name:
    default:
        sortColumn_ = SortColumn::Name;
        break;
    }
    sortAscending_ = settings.sortAscending;
    directoriesFirst_ = settings.directoriesFirst;
    SftpSearchLimits boundedLimits;
    boundedLimits.maxDirectories = qBound(1, settings.searchMaxDirectories,
                                          kSftpSearchDirectoriesLimit);
    boundedLimits.maxEntries = qBound(1, settings.searchMaxEntries,
                                      kSftpSearchEntriesLimit);
    boundedLimits.maxResults = qBound(1, settings.searchMaxResults,
                                      kSftpSearchResultsLimit);
    searchEngine_.setLimits(boundedLimits);
    bookmarks_.clear();
    for (const QString &path : settings.bookmarks) {
        if (!isValidSessionRemoteDirectory(path) || bookmarks_.contains(path))
            continue;
        bookmarks_.append(path);
        if (bookmarks_.size() >= kSftpBookmarksLimit)
            break;
    }
    if (!renamingIndex_.isValid())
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
    const bool retryClosed = operation_.isClosed() && !closedByUser_ && !shutdownRequested_;
    spec_ = spec;
    if (!client_)
        return;
    client_->updateLaunchSpec(spec);
    if (!retryClosed)
        return;
    operation_.setConnectionState(SftpConnectionState::Reconnecting);
    setBusy(true);
    setStatus(QStringLiteral("正在重新连接 SFTP…"));
    QString error;
    if (!client_->reconnect(&error)) {
        operation_.setConnectionState(SftpConnectionState::Closed);
        qCWarning(lcSftp) << "SFTP reconnect failed after launch-spec update:"
                          << error;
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
    if (!searchEngine_.isActive() && target == currentPath_)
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
    if (closedByUser_ || shutdownRequested_ || operation_.isReconnecting())
        return;
    operation_.setConnectionState(SftpConnectionState::Reconnecting);
    if (editingPath_)
        finishPathEdit();
    if (operation_.is<SftpResolvingLinkWork>()
        || operation_.is<SftpMovingWork>()
        || operation_.is<SftpFileOperationWork>()) {
        operation_.finishWork();
    }
    cancelDisplayRefresh();
    const SftpDirectoryUploadWork *uploadWork =
        operation_.workAs<SftpDirectoryUploadWork>();
    const bool wasUploadScanning = uploadWork && uploadWork->scanning;
    cancelUploadScan();
    const SftpTransferWork *transferWork =
        operation_.workAs<SftpTransferWork>();
    if (wasUploadScanning && !operation_.is<SftpDirectoryDownloadWork>()
        && !operation_.is<SftpDeleteWork>()
        && !operation_.is<SftpPermissionWork>()
        && !operation_.is<SftpCopyWork>()
        && (!transferWork || transferWork->remaining == 0)) {
        if (cancelButton_)
            cancelButton_->hide();
        if (progressBar_)
            progressBar_->hide();
    }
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
    operation_.setConnectionState(SftpConnectionState::Reconnecting);
    const SftpDirectoryUploadWork *uploadWork =
        operation_.workAs<SftpDirectoryUploadWork>();
    const bool wasUploadScanning = uploadWork && uploadWork->scanning;
    cancelUploadScan();
    const SftpTransferWork *transferWork =
        operation_.workAs<SftpTransferWork>();
    if (wasUploadScanning && !operation_.is<SftpDirectoryDownloadWork>()
        && !operation_.is<SftpDeleteWork>()
        && !operation_.is<SftpPermissionWork>()
        && !operation_.is<SftpCopyWork>()
        && (!transferWork || transferWork->remaining == 0)) {
        if (cancelButton_)
            cancelButton_->hide();
        if (progressBar_)
            progressBar_->hide();
    }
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
    operation_.setConnectionState(SftpConnectionState::Ready);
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
    if (!searchEngine_.isActive() && !currentPath_.isEmpty()) {
        pendingNavigationStatus_ = QStringLiteral("SFTP 连接已恢复");
        navigate(currentPath_);
    } else {
        setStatus(QStringLiteral("SFTP 连接已恢复"));
    }
}

void SftpPanel::manualReconnect()
{
    if (!client_ || closedByUser_ || shutdownRequested_ || operation_.isReconnecting())
        return;
    if (reconnectButton_)
        reconnectButton_->hide();
    operation_.setConnectionState(SftpConnectionState::Reconnecting);
    setBusy(true);
    setStatus(QStringLiteral("正在重新连接 SFTP…"));
    QString error;
    if (!client_->reconnect(&error)) {
        operation_.setConnectionState(SftpConnectionState::Closed);
        qCWarning(lcSftp) << "Manual SFTP reconnect failed:" << error;
        setStatus(QStringLiteral("重新连接 SFTP 失败"), true);
        if (reconnectButton_)
            reconnectButton_->show();
        if (!error.isEmpty() && statusLabel_)
            statusLabel_->setToolTip(error);
    }
}

bool SftpPanel::hasActiveWork() const
{
    return operation_.hasActiveWork();
}

SftpSettings SftpPanel::currentSettings() const
{
    SftpSettings settings;
    if (sortColumn_ == SortColumn::Size)
        settings.sortField = SftpSortField::Size;
    else if (sortColumn_ == SortColumn::Modified)
        settings.sortField = SftpSortField::Modified;
    else
        settings.sortField = SftpSortField::Name;
    settings.sortAscending = sortAscending_;
    settings.directoriesFirst = directoriesFirst_;
    settings.searchMaxDirectories = searchEngine_.limits().maxDirectories;
    settings.searchMaxEntries = searchEngine_.limits().maxEntries;
    settings.searchMaxResults = searchEngine_.limits().maxResults;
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
    if (!canOperate() || renamingIndex_.isValid() || creatingEntry_)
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
    if (!canOperate() || renamingIndex_.isValid() || creatingEntry_)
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
    if (searchEngine_.isActive()) {
        if (searchEngine_.isRunning())
            return;
        cancelDisplayRefresh();
        std::sort(searchEngine_.mutableHits().begin(), searchEngine_.mutableHits().end(),
                  [this](const SearchHit &a, const SearchHit &b) {
                      return searchHitLess(a, b);
                  });
        displayShowsSearch_ = true;
        renderedEntryCount_ = 0;
        entryModel_->clear();
        renderNextPage();
        tree_->scrollToTop();
        return;
    }
    if (!currentPath_.isEmpty()) {
        if (busy_ && !operation_.displayRefreshOwnsBusy()) {
            filterRefreshPending_ = true;
            operation_.setDisplayRefreshActive(true);
            ++displayGeneration_;
            updateLoadMoreButton();
            return;
        }
        populate(currentPath_, currentEntries_, false);
    }
}


void SftpPanel::setBusy(bool busy)
{
    busy_ = busy;
    if (refreshButton_)
        refreshButton_->setEnabled(!busy && operation_.isConnected());
    if (newDirButton_)
        newDirButton_->setEnabled(!busy && operation_.isConnected());
    if (newFileButton_)
        newFileButton_->setEnabled(!busy && operation_.isConnected());
    if (uploadButton_)
        uploadButton_->setEnabled(!busy && operation_.isConnected());
    if (uploadDirButton_)
        uploadDirButton_->setEnabled(!busy && operation_.isConnected());
    if (downloadButton_)
        downloadButton_->setEnabled(!busy && operation_.isConnected());
    if (filterEdit_)
        filterEdit_->setEnabled(!busy || operation_.displayRefreshOwnsBusy());
    if (filterButton_)
        filterButton_->setEnabled(!searchEngine_.isActive()
                                  && (!busy || operation_.displayRefreshOwnsBusy()));
    if (searchButton_)
        searchButton_->setEnabled(!searchEngine_.isActive() && !busy && operation_.isConnected());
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
    if (!busy_ && filterRefreshPending_ && !searchEngine_.isActive()
        && !currentPath_.isEmpty() && !operation_.is<SftpNavigatingWork>()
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

int SftpPanel::sourceRowForViewIndex(const QModelIndex &viewIndex) const
{
    if (!viewIndex.isValid() || !entryProxy_ || !entryModel_)
        return -1;
    const QModelIndex sourceIndex = entryProxy_->mapToSource(viewIndex);
    if (!sourceIndex.isValid() || sourceIndex.row() < 0
        || sourceIndex.row() >= entryModel_->rowCount()) {
        return -1;
    }
    return sourceIndex.row();
}

QModelIndex SftpPanel::viewIndexForSourceRow(int sourceRow, int column) const
{
    if (!entryProxy_ || !entryModel_ || sourceRow < 0
        || sourceRow >= entryModel_->rowCount() || column < 0
        || column >= SftpEntryModel::ColumnCount) {
        return QModelIndex();
    }
    return entryProxy_->mapFromSource(entryModel_->index(sourceRow, column));
}

QList<int> SftpPanel::selectedSourceRows() const
{
    QList<int> rows;
    if (!tree_ || !tree_->selectionModel() || !entryModel_)
        return rows;
    const QModelIndexList selected =
        tree_->selectionModel()->selectedRows(SftpEntryModel::NameColumn);
    rows.reserve(selected.size());
    for (const QModelIndex &index : selected) {
        const int sourceRow = sourceRowForViewIndex(index);
        if (sourceRow < 0)
            continue;
        if (entryModel_->rowAt(sourceRow).kind != SftpEntryRow::Kind::Entry)
            continue;
        rows.append(sourceRow);
    }
    return rows;
}

SftpPanel::EntrySelection SftpPanel::entrySelection(int sourceRow) const
{
    if (!entryModel_ || sourceRow < 0 || sourceRow >= entryModel_->rowCount())
        return EntrySelection();
    const SftpEntryRow &row = entryModel_->rowAt(sourceRow);
    const QString remotePath = row.remotePath.isEmpty()
        ? joinRemotePath(currentPath_, row.displayName)
        : row.remotePath;
    return {QFileInfo(remotePath).fileName(), remotePath,
            clampRemoteSize(row.entry.size),
            row.entry.isDirectory,
            row.entry.isSymlink,
            row.entry.permissions,
            row.entry.mtime,
            row.entry.isRegularFile};
}


bool SftpPanel::canAcceptLocalFileDrop() const
{
    return canOperate() && !searchEngine_.isActive() && !searchEngine_.isRunning();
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
        if (keyEvent->matches(QKeySequence::SelectAll) && !renamingIndex_.isValid()
            && canOperate()) {
            const int total = displayShowsSearch_ ? searchEngine_.hits().size()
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
            if (QItemSelectionModel *selectionModel = tree_->selectionModel()) {
                QItemSelection selection;
                const int rowCount = entryModel_->rowCount();
                int runStart = -1;
                for (int i = 0; i <= rowCount; ++i) {
                    const bool selectable = i < rowCount
                        && entryModel_->rowAt(i).kind == SftpEntryRow::Kind::Entry;
                    if (selectable && runStart < 0) {
                        runStart = i;
                    } else if (!selectable && runStart >= 0) {
                        selection.select(
                            viewIndexForSourceRow(runStart, 0),
                            viewIndexForSourceRow(i - 1, SftpEntryModel::ColumnCount - 1));
                        runStart = -1;
                    }
                }
                selectionModel->clearSelection();
                if (!selection.isEmpty())
                    selectionModel->select(selection, QItemSelectionModel::Select);
            }
            return true;
        }
        if (keyEvent->key() == Qt::Key_F5 && !renamingIndex_.isValid() && canOperate()) {
            navigate(currentPath_);
            return true;
        }
        if (keyEvent->key() == Qt::Key_Delete && !renamingIndex_.isValid() && canOperate()) {
            const QList<EntrySelection> entries = selectedEntries();
            if (!entries.isEmpty()) {
                deleteItems(entries);
                return true;
            }
        }
        if (keyEvent->key() == Qt::Key_F2 && !searchEngine_.isActive() && canOperate()) {
            const int sourceRow = sourceRowForViewIndex(tree_->currentIndex());
            if (sourceRow >= 0
                && entryModel_->rowAt(sourceRow).kind == SftpEntryRow::Kind::Entry) {
                renameItem(entrySelection(sourceRow));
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
    for (int sourceRow : selectedSourceRows())
        entries.append(entrySelection(sourceRow));
    return entries;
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
