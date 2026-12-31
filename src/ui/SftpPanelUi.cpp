#include "ui/SftpPanel.h"
#include "ui/SftpPanelInternal.h"

#include "core/SftpEntryModel.h"
#include "core/SftpPathUtils.h"
#include "ui/IconButton.h"
#include "ui/IconPainter.h"
#include "ui/SftpEditManager.h"
#include "ui/SftpEntryViewProxy.h"
#include "ui/Theme.h"

#include <QAction>
#include <QApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QProgressBar>
#include <QPushButton>
#include <QShortcut>
#include <QTimer>
#include <QTreeView>
#include <QVBoxLayout>

#include <utility>

namespace zetty {

using namespace sftp_panel;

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
    refreshButton_->setToolTip(QCoreApplication::translate("zetty", "刷新 (F5)"));
    refreshButton_->setAccessibleName(QCoreApplication::translate("zetty", "刷新"));
    headerLayout->addWidget(refreshButton_);

    filterButton_ = new IconButton(IconType::Filter, IconButton::Variant::Normal,
                                   buttonSize, header_);
    filterButton_->setToolTip(QCoreApplication::translate("zetty", "筛选"));
    filterButton_->setAccessibleName(QCoreApplication::translate("zetty", "筛选"));
    filterButton_->setCheckable(true);
    headerLayout->addWidget(filterButton_);

    searchButton_ = new IconButton(IconType::Search, IconButton::Variant::Normal,
                                   buttonSize, header_);
    searchButton_->setToolTip(QCoreApplication::translate("zetty", "高级搜索（正则/通配符和子目录）"));
    searchButton_->setAccessibleName(QCoreApplication::translate("zetty", "高级搜索"));
    headerLayout->addWidget(searchButton_);

    newDirButton_ = new IconButton(IconType::Plus, IconButton::Variant::Normal,
                                   buttonSize, header_);
    newDirButton_->setToolTip(QCoreApplication::translate("zetty", "新建目录"));
    newDirButton_->setAccessibleName(QCoreApplication::translate("zetty", "新建目录"));
    headerLayout->addWidget(newDirButton_);

    newFileButton_ = new IconButton(IconType::File, IconButton::Variant::Normal,
                                    buttonSize, header_);
    newFileButton_->setToolTip(QCoreApplication::translate("zetty", "新建文件"));
    newFileButton_->setAccessibleName(QCoreApplication::translate("zetty", "新建文件"));
    headerLayout->addWidget(newFileButton_);

    uploadButton_ = new IconButton(IconType::Upload, IconButton::Variant::Normal,
                                   buttonSize, header_);
    uploadButton_->setToolTip(QCoreApplication::translate("zetty", "上传文件"));
    uploadButton_->setAccessibleName(QCoreApplication::translate("zetty", "上传文件"));
    headerLayout->addWidget(uploadButton_);

    uploadDirButton_ = new IconButton(IconType::UploadFolder, IconButton::Variant::Normal,
                                      buttonSize, header_);
    uploadDirButton_->setObjectName(QStringLiteral("sftpUploadDirButton"));
    uploadDirButton_->setToolTip(QCoreApplication::translate("zetty", "上传目录"));
    uploadDirButton_->setAccessibleName(QCoreApplication::translate("zetty", "上传目录"));
    headerLayout->addWidget(uploadDirButton_);

    downloadButton_ = new IconButton(IconType::Download, IconButton::Variant::Normal,
                                     buttonSize, header_);
    downloadButton_->setToolTip(QCoreApplication::translate("zetty", "下载所选文件或目录"));
    downloadButton_->setAccessibleName(QCoreApplication::translate("zetty", "下载所选文件或目录"));
    headerLayout->addWidget(downloadButton_);

    closeButton_ = new IconButton(IconType::Close, IconButton::Variant::Normal,
                                  buttonSize, header_);
    closeButton_->setToolTip(QCoreApplication::translate("zetty", "关闭 SFTP"));
    closeButton_->setAccessibleName(QCoreApplication::translate("zetty", "关闭 SFTP"));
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
    backButton_->setAccessibleName(QCoreApplication::translate("zetty", "后退"));
    backButton_->setToolTip(QCoreApplication::translate("zetty", "后退 (Alt+←)"));
    backButton_->setEnabled(false);
    connect(backButton_, &QAbstractButton::clicked, this,
            [this]() { navigateHistory(-1); });
    crumbLayout_->addWidget(backButton_);
    forwardButton_ = new IconButton(IconType::ChevronRight, IconButton::Variant::Normal,
                                    QSize(24, 24), crumbBar_);
    forwardButton_->setFocusPolicy(Qt::NoFocus);
    forwardButton_->setCursor(Qt::PointingHandCursor);
    forwardButton_->setAccessibleName(QCoreApplication::translate("zetty", "前进"));
    forwardButton_->setToolTip(QCoreApplication::translate("zetty", "前进 (Alt+→)"));
    forwardButton_->setEnabled(false);
    connect(forwardButton_, &QAbstractButton::clicked, this,
            [this]() { navigateHistory(1); });
    crumbLayout_->addWidget(forwardButton_);
    openTerminalButton_ = new IconButton(IconType::Terminal, IconButton::Variant::Normal,
                                         QSize(24, 24), crumbBar_);
    openTerminalButton_->setObjectName(QStringLiteral("sftpOpenTerminalButton"));
    openTerminalButton_->setFocusPolicy(Qt::NoFocus);
    openTerminalButton_->setCursor(Qt::PointingHandCursor);
    openTerminalButton_->setAccessibleName(QCoreApplication::translate("zetty", "在当前终端切换目录"));
    openTerminalButton_->setToolTip(
        QCoreApplication::translate("zetty", "在当前终端切换目录（当前终端不可用或处于全屏程序时将在新标签页打开）"));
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
    bookmarkButton_->setAccessibleName(QCoreApplication::translate("zetty", "常用目录书签"));
    bookmarkButton_->setToolTip(QCoreApplication::translate("zetty", "常用目录书签"));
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
    pathEditPrompt_ = new QLabel(QCoreApplication::translate("zetty", "路径"), pathEditBar_);
    pathEditPrompt_->setObjectName(QStringLiteral("sftpPathPrompt"));
    pathEditPrompt_->setProperty("role", QStringLiteral("hint"));
    pathEditLayout->addWidget(pathEditPrompt_);
    pathEdit_ = new QLineEdit(pathEditBar_);
    pathEdit_->setObjectName(QStringLiteral("sftpPathEdit"));
    pathEdit_->setClearButtonEnabled(false);
    pathEdit_->setPlaceholderText(QCoreApplication::translate("zetty", "输入远程路径，回车跳转，Esc 取消"));
    pathEdit_->installEventFilter(this);
    pathEditPrompt_->setBuddy(pathEdit_);
    pathClearAction_ = pathEdit_->addAction(
        makeIcon(IconType::Close, theme().textSecondary, 14),
        QLineEdit::TrailingPosition);
    pathClearAction_->setToolTip(QCoreApplication::translate("zetty", "清空路径"));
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
    filterEdit_->setPlaceholderText(QCoreApplication::translate("zetty", "按文件名筛选"));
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
    searchReturnButton_ = new QPushButton(QCoreApplication::translate("zetty", "返回目录"), searchSummaryBar_);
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
    loadMoreButton_ = new QPushButton(QCoreApplication::translate("zetty", "加载更多"), footer);
    loadMoreButton_->setObjectName(QStringLiteral("sftpLoadMoreButton"));
    loadMoreButton_->setProperty("role", "small");
    loadMoreButton_->setFixedHeight(24);
    loadMoreButton_->setFocusPolicy(Qt::NoFocus);
    loadMoreButton_->setCursor(Qt::PointingHandCursor);
    loadMoreButton_->setAccessibleName(QCoreApplication::translate("zetty", "加载更多目录条目"));
    loadMoreButton_->hide();
    footerLayout->addWidget(loadMoreButton_);
    reconnectButton_ = new QPushButton(QCoreApplication::translate("zetty", "重新连接"), footer);
    reconnectButton_->setObjectName(QStringLiteral("sftpReconnectButton"));
    reconnectButton_->setProperty("role", "small");
    reconnectButton_->setFixedHeight(24);
    reconnectButton_->setFocusPolicy(Qt::NoFocus);
    reconnectButton_->setCursor(Qt::PointingHandCursor);
    reconnectButton_->setAccessibleName(QCoreApplication::translate("zetty", "重新连接 SFTP"));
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
    queueButton_ = new QPushButton(QCoreApplication::translate("zetty", "队列"), footer);
    queueButton_->setObjectName(QStringLiteral("sftpQueueButton"));
    queueButton_->setProperty("role", "small");
    queueButton_->setFixedHeight(24);
    queueButton_->setFocusPolicy(Qt::NoFocus);
    queueButton_->setCursor(Qt::PointingHandCursor);
    queueButton_->setAccessibleName(QCoreApplication::translate("zetty", "打开传输队列"));
    queueButton_->hide();
    footerLayout->addWidget(queueButton_);
    pauseButton_ = new QPushButton(QCoreApplication::translate("zetty", "暂停"), footer);
    pauseButton_->setObjectName(QStringLiteral("sftpPauseButton"));
    pauseButton_->setProperty("role", "small");
    pauseButton_->setFixedHeight(24);
    pauseButton_->setFocusPolicy(Qt::NoFocus);
    pauseButton_->setCursor(Qt::PointingHandCursor);
    pauseButton_->setToolTip(QCoreApplication::translate("zetty", "当前文件完成后暂停队列"));
    pauseButton_->setAccessibleName(QCoreApplication::translate("zetty", "暂停传输队列"));
    pauseButton_->hide();
    footerLayout->addWidget(pauseButton_);
    progressBar_ = new QProgressBar(footer);
    progressBar_->setObjectName(QStringLiteral("sftpProgress"));
    progressBar_->setTextVisible(false);
    progressBar_->setFixedWidth(100);
    progressBar_->setFixedHeight(4);
    progressBar_->hide();
    footerLayout->addWidget(progressBar_);
    cancelButton_ = new QPushButton(QCoreApplication::translate("zetty", "取消"), footer);
    cancelButton_->setObjectName(QStringLiteral("sftpCancelButton"));
    cancelButton_->setProperty("role", "small");
    cancelButton_->setFixedHeight(24);
    cancelButton_->setFocusPolicy(Qt::NoFocus);
    cancelButton_->setCursor(Qt::PointingHandCursor);
    cancelButton_->setToolTip(QCoreApplication::translate("zetty", "取消当前传输"));
    cancelButton_->setAccessibleName(QCoreApplication::translate("zetty", "取消当前传输"));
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
                    ? QCoreApplication::translate("zetty", "下载所选 (%1)").arg(selectedEntries.size())
                    : (entry.directory ? QCoreApplication::translate("zetty", "下载目录…") : QCoreApplication::translate("zetty", "下载")));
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
                    QCoreApplication::translate("zetty", "编辑"));
                connect(edit, &QAction::triggered, this, [this, entry]() {
                    editManager_->editFile(entry.remotePath,
                                           static_cast<quint64>(qMax<qint64>(0, entry.size)),
                                           entry.mtime);
                });
            }
            if (!searchEngine_.isActive() && !multipleSelected) {
                QAction *rename = menu->addAction(makeIcon(IconType::Edit, t.textSecondary, 16),
                                                 QCoreApplication::translate("zetty", "重命名"));
                connect(rename, &QAction::triggered, this, [this, entry]() {
                    QTimer::singleShot(0, this, [this, entry]() {
                        renameItem(entry);
                    });
                });
                QAction *move = menu->addAction(makeIcon(IconType::Folder, t.textSecondary, 16),
                                                QCoreApplication::translate("zetty", "移动到…"));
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
                            ? QCoreApplication::translate("zetty", "修改权限… (%1)").arg(permissionTargets.size())
                            : QCoreApplication::translate("zetty", "修改权限…"));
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
                multipleSelected ? QCoreApplication::translate("zetty", "复制所选 (%1)").arg(selectedEntries.size())
                                 : QCoreApplication::translate("zetty", "复制"));
            connect(copy, &QAction::triggered, this,
                    [this, selectedEntries]() { copyEntries(selectedEntries); });
            QAction *copyPath = menu->addAction(
                makeIcon(IconType::Copy, t.textSecondary, 16),
                multipleSelected
                    ? QCoreApplication::translate("zetty", "复制路径 (%1)").arg(selectedEntries.size())
                    : QCoreApplication::translate("zetty", "复制路径"));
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
                QCoreApplication::translate("zetty", "复制当前路径"));
            connect(copyCurrentPath, &QAction::triggered, this,
                    [this]() { copyRemotePaths({currentPath_}); });
        }
        if (!currentPath_.isEmpty()) {
            QAction *switchTerminalDir = menu->addAction(
                makeIcon(IconType::Terminal, t.textSecondary, 16),
                QCoreApplication::translate("zetty", "在当前终端切换目录"));
            switchTerminalDir->setEnabled(canOpenTerminal());
            connect(switchTerminalDir, &QAction::triggered, this,
                    [this]() {
                        if (canOpenTerminal())
                            emit switchTerminalDirectoryRequested(currentPath_);
                    });
            QAction *openTerminal = menu->addAction(
                makeIcon(IconType::Terminal, t.textSecondary, 16),
                QCoreApplication::translate("zetty", "在新标签页终端中打开当前目录"));
            openTerminal->setEnabled(canOpenTerminal());
            connect(openTerminal, &QAction::triggered, this,
                    [this]() {
                        if (canOpenTerminal())
                            emit openTerminalRequested(currentPath_);
                    });
        }
        if (canPaste) {
            QAction *paste = menu->addAction(makeIcon(IconType::Paste, t.textSecondary, 16),
                                             QCoreApplication::translate("zetty", "粘贴"));
            connect(paste, &QAction::triggered, this, [this]() {
                QTimer::singleShot(0, this, [this]() { pasteClipboard(); });
            });
        }
        if (validItem) {
            QAction *remove = menu->addAction(
                makeIcon(IconType::Trash, t.textSecondary, 16),
                multipleSelected
                    ? QCoreApplication::translate("zetty", "删除所选 (%1)").arg(selectedEntries.size())
                    : QCoreApplication::translate("zetty", "删除"));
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

} // namespace zetty
