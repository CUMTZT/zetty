#include "core/SshConfigResolver.h"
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

namespace zetty {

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
    QTemporaryFile probe(QDir(directory).filePath(QStringLiteral(".zetty-case-XXXXXX")));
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

    promptHandler_ = std::move(promptHandler);
    createClient();
    editManager_ = new SftpEditManager(
        [this](QObject *parent) {
            return SftpClient::create(clientSpec(), promptHandler_, parent);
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
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            [this]() { applyTheme(); });

    setBusy(true);
    setStatus(QCoreApplication::translate("zetty", "正在连接 SFTP…"));
    QTimer::singleShot(0, this, [this]() { startConnection(); });
}

SftpLaunchSpec SftpPanel::clientSpec() const
{
    SftpLaunchSpec active = spec_;
    if (interactivePlan_) {
        active.useSystemSftp = false;
        active.builtinPlan = *interactivePlan_;
    }
    return active;
}

void SftpPanel::createClient()
{
    SftpPromptHandler prompt = promptHandler_;
    if (interactivePlan_) {
        prompt = [guard = QPointer<SftpPanel>(this), handler = promptHandler_](
                     const SshPromptRequest &request, SshPromptResponseCallback complete,
                     SshPromptCancelledCallback cancelled) {
            if (!guard || guard->shutdownRequested_) {
                complete({});
                return;
            }
            handler(request, [guard, complete = std::move(complete)](SshPromptResponse response) {
                if (guard)
                    guard->loginCancelled_ = !response.accepted;
                complete(std::move(response));
            }, std::move(cancelled));
        };
    }
    client_ = SftpClient::create(clientSpec(), std::move(prompt), this);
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
        initialListingFallbacks_.clear();
        if (homePath_ != path)
            initialListingFallbacks_.push_back(homePath_);
        const QString rootPath = QStringLiteral("/");
        if (rootPath != path
            && (initialListingFallbacks_.empty()
                || initialListingFallbacks_.front() != rootPath)) {
            initialListingFallbacks_.push_back(rootPath);
        }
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
                            QCoreApplication::translate("zetty", "无法打开上传目标目录：\n%1\n\n%2")
                                .arg(failedPath, error);
                        if (failedBatches > 1) {
                            uploadFailure +=
                                QCoreApplication::translate("zetty", "\n\n已取消 %1 个上传批次（共 %2 项），"
                                               "不会改投到其它目录。")
                                    .arg(failedBatches)
                                    .arg(failedItems);
                        } else {
                            uploadFailure +=
                                QCoreApplication::translate("zetty", "\n\n已取消该上传批次（共 %1 项），"
                                               "不会改投到其它目录。")
                                    .arg(failedItems);
                        }
                        guard->setStatus(QCoreApplication::translate("zetty", "上传目标不可用"), true);
                        guard->showError(QCoreApplication::translate("zetty", "上传失败"), uploadFailure);
                        if (!guard)
                            return;
                    }
                    // Retry each initial fallback at most once.
                    guard->setBusy(false);
                    if (!guard->initialListingFallbacks_.empty()) {
                        const QString fallback = guard->initialListingFallbacks_.front();
                        guard->initialListingFallbacks_.pop_front();
                        guard->navigate(fallback);
                        if (!uploadFailure.isEmpty()) {
                            guard->pendingNavigationStatus_ =
                                QCoreApplication::translate("zetty", "上传已取消：目标目录不可用");
                        }
                        return;
                    }
                    if (!uploadFailure.isEmpty())
                        return;
                    guard->setStatus(QCoreApplication::translate("zetty", "读取目录失败"), true);
                    guard->showError(QCoreApplication::translate("zetty", "无法读取目录"), error);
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
                    setStatus(QCoreApplication::translate("zetty", "已连接 · %1 项").arg(entries.size()));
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
                    setStatus(QCoreApplication::translate("zetty", "无法解析符号链接"), true);
                    showError(QCoreApplication::translate("zetty", "无法解析符号链接"), error);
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
                    ? QCoreApplication::translate("zetty", "上传") : QCoreApplication::translate("zetty", "下载");
                QString status = QCoreApplication::translate("zetty", "%1失败，正在重试 %2/%3")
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
                    ? QCoreApplication::translate("zetty", "正在上传") : QCoreApplication::translate("zetty", "正在下载");
                const QString queueSuffix =
                    transferWork->paused ? QCoreApplication::translate("zetty", " · 队列已暂停") : QString();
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
                            finalError = QCoreApplication::translate("zetty", "传输失败");
                        transferWork->error = finalError;
                    }
                }
                transferQueue_.finishCurrent(finalState, finalError);
                --transferWork->remaining;
                if (transferWork->remaining > 0) {
                    if (transferWork->cancelRequested) {
                        setStatus(QCoreApplication::translate("zetty", "正在取消传输 · 剩余 %1 / %2")
                                      .arg(transferWork->remaining)
                                      .arg(transferWork->total));
                    } else if (transferWork->paused) {
                        setStatus(QCoreApplication::translate("zetty", "传输已暂停 · 剩余 %1 / %2")
                                      .arg(transferWork->remaining)
                                      .arg(transferWork->total));
                    } else if (transferWork->total > 1) {
                        setStatus(QCoreApplication::translate("zetty", "%1 · 剩余 %2 / %3")
                                      .arg(transferWork->uploads
                                               ? QCoreApplication::translate("zetty", "上传中")
                                               : QCoreApplication::translate("zetty", "下载中"))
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
                        setStatus(QCoreApplication::translate("zetty", "目录上传已取消"));
                        return;
                    }
                    if (!success) {
                        const QString message =
                            error.isEmpty()
                                ? QCoreApplication::translate("zetty", "无法创建远端目录：%1").arg(path)
                                : error;
                        clearUploadDirectoryState();
                        progressBar_->hide();
                        cancelButton_->hide();
                        setBusy(false);
                        setStatus(QCoreApplication::translate("zetty", "目录上传失败"), true);
                        showError(QCoreApplication::translate("zetty", "上传目录"), message);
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
                            ? QCoreApplication::translate("zetty", "无法移动 %1").arg(path)
                            : error;
                        const bool retry = ZDialog::confirm(
                            this, QCoreApplication::translate("zetty", "移动失败"),
                            message + QCoreApplication::translate("zetty", "\n\n是否重试移动？"),
                            QCoreApplication::translate("zetty", "重试"));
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
                        ? QCoreApplication::translate("zetty", "修改权限失败")
                        : (moved ? QCoreApplication::translate("zetty", "移动失败")
                                 : QCoreApplication::translate("zetty", "SFTP 操作失败"));
                    guard->showError(failureTitle, error);
                    return;
                }
                if (!guard)
                    return;
                if (action == QLatin1String("mkdir"))
                    setStatus(QCoreApplication::translate("zetty", "目录已创建"));
                else if (action == QLatin1String("rename")) {
                    setStatus(moved ? QCoreApplication::translate("zetty", "已移动") : QCoreApplication::translate("zetty", "已重命名"));
                }
                else if (action == QLatin1String("chmod"))
                    setStatus(QCoreApplication::translate("zetty", "权限已修改"));
                else
                    setStatus(QCoreApplication::translate("zetty", "已删除"));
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
#ifdef Q_OS_WIN
        // Windows OpenSSH cannot share the terminal's password with sftp -b.
        // Switch only on the initial login, before any transfers have started.
        if (spec_.useSystemSftp && !interactivePlan_ && !everReady_ && promptHandler_
            && !closedByUser_ && !shutdownRequested_ && spec_.controlPath.isEmpty()
            && !spec_.profile.proxy.isEnabled() && spec_.jumpHosts.isEmpty() && spec_.profile.extraArgs.trimmed().isEmpty()
            && message.contains(QStringLiteral(": Permission denied ("))) {
            setStatus(QCoreApplication::translate("zetty", "正在检查 SFTP 登录方式…"));
            auto *watcher = new QFutureWatcher<SshResolvedConfig>(client_);
            connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, message]() {
                watcher->deleteLater();
                if (closedByUser_ || shutdownRequested_)
                    return;
                interactivePlan_ = interactiveSftpPlan(spec_, message, watcher->result());
                if (!interactivePlan_) {
                    handleConnectionClosed(message);
                    return;
                }
                client_->disconnect(this);
                client_->deleteLater();
                createClient();
                setStatus(QCoreApplication::translate("zetty", "正在使用内置 SFTP 单独登录…"));
                startConnection();
            });
            watcher->setFuture(QtConcurrent::run([profile = spec_.profile]() {
                return resolveSshConfigHost(profile.host, {}, profile.user, profile.port);
            }));
            return;
        }
#endif
        handleConnectionClosed(message);
    });
}

void SftpPanel::handleConnectionClosed(const QString &message)
{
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
        ? QCoreApplication::translate("zetty", "等待中的 %1 项上传已取消。").arg(pendingItems)
        : QString();
    if (loginCancelled_) {
        loginCancelled_ = false;
        setBusy(true);
        setStatus(pendingItems > 0 ? QCoreApplication::translate("zetty", "已取消登录，等待上传的任务已取消")
                                   : QCoreApplication::translate("zetty", "已取消 SFTP 登录"));
    } else if (!everReady_) {
        setBusy(true);
        setStatus(pendingItems > 0
                      ? QCoreApplication::translate("zetty", "连接失败，上传已取消")
                      : QCoreApplication::translate("zetty", "连接失败"),
                  true);
        QString text = message;
        if (!pendingNote.isEmpty())
            text = text.isEmpty() ? pendingNote : text + QStringLiteral("\n\n") + pendingNote;
        if (!text.isEmpty()) {
            showError(QCoreApplication::translate("zetty", "SFTP 连接失败"), text);
            if (!guard)
                return;
        }
    } else {
        setBusy(true);
        setStatus(pendingItems > 0
                      ? QCoreApplication::translate("zetty", "连接已断开，上传已取消")
                      : QCoreApplication::translate("zetty", "连接已断开"),
                  true);
        if (!pendingNote.isEmpty()) {
            showError(QCoreApplication::translate("zetty", "上传已取消"),
                      QCoreApplication::translate("zetty", "SFTP 连接已断开，%1").arg(pendingNote));
            if (!guard)
                return;
        }
    }
    if (reconnectButton_) {
        reconnectButton_->setEnabled(true);
        reconnectButton_->show();
    }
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

} // namespace zetty
