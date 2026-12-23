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
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <QVariant>

#include <algorithm>
#include <memory>
#include <utility>

namespace zerminal {

using namespace sftp_panel;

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
    if (!canOperate() || searchEngine_.isActive())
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
    if (!guard->canOperate() || guard->searchEngine_.isActive())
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

    SftpSearchingWork *searchWork =
        operation_.beginWork(SftpSearchingWork{pattern, mode, recursive});
    if (!searchWork)
        return;
    searchEngine_.start(currentPath_, pattern, mode, recursive);
    displayShowsSearch_ = false;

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
    if (!searchEngine_.isRunning())
        return;
    if (searchEngine_.isCancelRequested()) {
        resetSearchState();
        setBusy(false);
        setStatus(QStringLiteral("已停止搜索"));
        return;
    }
    QString path;
    if (searchEngine_.takeNextDirectory(&path) == SftpSearchEngine::NextStep::List) {
        SftpSearchingWork *searchWork = operation_.workAs<SftpSearchingWork>();
        if (!searchWork)
            return;
        searchWork->requestId = client_->listDirectory(path, false);
        return;
    }
    finishSearch();
}

void SftpPanel::handleSearchDirectoryListed(const QString &path,
                                            const QVector<SftpEntry> &entries,
                                            const QString &error)
{
    if (!searchEngine_.isActive() || !searchEngine_.isRunning())
        return;
    searchEngine_.clearPendingPath();
    if (searchEngine_.isCancelRequested()) {
        resetSearchState();
        setBusy(false);
        setStatus(QStringLiteral("已停止搜索"));
        return;
    }
    if (!error.isEmpty()) {
        if (path == searchEngine_.root()) {
            const QString rootError = error;
            resetSearchState();
            setBusy(false);
            setStatus(QStringLiteral("搜索失败"), true);
            showError(QStringLiteral("搜索失败"), rootError);
            return;
        }
        searchEngine_.recordFailedDirectory();
    } else if (!searchEngine_.processListing(path, entries)) {
        finishSearch();
        return;
    }
    updateSearchSummary();
    setStatus(QStringLiteral("正在搜索… 已找到 %1 项")
                  .arg(searchEngine_.hits().size()));
    requestNextSearchDirectory();
}

void SftpPanel::finishSearch()
{
    cancelDisplayRefresh();
    searchEngine_.finish();
    if (operation_.is<SftpSearchingWork>())
        operation_.finishWork();

    std::sort(searchEngine_.mutableHits().begin(), searchEngine_.mutableHits().end(),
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
    if (searchEngine_.isTruncated()) {
        QString status = QStringLiteral("搜索达到上限，结果可能不完整 · %1 项")
                             .arg(searchEngine_.hits().size());
        if (searchEngine_.failedDirs() > 0) {
            status += QStringLiteral("，%1 个目录无法访问")
                          .arg(searchEngine_.failedDirs());
        }
        setStatus(status, true);
    } else if (searchEngine_.failedDirs() > 0) {
        setStatus(QStringLiteral("搜索完成 · %1 项，%2 个目录无法访问")
                      .arg(searchEngine_.hits().size())
                      .arg(searchEngine_.failedDirs()));
    } else {
        setStatus(QStringLiteral("搜索完成 · %1 项").arg(searchEngine_.hits().size()));
    }
    setBusy(false);
}

void SftpPanel::resetSearchState()
{
    searchEngine_.reset();
    if (operation_.is<SftpSearchingWork>())
        operation_.finishWork();
    displayShowsSearch_ = false;
    if (searchSummaryBar_)
        searchSummaryBar_->hide();
    if (searchReturnButton_) {
        searchReturnButton_->setText(QStringLiteral("返回目录"));
        searchReturnButton_->setEnabled(true);
    }
}

void SftpPanel::leaveSearchResults()
{
    if (!searchEngine_.isActive() || searchEngine_.isRunning())
        return;
    const QString root =
        searchEngine_.root().isEmpty() ? currentPath_ : searchEngine_.root();
    resetSearchState();
    navigate(root);
}

void SftpPanel::cancelSearch()
{
    if (!searchEngine_.isRunning()) {
        leaveSearchResults();
        return;
    }
    if (searchEngine_.isCancelRequested())
        return;
    searchEngine_.requestCancel();
    if (searchReturnButton_) {
        searchReturnButton_->setText(QStringLiteral("正在停止…"));
        searchReturnButton_->setEnabled(false);
    }
    updateSearchSummary();
    if (searchEngine_.pendingPath().isEmpty()) {
        resetSearchState();
        setBusy(false);
        setStatus(QStringLiteral("已停止搜索"));
    }
}

void SftpPanel::stopOrLeaveSearch()
{
    if (searchEngine_.isRunning())
        cancelSearch();
    else if (searchEngine_.isActive())
        leaveSearchResults();
}

void SftpPanel::updateSearchSummary()
{
    if (!searchSummaryLabel_)
        return;
    QString text;
    if (searchEngine_.isCancelRequested()) {
        text = QStringLiteral("正在停止搜索 “%1”…").arg(searchEngine_.pattern());
    } else if (searchEngine_.isRunning()) {
        text = QStringLiteral("正在搜索 “%1”… 已找到 %2 项")
                   .arg(searchEngine_.pattern(),
                        QString::number(searchEngine_.hits().size()));
    } else {
        text = QStringLiteral("搜索 “%1” · %2 项")
                   .arg(searchEngine_.pattern(),
                        QString::number(searchEngine_.hits().size()));
        if (searchEngine_.mode() == SearchMode::Regex)
            text += QStringLiteral(" · 正则");
        else if (searchEngine_.mode() == SearchMode::Glob)
            text += QStringLiteral(" · 通配符");
        if (searchEngine_.isRecursive())
            text += QStringLiteral(" · 递归");
        if (searchEngine_.isTruncated() && !searchEngine_.limitReason().isEmpty())
            text += QStringLiteral(" · %1").arg(searchEngine_.limitReason());
        if (searchEngine_.failedDirs() > 0) {
            text += QStringLiteral(" · %1 个目录无法访问")
                        .arg(searchEngine_.failedDirs());
        }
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

} // namespace zerminal
