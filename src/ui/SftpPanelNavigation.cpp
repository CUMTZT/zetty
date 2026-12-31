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

using namespace sftp_panel;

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
                      ? QCoreApplication::translate("zetty", "连接失败，上传已取消")
                      : QCoreApplication::translate("zetty", "连接失败"),
                  true);
        QString message = error;
        if (pendingItems > 0) {
            const QString note =
                QCoreApplication::translate("zetty", "等待中的 %1 项上传已取消。").arg(pendingItems);
            message = message.isEmpty() ? note : message + QStringLiteral("\n\n") + note;
        }
        if (!message.isEmpty())
            showError(QCoreApplication::translate("zetty", "SFTP 连接失败"), message);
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
    setStatus(QCoreApplication::translate("zetty", "读取目录…"));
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
        setStatus(QCoreApplication::translate("zetty", "正在解析符号链接…"));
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
        QCoreApplication::translate("zetty", "加载更多（剩余 %1 项）").arg(remaining));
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
    if (interactivePlan_
        && (spec.profile.proxy.isEnabled() || spec_.profile.id != spec.profile.id || spec_.profile.extraArgs != spec.profile.extraArgs
            || spec_.controlPath != spec.controlPath || spec_.knownHostsPath != spec.knownHostsPath))
        return false;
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
    client_->updateLaunchSpec(clientSpec());
    if (!retryClosed)
        return;
    operation_.setConnectionState(SftpConnectionState::Reconnecting);
    setBusy(true);
    setStatus(QCoreApplication::translate("zetty", "正在重新连接 SFTP…"));
    QString error;
    if (!client_->reconnect(&error)) {
        operation_.setConnectionState(SftpConnectionState::Closed);
        qCWarning(lcSftp) << "SFTP reconnect failed after launch-spec update:"
                          << error;
        setStatus(QCoreApplication::translate("zetty", "重新连接 SFTP 失败"), true);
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
        client_->updateLaunchSpec(clientSpec());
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
    setStatus(QCoreApplication::translate("zetty", "SFTP 连接已断开，正在自动重连…"), true);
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
        setStatus(QCoreApplication::translate("zetty", "正在连接 SFTP（第 %1/%2 次，%3 秒后）…")
                      .arg(attempt)
                      .arg(maxAttempts)
                      .arg(delaySeconds));
    } else {
        setStatus(QCoreApplication::translate("zetty", "SFTP 连接已断开 · 自动重连中（第 %1/%2 次，%3 秒后）")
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
        setStatus(QCoreApplication::translate("zetty", "SFTP 连接已恢复，继续当前操作…"));
        startNextTransferTask();
        return;
    }
    setBusy(false);
    if (!searchEngine_.isActive() && !currentPath_.isEmpty()) {
        pendingNavigationStatus_ = QCoreApplication::translate("zetty", "SFTP 连接已恢复");
        navigate(currentPath_);
    } else {
        setStatus(QCoreApplication::translate("zetty", "SFTP 连接已恢复"));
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
    setStatus(QCoreApplication::translate("zetty", "正在重新连接 SFTP…"));
    QString error;
    if (!client_->reconnect(&error)) {
        operation_.setConnectionState(SftpConnectionState::Closed);
        qCWarning(lcSftp) << "Manual SFTP reconnect failed:" << error;
        setStatus(QCoreApplication::translate("zetty", "重新连接 SFTP 失败"), true);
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


} // namespace zetty
