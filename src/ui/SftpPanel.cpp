#include "core/QtCompat.h"
#include "ui/SftpPanel.h"

#include "ui/IconButton.h"
#include "ui/IconPainter.h"
#include "ui/Theme.h"

#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QResizeEvent>
#include <QTimer>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

#include <sys/stat.h>

#include <algorithm>

namespace zerminal {

namespace {

enum Role {
    IsDirectoryRole = Qt::UserRole,
    IsSymlinkRole,
    IsParentRole,
    EntrySizeRole,
    EntryMtimeRole,
    EntryModeRole,
};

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
    if (isSymlink)
        return makeIcon(IconType::Link, t.warning, 16);
    if (isDirectory)
        return makeIcon(IconType::Folder, t.accent, 16);
    return makeIcon(IconType::File, t.textSecondary, 16);
}

} // namespace

SftpPanel::SftpPanel(const SftpLaunchSpec &spec, SftpPromptHandler promptHandler,
                     QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("sftpPanel"));
    setAttribute(Qt::WA_StyledBackground, true);
    setFocusPolicy(Qt::StrongFocus);
    initialDirectory_ = spec.initialDirectory;
    buildUi(spec.profile.host);
    applyTheme();

    client_ = SftpClient::create(spec, std::move(promptHandler), this);
    connect(client_, &SftpClient::ready, this, [this](const QString &home) {
        ready_ = true;
        const QString path = normalizedRemotePath(resolveSftpStartPath(initialDirectory_, home));
        initialListingFallbacks_ = QStringList{normalizedRemotePath(home), QStringLiteral("/")};
        initialListingFallbacks_.removeDuplicates();
        initialListingFallbacks_.removeAll(path);
        setBusy(false);
        navigate(path);
    });
    connect(client_, &SftpClient::directoryListed, this,
            [this](const QString &path, const QVector<SftpEntry> &entries, const QString &error) {
                if (!ready_ || closedByUser_ || requestedPath_.isEmpty() || path != requestedPath_)
                    return;
                requestedPath_.clear();
                if (!error.isEmpty()) {
                    // Retry each initial fallback at most once.
                    setBusy(false);
                    if (!initialListingFallbacks_.isEmpty()) {
                        navigate(initialListingFallbacks_.takeFirst());
                        return;
                    }
                    setStatus(QStringLiteral("读取目录失败"), true);
                    showError(QStringLiteral("无法读取目录"), error);
                    return;
                }
                initialListingFallbacks_.clear();
                currentPath_ = normalizedRemotePath(path);
                populate(path, entries);
                updateBreadcrumb();
                setStatus(QStringLiteral("已连接 · %1 项").arg(entries.size()));
                setBusy(false);
            });
    connect(client_, &SftpClient::transferProgress, this,
            [this](const QString &local, const QString &remote, qint64 done, qint64 total) {
                Q_UNUSED(local);
                const QString name = QFileInfo(remote).fileName();
                const QString direction = transfersAreUploads_
                    ? QStringLiteral("正在上传") : QStringLiteral("正在下载");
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
                                       formatSize(static_cast<quint64>(total))));
                } else {
                    progressBar_->setRange(0, 0);
                    setStatus(name.isEmpty() ? direction
                                             : QStringLiteral("%1 %2").arg(direction, name));
                }
            });
    connect(client_, &SftpClient::transferFinished, this,
            [this](bool success, const QString &local, const QString &remote, const QString &error) {
                Q_UNUSED(local);
                Q_UNUSED(remote);
                if (success)
                    ++transferSucceeded_;
                else if (!error.isEmpty())
                    transferError_ = error;
                --transferRemaining_;
                if (transferRemaining_ > 0)
                    return;
                progressBar_->hide();
                const QString errorText = transferError_;
                setBusy(false);
                setStatus(transfersAreUploads_ ? QStringLiteral("上传完成")
                                               : QStringLiteral("下载完成"));
                const bool refresh = transfersAreUploads_ && transferSucceeded_ > 0;
                QPointer<SftpPanel> guard(this);
                if (!errorText.isEmpty())
                    showError(QStringLiteral("传输失败"), errorText);
                if (guard && refresh)
                    guard->navigate(guard->currentPath_);
            });
    connect(client_, &SftpClient::operationFinished, this,
            [this](const QString &action, bool success, const QString &path, const QString &error) {
                Q_UNUSED(action);
                Q_UNUSED(path);
                setBusy(false);
                if (!success) {
                    showError(QStringLiteral("SFTP 操作失败"), error);
                    return;
                }
                setStatus(action == QLatin1String("mkdir") ? QStringLiteral("目录已创建")
                                                          : QStringLiteral("已删除"));
                navigate(currentPath_);
            });
    connect(client_, &SftpClient::connectionClosed, this, [this](const QString &message) {
        if (closedByUser_)
            return;
        if (!ready_) {
            setBusy(true);
            setStatus(QStringLiteral("连接失败"), true);
            if (!message.isEmpty())
                showError(QStringLiteral("SFTP 连接失败"), message);
        } else {
            ready_ = false;
            setBusy(true);
            setStatus(QStringLiteral("连接已断开"), true);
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
    closedByUser_ = true;
    if (client_) {
        client_->disconnect(this);
        client_->stop();
    }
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
    refreshButton_->setToolTip(QStringLiteral("刷新"));
    refreshButton_->setAccessibleName(QStringLiteral("刷新"));
    headerLayout->addWidget(refreshButton_);

    filterButton_ = new IconButton(IconType::Filter, IconButton::Variant::Normal,
                                   buttonSize, header_);
    filterButton_->setToolTip(QStringLiteral("筛选"));
    filterButton_->setAccessibleName(QStringLiteral("筛选"));
    filterButton_->setCheckable(true);
    headerLayout->addWidget(filterButton_);

    newDirButton_ = new IconButton(IconType::Plus, IconButton::Variant::Normal,
                                   buttonSize, header_);
    newDirButton_->setToolTip(QStringLiteral("新建目录"));
    newDirButton_->setAccessibleName(QStringLiteral("新建目录"));
    headerLayout->addWidget(newDirButton_);

    uploadButton_ = new IconButton(IconType::Upload, IconButton::Variant::Normal,
                                   buttonSize, header_);
    uploadButton_->setToolTip(QStringLiteral("上传文件"));
    uploadButton_->setAccessibleName(QStringLiteral("上传文件"));
    headerLayout->addWidget(uploadButton_);

    downloadButton_ = new IconButton(IconType::Download, IconButton::Variant::Normal,
                                     buttonSize, header_);
    downloadButton_->setToolTip(QStringLiteral("下载所选文件"));
    downloadButton_->setAccessibleName(QStringLiteral("下载所选文件"));
    headerLayout->addWidget(downloadButton_);

    closeButton_ = new IconButton(IconType::Close, IconButton::Variant::Normal,
                                  buttonSize, header_);
    closeButton_->setToolTip(QStringLiteral("关闭 SFTP"));
    closeButton_->setAccessibleName(QStringLiteral("关闭 SFTP"));
    headerLayout->addWidget(closeButton_);
    root->addWidget(header_);

    crumbBar_ = new QWidget(this);
    crumbBar_->setObjectName(QStringLiteral("sftpPath"));
    crumbBar_->setFixedHeight(34);
    crumbLayout_ = new QHBoxLayout(crumbBar_);
    crumbLayout_->setContentsMargins(10, 0, 10, 5);
    crumbLayout_->setSpacing(2);
    root->addWidget(crumbBar_);

    filterEdit_ = new QLineEdit(this);
    filterEdit_->setObjectName(QStringLiteral("sftpFilter"));
    filterEdit_->setPlaceholderText(QStringLiteral("按文件名筛选"));
    filterEdit_->hide();
    root->addWidget(filterEdit_);

    tree_ = new QTreeWidget(this);
    tree_->setObjectName(QStringLiteral("sftpList"));
    tree_->setColumnCount(4);
    tree_->setHeaderHidden(true);
    tree_->setRootIsDecorated(false);
    tree_->setIndentation(0);
    tree_->setUniformRowHeights(true);
    tree_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    tree_->setFocusPolicy(Qt::StrongFocus);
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
    progressBar_ = new QProgressBar(footer);
    progressBar_->setObjectName(QStringLiteral("sftpProgress"));
    progressBar_->setTextVisible(false);
    progressBar_->setFixedWidth(100);
    progressBar_->setFixedHeight(4);
    progressBar_->hide();
    footerLayout->addWidget(progressBar_);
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
            applyFilter();
        }
    });
    connect(filterEdit_, &QLineEdit::textChanged, this, [this](const QString &text) {
        filterText_ = text.trimmed();
        applyFilter();
    });
    connect(newDirButton_, &QAbstractButton::clicked, this, [this]() { createDirectory(); });
    connect(uploadButton_, &QAbstractButton::clicked, this, [this]() { uploadFiles(); });
    connect(downloadButton_, &QAbstractButton::clicked, this, [this]() {
        QList<EntrySelection> entries;
        for (const QTreeWidgetItem *item : tree_->selectedItems()) {
            if (!item->data(0, IsParentRole).toBool())
                entries.append(entrySelection(*item));
        }
        downloadItems(std::move(entries));
    });
    connect(closeButton_, &QAbstractButton::clicked, this, [this]() {
        closedByUser_ = true;
        emit closed();
    });
    connect(tree_, &QTreeWidget::itemDoubleClicked, this,
            [this](QTreeWidgetItem *item, int) {
                if (!item)
                    return;
                if (item->data(0, IsParentRole).toBool()) {
                    navigate(parentRemotePath(currentPath_));
                    return;
                }
                if (item->data(0, IsDirectoryRole).toBool()) {
                    navigate(joinRemotePath(currentPath_, item->text(0)));
                    return;
                }
                downloadItems({entrySelection(*item)});
            });
    connect(tree_, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        if (!canOperate())
            return;
        QTreeWidgetItem *item = tree_->itemAt(pos);
        if (!item || item->data(0, IsParentRole).toBool())
            return;
        if (!tree_->selectedItems().contains(item))
            tree_->setCurrentItem(item);
        const EntrySelection entry = entrySelection(*item);
        auto *menu = new QMenu(this);
        connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
        const Theme &t = theme();
        if (!entry.directory) {
            QAction *download = menu->addAction(makeIcon(IconType::Download, t.textSecondary, 16),
                                               QStringLiteral("下载"));
            connect(download, &QAction::triggered, this,
                    [this, entry]() { downloadItems({entry}); });
        }
        QAction *remove = menu->addAction(makeIcon(IconType::Trash, t.textSecondary, 16),
                                         QStringLiteral("删除"));
        connect(remove, &QAction::triggered, this, [this, entry]() { deleteItem(entry); });
        menu->popup(tree_->viewport()->mapToGlobal(pos));
    });
}

void SftpPanel::applyTheme()
{
    const Theme &t = theme();
    const QString style = QStringLiteral(
        "QWidget#sftpPanel { background: %1; border-left: 1px solid %2; }\n"
        "QWidget#sftpPath { border-bottom: 1px solid %2; }\n"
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
        "QLabel#sftpStatus { color: %6; font-size: 12px; }\n"
        "QProgressBar#sftpProgress { border: none; background: %2; border-radius: 3px; }\n"
        "QProgressBar#sftpProgress::chunk { background: %8; border-radius: 3px; }\n")
        .arg(t.panelBg.name(), t.border.name(), t.textSecondary.name(), t.textPrimary.name(),
             t.hoverBg.name())
        .arg(t.textMuted.name(), t.activeBg.name(), t.accent.name());
    setStyleSheet(style);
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
    QString error;
    if (!client_ || !client_->start(&error)) {
        setBusy(true);
        setStatus(QStringLiteral("连接失败"), true);
        if (!error.isEmpty())
            showError(QStringLiteral("SFTP 连接失败"), error);
    }
}

void SftpPanel::navigate(const QString &path)
{
    if (!canOperate())
        return;
    requestedPath_ = normalizedRemotePath(path);
    setBusy(true);
    setStatus(QStringLiteral("读取目录…"));
    client_->listDirectory(requestedPath_);
}

void SftpPanel::populate(const QString &path, const QVector<SftpEntry> &entries)
{
    tree_->clear();
    auto *parent = new QTreeWidgetItem(tree_);
    parent->setText(0, QStringLiteral("上一级"));
    parent->setIcon(0, iconForEntry(true, false));
    parent->setData(0, IsParentRole, true);
    parent->setData(0, IsDirectoryRole, true);
    parent->setToolTip(0, QStringLiteral("上一级"));
    parent->setHidden(currentPath_ == QLatin1String("/"));

    QVector<SftpEntry> sorted = entries;
    std::sort(sorted.begin(), sorted.end(), [](const SftpEntry &a, const SftpEntry &b) {
        if (a.isDirectory != b.isDirectory)
            return a.isDirectory;
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });
    for (const SftpEntry &entry : sorted) {
        auto *item = new QTreeWidgetItem(tree_);
        item->setText(0, entry.name);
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
        item->setData(0, EntrySizeRole, entry.size);
        item->setData(0, EntryMtimeRole, entry.mtime);
        item->setData(0, EntryModeRole, entry.permissions);
        item->setToolTip(0, entry.name);
    }
    applyFilter();
    if (filterText_.isEmpty())
        tree_->scrollToTop();
}

void SftpPanel::applyFilter()
{
    const QString needle = filterText_.trimmed();
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        QTreeWidgetItem *item = tree_->topLevelItem(i);
        if (item->data(0, IsParentRole).toBool()) {
            item->setHidden(!needle.isEmpty() || currentPath_ == QLatin1String("/"));
            continue;
        }
        item->setHidden(!needle.isEmpty()
                        && !item->text(0).contains(needle, Qt::CaseInsensitive));
    }
}

void SftpPanel::updateBreadcrumb()
{
    while (QLayoutItem *entry = crumbLayout_->takeAt(0)) {
        if (QWidget *w = entry->widget()) {
            w->hide();
            w->deleteLater();
        }
        delete entry;
    }
    crumbBar_->setToolTip(currentPath_);
    auto addCrumb = [this](const QString &label, const QString &path) {
        auto *button = new QPushButton(crumbBar_);
        button->setObjectName(QStringLiteral("sftpCrumb"));
        button->setProperty("current", path == currentPath_);
        button->setCursor(Qt::PointingHandCursor);
        button->setFocusPolicy(Qt::NoFocus);
        button->setToolTip(path);
        const QFontMetrics metrics(uiFont(12, QFont::DemiBold));
        const QString text = metrics.elidedText(label, Qt::ElideMiddle, 72);
        button->setText(QString(text).replace(QLatin1Char('&'), QStringLiteral("&&")));
        connect(button, &QPushButton::clicked, this, [this, path]() { navigate(path); });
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
            crumbLayout_->addWidget(chevron);
        }
        addCrumb(parts.at(i), prefix);
    }
    crumbLayout_->addStretch(1);
    crumbBar_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

void SftpPanel::setBusy(bool busy)
{
    busy_ = busy;
    if (refreshButton_)
        refreshButton_->setEnabled(!busy && ready_);
    if (newDirButton_)
        newDirButton_->setEnabled(!busy && ready_);
    if (uploadButton_)
        uploadButton_->setEnabled(!busy && ready_);
    if (downloadButton_)
        downloadButton_->setEnabled(!busy && ready_);
    if (filterButton_)
        filterButton_->setEnabled(true);
    if (tree_)
        tree_->setEnabled(!busy);
    crumbBar_->setEnabled(!busy);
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
    QMessageBox::warning(this, title, message);
}

SftpPanel::EntrySelection SftpPanel::entrySelection(const QTreeWidgetItem &item) const
{
    const QString name = item.text(0);
    return {name, joinRemotePath(currentPath_, name),
            item.data(0, EntrySizeRole).toLongLong(), item.data(0, IsDirectoryRole).toBool()};
}

void SftpPanel::uploadFiles()
{
    if (!canOperate())
        return;
    const QString directory = currentPath_;
    QPointer<SftpPanel> guard(this);
    const QStringList files = QFileDialog::getOpenFileNames(
        this, QStringLiteral("选择要上传的文件"), QString(),
        QStringLiteral("所有文件 (*)"));
    if (!guard || !canOperate() || files.isEmpty())
        return;
    transferRemaining_ = files.size();
    transferSucceeded_ = 0;
    transferError_.clear();
    transfersAreUploads_ = true;
    setBusy(true);
    progressBar_->setRange(0, 0);
    progressBar_->show();
    for (const QString &file : files) {
        const QString remote = joinRemotePath(directory, QFileInfo(file).fileName());
        client_->uploadFile(file, remote);
        if (!guard || closedByUser_)
            return;
    }
}

void SftpPanel::downloadItems(QList<EntrySelection> entries)
{
    if (!canOperate())
        return;
    QPointer<SftpPanel> guard(this);
    const auto firstDirectory = std::remove_if(entries.begin(), entries.end(),
                                               [](const EntrySelection &entry) {
                                                   return entry.directory;
                                               });
    if (firstDirectory != entries.end()) {
        entries.erase(firstDirectory, entries.end());
        QMessageBox::information(this, QStringLiteral("下载"),
                                 QStringLiteral("暂不支持下载目录，仅支持文件。"));
    }
    if (!guard || !canOperate() || entries.isEmpty())
        return;

    const bool singleFile = entries.size() == 1;
    const QString destination = singleFile
        ? QFileDialog::getSaveFileName(this, QStringLiteral("保存文件"),
                                       QDir::home().filePath(entries.first().name))
        : QFileDialog::getExistingDirectory(this, QStringLiteral("选择下载目录"), QDir::homePath());
    if (!guard || !canOperate() || destination.isEmpty())
        return;
    transferRemaining_ = entries.size();
    transferSucceeded_ = 0;
    transferError_.clear();
    transfersAreUploads_ = false;
    setBusy(true);
    progressBar_->setRange(0, 0);
    progressBar_->show();
    for (const EntrySelection &entry : entries) {
        const QString target = singleFile ? destination : QDir(destination).filePath(entry.name);
        client_->downloadFile(entry.remotePath, target, entry.size);
        if (!guard || closedByUser_)
            return;
    }
}

void SftpPanel::deleteItem(EntrySelection entry)
{
    if (!canOperate())
        return;
    const QString question = entry.directory
        ? QStringLiteral("删除目录 %1？（目录为空时才能删除）").arg(entry.remotePath)
        : QStringLiteral("删除文件 %1？").arg(entry.remotePath);
    QPointer<SftpPanel> guard(this);
    if (QMessageBox::question(this, QStringLiteral("删除"), question) != QMessageBox::Yes
        || !guard || !canOperate())
        return;
    setBusy(true);
    progressBar_->hide();
    if (entry.directory)
        client_->removeDirectory(entry.remotePath);
    else
        client_->removeFile(entry.remotePath);
}

void SftpPanel::createDirectory()
{
    if (!canOperate())
        return;
    const QString directory = currentPath_;
    QPointer<SftpPanel> guard(this);
    bool ok = false;
    const QString name = QInputDialog::getText(this, QStringLiteral("新建目录"),
                                               QStringLiteral("目录名称："),
                                               QLineEdit::Normal, QString(), &ok);
    if (!guard || !canOperate() || !ok || name.trimmed().isEmpty())
        return;
    if (name.contains(QLatin1Char('/'))) {
        showError(QStringLiteral("新建目录"), QStringLiteral("目录名称不能包含 /"));
        return;
    }
    setBusy(true);
    progressBar_->hide();
    client_->createDirectory(joinRemotePath(directory, name.trimmed()));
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
        closedByUser_ = true;
        emit closed();
        return;
    }
    QWidget::keyPressEvent(event);
}

} // namespace zerminal
