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
