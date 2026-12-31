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
    QMenu *sortMenu = menu->addMenu(QCoreApplication::translate("zetty", "排序"));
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
    addField(QCoreApplication::translate("zetty", "名称"), SortColumn::Name);
    addField(QCoreApplication::translate("zetty", "大小"), SortColumn::Size);
    addField(QCoreApplication::translate("zetty", "修改时间"), SortColumn::Modified);

    sortMenu->addSeparator();
    QAction *directoriesFirst = sortMenu->addAction(QCoreApplication::translate("zetty", "目录优先"));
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
    addOrder(QCoreApplication::translate("zetty", "升序"), true);
    addOrder(QCoreApplication::translate("zetty", "降序"), false);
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
    if (!busy_ && !pendingUploads_.empty()) {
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
        this, QCoreApplication::translate("zetty", "关闭 SFTP"),
        QCoreApplication::translate("zetty", "仍有 %1 个文件的本地修改尚未上传完成。\n"
                       "关闭侧栏后将停止自动上传并清理临时文件。\n\n继续关闭？")
            .arg(editManager_->pendingEditCount()),
        QCoreApplication::translate("zetty", "继续关闭"));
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
                              ? QCoreApplication::translate("zetty", "搜索结果过多（%1 项），请缩小搜索条件后再全选")
                                    .arg(total)
                              : QCoreApplication::translate("zetty", "目录条目过多（%1 项），请先筛选后再全选")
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

} // namespace zetty
