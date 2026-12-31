#include "core/SftpTransfer.h"
#include "core/QtCompat.h"
#include "core/SftpCopyJob.h"
#include "core/SftpPathUtils.h"
#include "ui/SftpPanel.h"
#include "ui/SftpPanelInternal.h"

#include "ui/IconButton.h"
#include "ui/IconPainter.h"
#include "ui/LocalFileDrop.h"
#include "ui/SftpEditManager.h"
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
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <QShortcut>
#include <QSignalBlocker>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QTimer>
#include <QTreeView>
#include <QVBoxLayout>
#include <QVariant>
#include <QtConcurrent>

#include <algorithm>
#include <atomic>
#include <memory>
#include <utility>

namespace zetty {

using namespace sftp_panel;

void SftpPanel::cancelActiveTransfers()
{
    if (!cancelButton_ || !cancelButton_->isEnabled())
        return;
    SftpTransferWork *transferWork = operation_.workAs<SftpTransferWork>();
    const int transferRemaining = transferWork ? transferWork->remaining : 0;
    if (SftpCopyWork *copyWork = operation_.workAs<SftpCopyWork>()) {
        cancelButton_->setEnabled(false);
        setStatus(QCoreApplication::translate("zetty", "正在取消复制…"));
        if (copyWork->job)
            copyWork->job->cancel();
        return;
    }
    if (SftpDirectoryDownloadWork *downloadWork =
            operation_.workAs<SftpDirectoryDownloadWork>();
        downloadWork && downloadWork->scan.isActive() && transferRemaining == 0) {
        cancelButton_->setEnabled(false);
        downloadWork->scan.requestCancel();
        setStatus(QCoreApplication::translate("zetty", "正在取消目录下载…"));
        return;
    }
    if (SftpDirectoryUploadWork *uploadWork =
            operation_.workAs<SftpDirectoryUploadWork>();
        uploadWork && uploadWork->scanning) {
        cancelUploadScan();
        if (cancelButton_) {
            cancelButton_->setEnabled(false);
            cancelButton_->hide();
        }
        if (progressBar_)
            progressBar_->hide();
        setBusy(false);
        setStatus(QCoreApplication::translate("zetty", "目录上传已取消"));
        return;
    }
    if (SftpDirectoryUploadWork *uploadWork =
            operation_.workAs<SftpDirectoryUploadWork>();
        uploadWork && uploadWork->planner.isActive() && transferRemaining == 0) {
        cancelButton_->setEnabled(false);
        uploadWork->planner.requestCancel();
        setStatus(QCoreApplication::translate("zetty", "正在取消目录上传…"));
        return;
    }
    if (transferWork && transferWork->remaining > 0) {
        cancelButton_->setEnabled(false);
        transferWork->cancelRequested = true;
        transferWork->paused = false;
        const int canceledPending = transferQueue_.cancelAllPending();
        transferWork->remaining -= canceledPending;
        setStatus(QCoreApplication::translate("zetty", "正在取消传输…"));
        updateTransferControls();
        emit transferQueueChanged();
        if (transferQueue_.hasCurrent())
            client_->cancelTransfers();
        else if (transferWork->remaining == 0)
            finishTransferBatch(true);
        return;
    }
}

void SftpPanel::submitTransferBatch(const QVector<TransferTask> &tasks,
                                    const QString &status, bool clearFailed,
                                    const QString &successStatus)
{
    if (!client_ || tasks.isEmpty())
        return;
    const SftpTransferWork *existingTransfer =
        operation_.workAs<SftpTransferWork>();
    if (transferQueue_.hasCurrent()
        || (existingTransfer && existingTransfer->remaining > 0)) {
        setStatus(QCoreApplication::translate("zetty", "仍有传输任务进行中，无法覆盖当前队列"), true);
        return;
    }
    SftpTransferWork::BatchKind batchKind = SftpTransferWork::BatchKind::Generic;
    int skipped = 0;
    SftpDirectoryDownloadWork *downloadWork =
        operation_.workAs<SftpDirectoryDownloadWork>();
    SftpDirectoryUploadWork *uploadWork =
        operation_.workAs<SftpDirectoryUploadWork>();
    if (downloadWork || uploadWork) {
        if (!operation_.isConnected()) {
            if (downloadWork)
                downloadWork->scan.clear();
            else if (uploadWork)
                uploadWork->planner.clear();
            operation_.finishWork();
            progressBar_->hide();
            if (cancelButton_)
                cancelButton_->hide();
            setBusy(false);
            return;
        }
        if (downloadWork) {
            batchKind = SftpTransferWork::BatchKind::DirectoryDownload;
            skipped = downloadWork->skipped;
        } else {
            if (uploadWork->hasDirectories)
                batchKind = SftpTransferWork::BatchKind::DirectoryUpload;
            skipped = uploadWork->skipped;
        }
        operation_.finishWork();
    } else if (operation_.hasActiveWork()) {
        setStatus(QCoreApplication::translate("zetty", "仍有任务进行中，无法开始新的传输"), true);
        return;
    }
    SftpTransferWork *transferWork = operation_.beginWork(SftpTransferWork{});
    if (!transferWork) {
        progressBar_->hide();
        if (cancelButton_)
            cancelButton_->hide();
        if (!operation_.hasActiveWork())
            setBusy(false);
        return;
    }
    transferQueue_.submitBatch(tasks, clearFailed);
    transferWork->batchKind = batchKind;
    transferWork->skipped = skipped;
    transferWork->uploads = transferQueue_.pending().front().upload;
    transferWork->remaining = transferQueue_.pendingCount();
    transferWork->total = transferQueue_.pendingCount();
    transferWork->succeeded = 0;
    transferWork->error.clear();
    transferWork->cancelRequested = false;
    transferWork->paused = false;
    transferWork->removedCount = 0;
    transferWork->requestId = kInvalidSftpRequestId;
    transferWork->successStatus = successStatus;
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
    SftpTransferWork *transferWork = operation_.workAs<SftpTransferWork>();
    if (!client_ || !transferWork || transferQueue_.hasCurrent()
        || transferQueue_.pending().empty()
        || transferWork->cancelRequested || transferWork->paused
        || !operation_.isConnected() || closedByUser_ || shutdownRequested_) {
        return;
    }
    const std::optional<TransferTask> next = transferQueue_.takeNextPending();
    if (!next)
        return;
    const TransferTask &task = *next;
    transferWork->uploads = task.upload;
    const QString source = task.upload ? task.localPath : task.remotePath;
    const QString name = QFileInfo(source).fileName();
    setStatus(name.isEmpty()
                  ? (task.upload ? QCoreApplication::translate("zetty", "正在上传…")
                                 : QCoreApplication::translate("zetty", "正在下载…"))
                  : QCoreApplication::translate("zetty", "正在%1 %2…")
                        .arg(task.upload ? QCoreApplication::translate("zetty", "上传") : QCoreApplication::translate("zetty", "下载"),
                             name));
    if (task.upload) {
        transferWork->requestId =
            client_->uploadFile(task.localPath, task.remotePath, task.allowOverwrite);
    } else {
        transferWork->requestId =
            client_->downloadFile(task.remotePath, task.localPath, task.totalSize,
                                  task.allowOverwrite);
    }
    updateTransferControls();
    emit transferQueueChanged();
}

void SftpPanel::finishTransferBatch(bool canceled)
{
    SftpTransferWork *transferWork = operation_.workAs<SftpTransferWork>();
    if (!transferWork)
        return;
    progressBar_->hide();
    if (cancelButton_)
        cancelButton_->hide();
    const QString errorText = transferWork->error;
    const bool directoryDownload =
        transferWork->batchKind == SftpTransferWork::BatchKind::DirectoryDownload;
    const int skippedEntries = transferWork->skipped;
    const bool directoryUpload =
        transferWork->batchKind == SftpTransferWork::BatchKind::DirectoryUpload;
    const int skippedUploads = transferWork->skipped;
    const bool uploads = transferWork->uploads;
    const int succeeded = transferWork->succeeded;
    const int removedCount = transferWork->removedCount;
    const bool customSuccessStatus = !transferWork->successStatus.isEmpty();
    const QString customSuccessText = transferWork->successStatus;
    operation_.finishWork();
    transferQueue_.resetCurrent();
    setBusy(false);
    QString completionStatus;
    if (canceled) {
        if (directoryUpload)
            completionStatus = QCoreApplication::translate("zetty", "目录上传已取消");
        else if (directoryDownload)
            completionStatus = QCoreApplication::translate("zetty", "目录下载已取消");
        else
            completionStatus =
                uploads ? QCoreApplication::translate("zetty", "上传已取消")
                        : QCoreApplication::translate("zetty", "下载已取消");
        if (succeeded > 0) {
            completionStatus += QCoreApplication::translate("zetty", "（已完成 %1 个文件）")
                                    .arg(succeeded);
        }
    } else {
        completionStatus =
            uploads ? QCoreApplication::translate("zetty", "上传完成")
                    : QCoreApplication::translate("zetty", "下载完成");
        if (directoryUpload) {
            completionStatus = QCoreApplication::translate("zetty", "目录上传完成");
            if (skippedUploads > 0) {
                completionStatus +=
                    QCoreApplication::translate("zetty", "（跳过 %1 个符号链接或特殊文件）")
                        .arg(skippedUploads);
            }
        } else if (directoryDownload) {
            completionStatus = QCoreApplication::translate("zetty", "目录下载完成");
            if (skippedEntries > 0) {
                completionStatus +=
                    QCoreApplication::translate("zetty", "（跳过 %1 个符号链接或特殊文件）")
                        .arg(skippedEntries);
            }
        }
        if (!errorText.isEmpty()) {
            if (directoryUpload)
                completionStatus = QCoreApplication::translate("zetty", "目录上传失败");
            else if (directoryDownload)
                completionStatus = QCoreApplication::translate("zetty", "目录下载失败");
            else
                completionStatus =
                    uploads ? QCoreApplication::translate("zetty", "上传失败")
                            : QCoreApplication::translate("zetty", "下载失败");
            if (succeeded > 0) {
                completionStatus +=
                    QCoreApplication::translate("zetty", "（已完成 %1 个文件）")
                        .arg(succeeded);
            }
        } else if (customSuccessStatus) {
            completionStatus = customSuccessText;
        }
    }
    if (!canceled && removedCount > 0) {
        completionStatus += QCoreApplication::translate("zetty", "（已移除 %1 个等待项）")
                                .arg(removedCount);
    }
    const bool refresh = (uploads && succeeded > 0) || directoryUpload;
    QPointer<SftpPanel> guard(this);
    if (!canceled && !errorText.isEmpty()) {
        showError(QCoreApplication::translate("zetty", "传输失败"), errorText);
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
    transferQueue_.appendFinished(task);
}

void SftpPanel::updateRetryFailedButton()
{
    if (!retryFailedButton_)
        return;
    const int count = transferQueue_.failedCount();
    if (count <= 0 || !operation_.isConnected() || busy_
        || closedByUser_ || shutdownRequested_) {
        retryFailedButton_->hide();
        return;
    }
    retryFailedButton_->setText(QCoreApplication::translate("zetty", "失败项（%1）").arg(count));
    QStringList lines;
    for (const TransferTask &task : transferQueue_.failed()) {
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
        lines.append(QCoreApplication::translate("zetty", "… 另有 %1 项").arg(count - lines.size()));
    retryFailedButton_->setToolTip(lines.join(QLatin1Char('\n')));
    retryFailedButton_->setEnabled(true);
    retryFailedButton_->show();
}

void SftpPanel::retryFailedTransfers(const QVector<TransferTask> &tasks)
{
    if (tasks.isEmpty() || !client_ || !operation_.isConnected() || busy_
        || closedByUser_ || shutdownRequested_)
        return;
    const QVector<TransferTask> selected = tasks;
    transferQueue_.removeFailedMatching(selected);
    const QString status = selected.size() == 1
        ? QCoreApplication::translate("zetty", "正在重试失败项…")
        : QCoreApplication::translate("zetty", "正在重试 %1 个失败项…").arg(selected.size());
    submitTransferBatch(selected, status, false);
    updateRetryFailedButton();
}

void SftpPanel::showFailedTransfersMenu()
{
    if (transferQueue_.failed().isEmpty() || !operation_.isConnected() || busy_
        || closedByUser_ || shutdownRequested_)
        return;
    auto *menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    const int count = transferQueue_.failedCount();
    for (int i = 0; i < count; ++i) {
        const TransferTask task = transferQueue_.failed().at(i);
        const QString source = task.upload ? task.localPath : task.remotePath;
        const QString target = task.upload ? task.remotePath : task.localPath;
        const QString name = QFileInfo(source).fileName();
        QAction *action = menu->addAction(
            (task.upload ? QCoreApplication::translate("zetty", "上传 ") : QCoreApplication::translate("zetty", "下载 "))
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
        menu->addAction(QCoreApplication::translate("zetty", "重试全部失败项（%1）").arg(count));
    QPointer<SftpPanel> guard(this);
    connect(retryAll, &QAction::triggered, this, [guard]() {
        if (guard)
            guard->retryFailedTransfers(guard->transferQueue_.failed());
    });
    menu->popup(retryFailedButton_->mapToGlobal(QPoint(0, retryFailedButton_->height())));
}

void SftpPanel::updateTransferControls()
{
    const SftpTransferWork *transferWork =
        operation_.workAs<SftpTransferWork>();
    const bool hasActiveBatch =
        transferWork && transferWork->remaining > 0
        && !operation_.is<SftpCopyWork>();
    if (pauseButton_) {
        pauseButton_->setVisible(hasActiveBatch && !operation_.isClosed() && !closedByUser_
                                 && !shutdownRequested_);
        pauseButton_->setText(transferWork && transferWork->paused
                                  ? QCoreApplication::translate("zetty", "继续")
                                  : QCoreApplication::translate("zetty", "暂停"));
        pauseButton_->setEnabled(hasActiveBatch
                                 && !(transferWork && transferWork->cancelRequested));
        pauseButton_->setToolTip(transferWork && transferWork->paused
                                     ? QCoreApplication::translate("zetty", "继续传输队列")
                                     : QCoreApplication::translate("zetty", "当前文件完成后暂停队列"));
    }
    if (queueButton_) {
        const bool hasQueue = hasActiveBatch || transferQueue_.hasHistory()
            || (transferQueueDialog_ && transferQueueDialog_->isVisible());
        queueButton_->setVisible(hasQueue && !operation_.isClosed() && !closedByUser_
                                 && !shutdownRequested_);
        const int pending = transferQueue_.activeOrPendingCount();
        queueButton_->setText(pending > 0
                                  ? QCoreApplication::translate("zetty", "队列（%1）").arg(pending)
                                  : QCoreApplication::translate("zetty", "队列"));
        queueButton_->setEnabled(!closedByUser_ && !shutdownRequested_);
    }
    updateRetryFailedButton();
}

void SftpPanel::setTransferPaused(bool paused)
{
    SftpTransferWork *transferWork = operation_.workAs<SftpTransferWork>();
    if (!transferWork || transferWork->remaining == 0)
        return;
    if (transferWork->paused == paused) {
        updateTransferControls();
        return;
    }
    transferWork->paused = paused;
    updateTransferControls();
    emit transferQueueChanged();
    if (paused) {
        if (transferQueue_.hasCurrent()) {
            setStatus(QCoreApplication::translate("zetty", "当前文件完成后暂停队列…"));
        } else {
            setStatus(QCoreApplication::translate("zetty", "传输已暂停 · 剩余 %1 / %2")
                          .arg(transferWork->remaining)
                          .arg(transferWork->total));
        }
    } else if (transferQueue_.hasCurrent()) {
        setStatus(QCoreApplication::translate("zetty", "继续传输队列…"));
    } else if (operation_.isConnected()) {
        startNextTransferTask();
    } else {
        setStatus(QCoreApplication::translate("zetty", "等待连接恢复后继续传输…"));
    }
}

void SftpPanel::movePendingTransfer(quint64 id, int delta)
{
    const SftpTransferWork *transferWork =
        operation_.workAs<SftpTransferWork>();
    if (!transferWork || transferWork->cancelRequested
        || !transferQueue_.movePending(id, delta)) {
        return;
    }
    updateTransferControls();
    emit transferQueueChanged();
}

void SftpPanel::removePendingTransfer(quint64 id)
{
    SftpTransferWork *transferWork = operation_.workAs<SftpTransferWork>();
    if (!transferWork || transferWork->cancelRequested
        || !transferQueue_.removePending(id)) {
        return;
    }
    --transferWork->remaining;
    ++transferWork->removedCount;
    if (transferWork->remaining == 0) {
        finishTransferBatch(true);
        return;
    }
    if (transferWork->paused) {
        setStatus(QCoreApplication::translate("zetty", "传输已暂停 · 剩余 %1 / %2")
                      .arg(transferWork->remaining)
                      .arg(transferWork->total));
    } else if (!transferQueue_.hasCurrent()) {
        startNextTransferTask();
    }
    updateTransferControls();
    emit transferQueueChanged();
}

void SftpPanel::updateTransferQueueSelectionControls()
{
    if (!transferQueueDialog_)
        return;
    const SftpTransferWork *transferWork =
        operation_.workAs<SftpTransferWork>();
    const bool canModify = !(transferWork && transferWork->cancelRequested)
        && !closedByUser_ && !shutdownRequested_;
    transferQueueDialog_->updateSelectionControls(transferQueue_, canModify);
}

void SftpPanel::refreshTransferQueueDialog()
{
    if (!transferQueueDialog_ || !transferQueueDialog_->isVisible())
        return;
    const SftpTransferWork *transferWork =
        operation_.workAs<SftpTransferWork>();
    const bool canModify = !(transferWork && transferWork->cancelRequested)
        && !closedByUser_ && !shutdownRequested_;
    const bool canRetryFailed = !transferQueue_.failed().isEmpty()
        && operation_.isConnected() && !busy_
        && !closedByUser_ && !shutdownRequested_;
    transferQueueDialog_->refresh(
        transferQueue_, canModify, transferWork && transferWork->paused,
        transferWork ? transferWork->remaining : 0, canRetryFailed);
}

void SftpPanel::showTransferQueueDialog()
{
    if (closedByUser_ || shutdownRequested_)
        return;
    if (!transferQueueDialog_) {
        auto *dialog = new SftpTransferQueueDialog(this);
        transferQueueDialog_ = dialog;
        connect(dialog, &SftpTransferQueueDialog::selectionChanged, this,
                [this]() { updateTransferQueueSelectionControls(); });
        connect(dialog, &SftpTransferQueueDialog::moveRequested, this,
                [this](quint64 id, int delta) { movePendingTransfer(id, delta); });
        connect(dialog, &SftpTransferQueueDialog::removeRequested, this,
                [this](quint64 id) { removePendingTransfer(id); });
        connect(dialog, &SftpTransferQueueDialog::retryFailedRequested, this, [this]() {
            if (!transferQueue_.failed().isEmpty())
                retryFailedTransfers(transferQueue_.failed());
        });
        connect(dialog, &SftpTransferQueueDialog::pauseToggleRequested, this, [this]() {
            const SftpTransferWork *transferWork =
                operation_.workAs<SftpTransferWork>();
            setTransferPaused(!(transferWork && transferWork->paused));
        });
        connect(this, &SftpPanel::transferQueueChanged, dialog,
                [this]() { refreshTransferQueueDialog(); });
        updateTransferControls();
    }
    transferQueueDialog_->show();
    transferQueueDialog_->raise();
    transferQueueDialog_->activateWindow();
    refreshTransferQueueDialog();
}


void SftpPanel::uploadFiles()
{
    if (!canOperate())
        return;
    if (searchEngine_.isActive()) {
        ZDialog::information(
            this, QCoreApplication::translate("zetty", "上传"),
            QCoreApplication::translate("zetty", "当前显示为搜索结果，请先点击“返回目录”后再上传，以便检查同名文件。"));
        return;
    }
    QPointer<SftpPanel> guard(this);
    setBusy(true);
    setStatus(QCoreApplication::translate("zetty", "选择要上传的文件…"));
    const QStringList files = QFileDialog::getOpenFileNames(
        this, QCoreApplication::translate("zetty", "选择要上传的文件"), QString(),
        QCoreApplication::translate("zetty", "所有文件 (*)"));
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
    if (searchEngine_.isActive()) {
        ZDialog::information(
            this, QCoreApplication::translate("zetty", "上传目录"),
            QCoreApplication::translate("zetty", "当前显示为搜索结果，请先点击“返回目录”后再上传目录。"));
        return;
    }
    QPointer<SftpPanel> guard(this);
    setBusy(true);
    setStatus(QCoreApplication::translate("zetty", "选择要上传的目录…"));
    const QString directory = QFileDialog::getExistingDirectory(
        this, QCoreApplication::translate("zetty", "选择要上传的目录"), QDir::homePath());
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
    if (searchEngine_.isActive()) {
        ZDialog::information(
            this, QCoreApplication::translate("zetty", "上传目录"),
            QCoreApplication::translate("zetty", "当前显示为搜索结果，请先点击“返回目录”后再上传目录。"));
        return;
    }
    const QFileInfo localInfo(QDir::cleanPath(localDirectory));
    if (!localInfo.exists() || !localInfo.isDir()) {
        showError(QCoreApplication::translate("zetty", "上传目录"),
                  QCoreApplication::translate("zetty", "本地目录不存在或不是目录：\n%1").arg(localDirectory));
        return;
    }
    const QString remoteBase = normalizedRemotePath(remoteDirectory);
    if (remoteBase != currentPath_) {
        showError(QCoreApplication::translate("zetty", "上传目录"),
                  QCoreApplication::translate("zetty", "请先进入目标目录后再上传目录。"));
        return;
    }
    const QString topName = localInfo.fileName();
    if (topName.isEmpty()) {
        showError(QCoreApplication::translate("zetty", "上传目录"),
                  QCoreApplication::translate("zetty", "无法确定要上传的目录名称。"));
        return;
    }
    if (currentDirectoryHasEntry(topName)) {
        ZDialog::information(
            this, QCoreApplication::translate("zetty", "上传目录"),
            QCoreApplication::translate("zetty", "远端目录中已存在同名条目：\n%1").arg(topName));
        return;
    }

    beginUploadScan({localInfo.absoluteFilePath()}, {}, remoteBase, {},
                    QCoreApplication::translate("zetty", "正在上传目录…"));
}

void SftpPanel::beginUploadScan(const QStringList &directories, const QStringList &files,
                                const QString &targetDirectory,
                                const QSet<QString> &overwriteNames,
                                const QString &uploadStatus)
{
    if (operation_.is<SftpDirectoryUploadWork>())
        return;
    SftpDirectoryUploadWork *uploadWork =
        operation_.beginWork(SftpDirectoryUploadWork{});
    if (!uploadWork) {
        if (!operation_.hasActiveWork())
            setBusy(false);
        return;
    }
    uploadWork->localDirectory =
        directories.isEmpty() ? QString() : directories.first();
    uploadWork->remoteDirectory = targetDirectory;
    uploadWork->scanning = true;
    uploadWork->skipped = 0;
    uploadWork->hasDirectories = false;
    uploadWork->requestId = kInvalidSftpRequestId;
    const quint64 generation = ++uploadScanGeneration_;
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    uploadScanCancel_ = cancel;
    if (cancelButton_) {
        cancelButton_->setEnabled(true);
        cancelButton_->show();
    }
    if (progressBar_) {
        progressBar_->setRange(0, 0);
        progressBar_->show();
    }
    setBusy(true);
    setStatus(QCoreApplication::translate("zetty", "正在扫描本地目录…"));
    auto *watcher = new QFutureWatcher<UploadScanResult>(this);
    uploadScanWatcher_ = watcher;
    connect(watcher, &QFutureWatcherBase::finished, watcher, &QObject::deleteLater);
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, generation, targetDirectory, uploadStatus]() {
        QPointer<SftpPanel> self(this);
        SftpDirectoryUploadWork *activeUpload =
            self ? self->operation_.workAs<SftpDirectoryUploadWork>() : nullptr;
        if (!self || generation != self->uploadScanGeneration_ || !activeUpload
            || !activeUpload->scanning) {
            return;
        }
        if (self->uploadScanWatcher_ == watcher)
            self->uploadScanWatcher_ = nullptr;
        activeUpload->scanning = false;
        self->uploadScanCancel_.reset();
        UploadScanResult result = watcher->result();
        const bool closing = self->closedByUser_ || self->shutdownRequested_;
        const bool contextValid = self->operation_.isConnected() && !closing;
        if (result.canceled || !contextValid) {
            if (self->operation_.is<SftpDirectoryUploadWork>())
                self->operation_.finishWork();
            if (self->cancelButton_)
                self->cancelButton_->hide();
            if (self->progressBar_)
                self->progressBar_->hide();
            if (contextValid) {
                self->setBusy(false);
                if (result.canceled)
                    self->setStatus(QCoreApplication::translate("zetty", "目录上传已取消"));
            }
            return;
        }
        if (!result.ok) {
            if (self->operation_.is<SftpDirectoryUploadWork>())
                self->operation_.finishWork();
            if (self->cancelButton_)
                self->cancelButton_->hide();
            if (self->progressBar_)
                self->progressBar_->hide();
            self->setBusy(false);
            self->setStatus(result.errorTitle == QCoreApplication::translate("zetty", "上传")
                                ? QCoreApplication::translate("zetty", "上传失败")
                                : QCoreApplication::translate("zetty", "目录扫描失败"),
                            true);
            self->showError(result.errorTitle.isEmpty() ? QCoreApplication::translate("zetty", "上传目录")
                                                        : result.errorTitle,
                            result.error);
            return;
        }
        if (self->currentPath_ != targetDirectory) {
            if (self->operation_.is<SftpDirectoryUploadWork>())
                self->operation_.finishWork();
            if (self->cancelButton_)
                self->cancelButton_->hide();
            if (self->progressBar_)
                self->progressBar_->hide();
            self->setBusy(false);
            return;
        }
        activeUpload->planner.start(std::move(result.plan));
        activeUpload->hasDirectories = activeUpload->planner.hasDirectories();
        activeUpload->skipped = activeUpload->planner.skippedCount();
        activeUpload->remoteDirectory = targetDirectory;
        if (self->cancelButton_) {
            self->cancelButton_->setEnabled(true);
            self->cancelButton_->show();
        }
        if (self->progressBar_) {
            self->progressBar_->setRange(0, 0);
            self->progressBar_->show();
        }
        self->setBusy(true);
        self->setStatus(uploadStatus);
        self->startUploadDirectoryNext();
    });
    watcher->setFuture(QtConcurrent::run(
        [directories, files, targetDirectory, overwriteNames, cancel]() {
            UploadScanResult result;
            for (const QString &directory : directories) {
                if (cancel->load(std::memory_order_relaxed)) {
                    result.canceled = true;
                    return result;
                }
                const QFileInfo info(directory);
                QString error;
                if (!LocalUploadPlanner::collectDirectory(
                        info.absoluteFilePath(),
                        joinRemotePath(targetDirectory, info.fileName()),
                        &result.plan, &error, cancel.get())) {
                    if (cancel->load(std::memory_order_relaxed))
                        result.canceled = true;
                    result.errorTitle = QCoreApplication::translate("zetty", "上传目录");
                    result.error = error;
                    return result;
                }
            }
            for (const QString &file : files) {
                if (cancel->load(std::memory_order_relaxed)) {
                    result.canceled = true;
                    return result;
                }
                if (result.plan.files.size() >= LocalUploadPlanner::kMaxFiles) {
                    result.errorTitle = QCoreApplication::translate("zetty", "上传");
                    result.error = QCoreApplication::translate("zetty", "所选文件数量超过上限（%1）")
                                       .arg(LocalUploadPlanner::kMaxFiles);
                    return result;
                }
                const QFileInfo info(file);
                LocalUploadPlanner::FileItem upload;
                upload.localPath = info.absoluteFilePath();
                upload.remotePath = joinRemotePath(targetDirectory, info.fileName());
                upload.allowOverwrite = overwriteNames.contains(info.fileName());
                result.plan.files.append(upload);
            }
            result.ok = true;
            return result;
        }));
}

void SftpPanel::cancelUploadScan()
{
    ++uploadScanGeneration_;
    if (uploadScanCancel_)
        uploadScanCancel_->store(true, std::memory_order_relaxed);
    uploadScanCancel_.reset();
    if (SftpDirectoryUploadWork *uploadWork =
            operation_.workAs<SftpDirectoryUploadWork>();
        uploadWork && uploadWork->scanning) {
        uploadWork->scanning = false;
        uploadWork->planner.clear();
        operation_.finishWork();
    }
    if (uploadScanWatcher_) {
        uploadScanWatcher_->disconnect(this);
        uploadScanWatcher_->deleteLater();
        uploadScanWatcher_ = nullptr;
    }
}

void SftpPanel::startUploadDirectoryNext()
{
    SftpDirectoryUploadWork *uploadWork =
        operation_.workAs<SftpDirectoryUploadWork>();
    if (!uploadWork || !uploadWork->planner.isActive())
        return;
    if (!uploadWork->planner.hasPendingDirectories()) {
        if (uploadWork->planner.files().isEmpty()) {
            const bool hasDirectories = uploadWork->planner.hasDirectories();
            const int skipped = uploadWork->planner.skippedCount();
            clearUploadDirectoryState();
            progressBar_->hide();
            cancelButton_->hide();
            QString status = hasDirectories ? QCoreApplication::translate("zetty", "目录上传完成")
                                            : QCoreApplication::translate("zetty", "上传完成");
            if (skipped > 0) {
                status +=
                    QCoreApplication::translate("zetty", "（跳过 %1 个符号链接或特殊文件）").arg(skipped);
            }
            setStatus(status);
            setBusy(false);
            navigate(currentPath_);
            return;
        }
        startUploadDirectoryFiles();
        return;
    }
    const QString remoteDirectory = uploadWork->planner.takeNextDirectory();
    setStatus(QCoreApplication::translate("zetty", "正在创建目录 %1")
                  .arg(QFileInfo(remoteDirectory).fileName()));
    uploadWork->requestId = client_->createDirectory(remoteDirectory);
}

void SftpPanel::startUploadDirectoryFiles()
{
    SftpDirectoryUploadWork *uploadWork =
        operation_.workAs<SftpDirectoryUploadWork>();
    if (!uploadWork || !uploadWork->planner.isActive())
        return;
    const bool hasDirectories = uploadWork->planner.hasDirectories();
    const QVector<LocalUploadPlanner::FileItem> files =
        uploadWork->planner.files();
    const int skipped = uploadWork->planner.skippedCount();
    uploadWork->planner.clear();
    uploadWork->hasDirectories = hasDirectories;
    uploadWork->skipped = skipped;
    uploadWork->scanning = false;
    uploadWork->requestId = kInvalidSftpRequestId;
    QVector<TransferTask> tasks;
    tasks.reserve(files.size());
    for (const LocalUploadPlanner::FileItem &file : files) {
        TransferTask task;
        task.upload = true;
        task.localPath = file.localPath;
        task.remotePath = file.remotePath;
        task.allowOverwrite = file.allowOverwrite;
        tasks.append(task);
    }
    submitTransferBatch(tasks,
                        hasDirectories ? QCoreApplication::translate("zetty", "正在上传目录…")
                                       : QCoreApplication::translate("zetty", "正在上传…"),
                        true);
}

void SftpPanel::clearUploadDirectoryState()
{
    if (SftpDirectoryUploadWork *uploadWork =
            operation_.workAs<SftpDirectoryUploadWork>()) {
        uploadWork->planner.clear();
        uploadWork->scanning = false;
        operation_.finishWork();
    }
}

void SftpPanel::startLocalFileUploads(const QStringList &files)
{
    if (!canOperate() || searchEngine_.isActive() || files.isEmpty())
        return;
    QPointer<SftpPanel> guard(this);
    const QString directory = currentPath_;
    setBusy(true);
    setStatus(QCoreApplication::translate("zetty", "准备上传…"));
    bool keepBusy = false;
    const auto resetBusy = qScopeGuard([guard, &keepBusy]() {
        if (keepBusy || !guard || !guard->operation_.isConnected())
            return;
        if (guard->operation_.hasActiveWork()
            || guard->searchEngine_.isActive()
            || guard->searchEngine_.isRunning()
            || guard->transferQueue_.hasCurrent()) {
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
            this, QCoreApplication::translate("zetty", "上传"),
            QCoreApplication::translate("zetty", "所选文件包含同名文件，无法上传到同一目录：\n%1")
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
            this, QCoreApplication::translate("zetty", "上传"),
            QCoreApplication::translate("zetty", "远端目录中存在同名目录，无法用文件覆盖：\n%1")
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
            this, QCoreApplication::translate("zetty", "上传"),
            QCoreApplication::translate("zetty", "远端目录中已存在以下文件：\n%1\n\n继续将覆盖这些文件，上传完成前原文件不会被修改。")
                .arg(limitedNameList(conflicts)),
            QCoreApplication::translate("zetty", "覆盖"))) {
        return;
    }
    if (!guard || !guard->operation_.isConnected()
        || guard->closedByUser_ || guard->shutdownRequested_
        || guard->searchEngine_.isActive()
        || guard->searchEngine_.isRunning()
        || guard->operation_.hasActiveWork()
        || guard->currentPath_ != directory || guard->transferQueue_.hasCurrent()) {
        return;
    }
    QSet<QString> overwriteNames;
    for (const QString &name : conflicts)
        overwriteNames.insert(name);

    if (files.size() > LocalUploadPlanner::kMaxFiles) {
        showError(QCoreApplication::translate("zetty", "上传"),
                  QCoreApplication::translate("zetty", "所选文件数量超过上限（%1）")
                      .arg(LocalUploadPlanner::kMaxFiles));
        return;
    }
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
    submitTransferBatch(tasks, QCoreApplication::translate("zetty", "正在上传…"), true);
    keepBusy = true;
}

void SftpPanel::startLocalUploads(const QStringList &files,
                                  const QStringList &directories)
{
    if (!canOperate() || searchEngine_.isActive() || (files.isEmpty() && directories.isEmpty()))
        return;
    if (directories.isEmpty()) {
        startLocalFileUploads(files);
        return;
    }
    QPointer<SftpPanel> guard(this);
    const QString targetDirectory = currentPath_;
    setBusy(true);
    setStatus(QCoreApplication::translate("zetty", "准备上传…"));
    bool keepBusy = false;
    const auto resetBusy = qScopeGuard([guard, &keepBusy]() {
        if (keepBusy || !guard || !guard->operation_.isConnected())
            return;
        if (guard->operation_.hasActiveWork()
            || guard->searchEngine_.isActive()
            || guard->searchEngine_.isRunning()
            || guard->transferQueue_.hasCurrent()) {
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
            this, QCoreApplication::translate("zetty", "上传"),
            QCoreApplication::translate("zetty", "所选条目包含同名文件或目录，无法上传到同一目录：\n%1")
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
            this, QCoreApplication::translate("zetty", "上传"),
            QCoreApplication::translate("zetty", "远端目录中已存在同名条目，无法上传目录：\n%1")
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
            this, QCoreApplication::translate("zetty", "上传"),
            QCoreApplication::translate("zetty", "远端目录中存在同名目录，无法用文件覆盖：\n%1")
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
            this, QCoreApplication::translate("zetty", "上传"),
            QCoreApplication::translate("zetty", "远端目录中已存在以下文件：\n%1\n\n继续将覆盖这些文件，上传完成前原文件不会被修改。")
                .arg(limitedNameList(conflicts)),
            QCoreApplication::translate("zetty", "覆盖"))) {
        return;
    }
    if (!guard || !guard->operation_.isConnected()
        || guard->closedByUser_ || guard->shutdownRequested_
        || guard->searchEngine_.isActive()
        || guard->searchEngine_.isRunning()
        || guard->operation_.hasActiveWork()
        || guard->currentPath_ != targetDirectory
        || guard->transferQueue_.hasCurrent()) {
        return;
    }

    QSet<QString> overwriteNames;
    for (const QString &name : conflicts)
        overwriteNames.insert(name);

    keepBusy = true;
    beginUploadScan(directories, files, targetDirectory, overwriteNames,
                    QCoreApplication::translate("zetty", "正在上传…"));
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
    if (operation_.isClosed()) {
        const int items = files.size() + directories.size();
        setStatus(QCoreApplication::translate("zetty", "SFTP 连接已断开"), true);
        showError(QCoreApplication::translate("zetty", "上传失败"),
                  QCoreApplication::translate("zetty", "SFTP 连接已断开，无法上传 %1 项。\n"
                                 "请先重新连接当前会话。")
                      .arg(items));
        return;
    }
    if (!pendingUploads_.empty()
        && pendingUploads_.back().directory == requestedDirectory) {
        pendingUploads_.back().files.append(files);
        pendingUploads_.back().directories.append(directories);
    } else {
        PendingUpload pending;
        pending.files = files;
        pending.directories = directories;
        pending.directory = requestedDirectory;
        pendingUploads_.push_back(std::move(pending));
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
    for (auto it = pendingUploads_.begin(); it != pendingUploads_.end();) {
        const PendingUpload &pending = *it;
        if (pendingUploadTarget(pending) == normalizedTarget) {
            if (batches)
                ++*batches;
            if (items)
                *items += pending.files.size() + pending.directories.size();
            it = pendingUploads_.erase(it);
        } else {
            ++it;
        }
    }
}

void SftpPanel::maybeStartPendingUpload()
{
    if (pendingUploads_.empty() || closedByUser_ || shutdownRequested_
        || searchEngine_.isRunning()) {
        return;
    }
    if (!operation_.isConnected()) {
        if (!operation_.isClosed()) {
            setStatus(QCoreApplication::translate("zetty", "等待 SFTP 连接后上传 %1 项…")
                          .arg(pendingUploadItemCount()));
        }
        return;
    }
    if (busy_)
        return;
    const bool hadSearch = searchEngine_.isActive();
    if (hadSearch)
        resetSearchState();
    const PendingUpload &pending = pendingUploads_.front();
    const QString target = pendingUploadTarget(pending);
    if (target.isEmpty()) {
        const PendingUpload failed = std::move(pendingUploads_.front());
        pendingUploads_.pop_front();
        Q_UNUSED(failed)
        setStatus(QCoreApplication::translate("zetty", "上传目标不可用"), true);
        QPointer<SftpPanel> guard(this);
        showError(QCoreApplication::translate("zetty", "上传失败"),
                  QCoreApplication::translate("zetty", "无法确定上传目标目录，上传已取消。"));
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
            setStatus(QCoreApplication::translate("zetty", "正在打开上传目标目录…"));
        return;
    }
    const PendingUpload request = std::move(pendingUploads_.front());
    pendingUploads_.pop_front();
    startLocalUploads(request.files, request.directories);
}


void SftpPanel::downloadItems(QList<EntrySelection> entries)
{
    if (!canOperate())
        return;
    for (const EntrySelection &entry : entries) {
        if (!validLocalFileName(entry.name)) {
            showError(QCoreApplication::translate("zetty", "下载"), QCoreApplication::translate("zetty", "本地文件名无效：%1").arg(entry.name));
            return;
        }
    }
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
        ZDialog::information(this, QCoreApplication::translate("zetty", "下载"),
                             QCoreApplication::translate("zetty", "暂不支持混合或批量下载目录，仅支持单独选择一个目录或文件。"));
    }
    if (!guard || !canOperate() || entries.isEmpty())
        return;

    const bool singleFile = entries.size() == 1;
    const QString destination = singleFile
        ? QFileDialog::getSaveFileName(this, QCoreApplication::translate("zetty", "保存文件"),
                                       QDir::home().filePath(entries.first().name),
                                       QString(), nullptr, QFileDialog::DontConfirmOverwrite)
        : QFileDialog::getExistingDirectory(this, QCoreApplication::translate("zetty", "选择下载目录"), QDir::homePath());
    if (!guard || !canOperate() || destination.isEmpty())
        return;
    bool singleOverwrite = false;
    QSet<QString> batchOverwriteNames;

    if (singleFile) {
        if (QFileInfo(destination).isDir()) {
            ZDialog::information(this, QCoreApplication::translate("zetty", "下载"),
                                 QCoreApplication::translate("zetty", "目标位置是一个目录，请选择文件名。"));
            return;
        }
        if (QFileInfo(destination).exists()) {
            QPointer<SftpPanel> confirmGuard(this);
            if (!ZDialog::confirm(
                    this, QCoreApplication::translate("zetty", "下载"),
                    QCoreApplication::translate("zetty", "目标文件已存在：\n%1\n\n继续将覆盖该文件，下载完成前原文件不会被修改。")
                        .arg(destination),
                    QCoreApplication::translate("zetty", "覆盖"))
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
                this, QCoreApplication::translate("zetty", "下载"),
                QCoreApplication::translate("zetty", "所选文件包含同名文件，无法批量下载到同一目录：\n%1\n\n"
                               "请分批下载，或分别选择保存位置。")
                    .arg(limitedNameList(duplicateNames)));
            return;
        }
        if (!directoryNames.isEmpty()) {
            ZDialog::information(
                this, QCoreApplication::translate("zetty", "下载"),
                QCoreApplication::translate("zetty", "目标目录中存在同名目录，无法写入文件：\n%1")
                    .arg(limitedNameList(directoryNames)));
            return;
        }
        if (!existingNames.isEmpty()) {
            QPointer<SftpPanel> confirmGuard(this);
            if (!ZDialog::confirm(
                    this, QCoreApplication::translate("zetty", "下载"),
                    QCoreApplication::translate("zetty", "目标目录中已存在以下文件：\n%1\n\n继续将覆盖这些文件，下载完成前原文件不会被修改。")
                        .arg(limitedNameList(existingNames)),
                    QCoreApplication::translate("zetty", "覆盖"))
                || !confirmGuard || !canOperate()) {
                return;
            }
        }
        for (const QString &name : existingNames)
            batchOverwriteNames.insert(name);
    }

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
    submitTransferBatch(tasks, QCoreApplication::translate("zetty", "正在下载…"), true);
}

void SftpPanel::downloadDirectory(const EntrySelection &entry)
{
    if (!canOperate() || !entry.directory)
        return;
    if (searchEngine_.isActive()) {
        ZDialog::information(
            this, QCoreApplication::translate("zetty", "下载目录"),
            QCoreApplication::translate("zetty", "当前显示为搜索结果，请先点击“返回目录”后再下载目录。"));
        return;
    }
    if (!validLocalFileName(entry.name)) {
        showError(QCoreApplication::translate("zetty", "下载目录"), QCoreApplication::translate("zetty", "本地目录名无效：%1").arg(entry.name));
        return;
    }
    QPointer<SftpPanel> guard(this);
    const QString parent = QFileDialog::getExistingDirectory(
        this, QCoreApplication::translate("zetty", "选择下载目录"), QDir::homePath());
    if (!guard || !canOperate() || parent.isEmpty())
        return;
    const QString target = QDir(parent).filePath(entry.name);
    if (QFileInfo::exists(target)) {
        ZDialog::information(
            this, QCoreApplication::translate("zetty", "下载目录"),
            QCoreApplication::translate("zetty", "本地目标已存在：\n%1\n\n请选择其他位置或先移除现有条目。")
                .arg(target));
        return;
    }
    downloadDirectoryTo(entry.remotePath, target);
}

void SftpPanel::downloadDirectoryTo(const QString &remotePath, const QString &localPath)
{
    if (!canOperate() || remotePath.isEmpty() || localPath.isEmpty())
        return;
    if (searchEngine_.isActive()) {
        showError(QCoreApplication::translate("zetty", "下载目录"),
                  QCoreApplication::translate("zetty", "当前显示为搜索结果，请先返回目录后再下载目录。"));
        return;
    }
    const QString target = QDir::cleanPath(localPath);
    const QFileInfo targetInfo(target);
    if (targetInfo.exists()) {
        showError(QCoreApplication::translate("zetty", "下载目录"),
                  QCoreApplication::translate("zetty", "本地目标已存在：\n%1").arg(target));
        return;
    }
    if (!targetInfo.dir().exists()) {
        showError(QCoreApplication::translate("zetty", "下载目录"),
                  QCoreApplication::translate("zetty", "本地目标目录不存在：\n%1").arg(targetInfo.dir().path()));
        return;
    }
    SftpDirectoryDownloadWork *downloadWork = operation_.beginWork(
        SftpDirectoryDownloadWork{normalizedRemotePath(remotePath), target});
    if (!downloadWork)
        return;
    downloadWork->scan.start(remotePath, target);
    cancelButton_->setEnabled(true);
    cancelButton_->show();
    progressBar_->setRange(0, 0);
    progressBar_->show();
    setBusy(true);
    setStatus(QCoreApplication::translate("zetty", "正在扫描目录…"));
    requestNextDirectoryDownload();
}

void SftpPanel::requestNextDirectoryDownload()
{
    SftpDirectoryDownloadWork *downloadWork =
        operation_.workAs<SftpDirectoryDownloadWork>();
    if (!downloadWork || !downloadWork->scan.isActive())
        return;
    if (!downloadWork->scan.hasPendingDirectories()) {
        finishDirectoryDownloadScan();
        return;
    }
    const SftpDirectoryDownloadScan::DirectoryItem directory =
        downloadWork->scan.takeNextDirectory();
    setStatus(QCoreApplication::translate("zetty", "正在扫描目录… 已发现 %1 个文件")
                  .arg(downloadWork->scan.files().size()));
    downloadWork->requestId =
        client_->listDirectory(directory.remotePath, false);
}

void SftpPanel::handleDirectoryDownloadListing(
    const QString &path, const QVector<SftpEntry> &entries, const QString &error)
{
    SftpDirectoryDownloadWork *downloadWork =
        operation_.workAs<SftpDirectoryDownloadWork>();
    if (!downloadWork || !downloadWork->scan.isActive())
        return;
    if (downloadWork->scan.isCancelRequested()) {
        clearDirectoryDownloadScan();
        progressBar_->hide();
        cancelButton_->hide();
        setBusy(false);
        setStatus(QCoreApplication::translate("zetty", "目录下载已取消"));
        return;
    }
    if (!error.isEmpty()) {
        abortDirectoryDownload(error);
        return;
    }
    if (downloadWork->scan.processListing(path, entries)
        == SftpDirectoryDownloadScan::ListingStatus::LimitExceeded) {
        abortDirectoryDownload(
            QCoreApplication::translate("zetty", "目录条目数量超过上限（%1）")
                .arg(SftpDirectoryDownloadScan::kMaxEntries));
        return;
    }
    requestNextDirectoryDownload();
}

void SftpPanel::finishDirectoryDownloadScan()
{
    SftpDirectoryDownloadWork *downloadWork =
        operation_.workAs<SftpDirectoryDownloadWork>();
    if (!downloadWork || !downloadWork->scan.isActive())
        return;
    for (const QString &directory : downloadWork->scan.localDirectories()) {
        if (!QDir().mkpath(directory)) {
            abortDirectoryDownload(
                QCoreApplication::translate("zetty", "无法创建本地目录：%1").arg(directory));
            return;
        }
    }
    const QVector<SftpDirectoryDownloadScan::FileItem> files =
        downloadWork->scan.files();
    const int skipped = downloadWork->scan.skippedCount();
    downloadWork->scan.clear();
    downloadWork->requestId = kInvalidSftpRequestId;
    downloadWork->skipped = skipped;
    if (files.isEmpty()) {
        operation_.finishWork();
        progressBar_->hide();
        cancelButton_->hide();
        QString status = QCoreApplication::translate("zetty", "目录下载完成");
        if (skipped > 0) {
            status += QCoreApplication::translate("zetty", "（跳过 %1 个符号链接或特殊文件）").arg(skipped);
        }
        setStatus(status);
        setBusy(false);
        return;
    }
    QVector<TransferTask> tasks;
    tasks.reserve(files.size());
    for (const SftpDirectoryDownloadScan::FileItem &file : files) {
        TransferTask task;
        task.upload = false;
        task.localPath = file.localPath;
        task.remotePath = file.remotePath;
        task.totalSize = file.size;
        tasks.append(task);
    }
    submitTransferBatch(tasks, QCoreApplication::translate("zetty", "正在下载目录…"), true);
}

void SftpPanel::abortDirectoryDownload(const QString &error)
{
    SftpDirectoryDownloadWork *downloadWork =
        operation_.workAs<SftpDirectoryDownloadWork>();
    if (!downloadWork || !downloadWork->scan.isActive())
        return;
    clearDirectoryDownloadScan();
    progressBar_->hide();
    cancelButton_->hide();
    setBusy(false);
    setStatus(QCoreApplication::translate("zetty", "目录下载失败"), true);
    showError(QCoreApplication::translate("zetty", "下载目录"), error);
}

void SftpPanel::clearDirectoryDownloadScan()
{
    if (SftpDirectoryDownloadWork *downloadWork =
            operation_.workAs<SftpDirectoryDownloadWork>()) {
        downloadWork->scan.clear();
        downloadWork->requestId = kInvalidSftpRequestId;
        operation_.finishWork();
    }
}

} // namespace zetty
