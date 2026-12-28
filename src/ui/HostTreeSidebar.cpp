#include "ui/HostTreeSidebar.h"

#include "app/ConfigRepository.h"
#include "core/ConfigStore.h"
#include "core/ProfileGroupTree.h"
#include "ui/IconButton.h"
#include "ui/IconPainter.h"
#include "ui/ProfileGroupState.h"
#include "ui/Theme.h"

#include <QAction>
#include <QBrush>
#include <QEvent>
#include <QFont>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPalette>
#include <QPushButton>
#include <QScrollBar>
#include <QStackedWidget>
#include <QToolTip>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>
#include <utility>

namespace zerminal {

namespace {

enum class HostItemKind {
    RecentFolder = 0,
    Folder = 1,
    UngroupedFolder = 2,
    Host = 3,
};

enum HostItemRole {
    KindRole = Qt::UserRole + 1,
    ProfileIdRole,
    GroupKeyRole,
    GroupPathRole,
};

constexpr int kHostTreeMaxRecent = 5;
const QString kRecentFolderKey = QStringLiteral("__recent__");
const QString kUngroupedFolderKey = QStringLiteral("__ungrouped__");

bool isFolderKind(int kind)
{
    return kind != static_cast<int>(HostItemKind::Host);
}

class HostTreeWidget : public QTreeWidget {
public:
    std::function<void(QTreeWidgetItem *)> activateItem;
    std::function<void(QTreeWidgetItem *)> toggleFolder;

protected:
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton)
            pressedIndex_ = QPersistentModelIndex(indexAt(event->pos()));
        else
            pressedIndex_ = QPersistentModelIndex();
        QTreeWidget::mousePressEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        QTreeWidgetItem *pressedItem =
            pressedIndex_.isValid() ? itemFromIndex(pressedIndex_) : nullptr;
        const bool sameItem =
            pressedItem && indexAt(event->pos()) == pressedIndex_;
        const int kind = pressedItem ? pressedItem->data(0, KindRole).toInt()
                                     : static_cast<int>(HostItemKind::Host);
        const bool folder = sameItem && isFolderKind(kind);
        const bool wasExpanded = folder && pressedItem->isExpanded();
        QTreeWidget::mouseReleaseEvent(event);
        if (folder && event->button() == Qt::LeftButton && toggleFolder
            && pressedItem->isExpanded() == wasExpanded) {
            toggleFolder(pressedItem);
        }
        pressedIndex_ = QPersistentModelIndex();
    }

    void mouseDoubleClickEvent(QMouseEvent *event) override
    {
        QTreeWidget::mouseDoubleClickEvent(event);
        if (event->button() != Qt::LeftButton)
            return;
        const QModelIndex index = indexAt(event->pos());
        QTreeWidgetItem *item = index.isValid() ? itemFromIndex(index) : nullptr;
        if (!item || isFolderKind(item->data(0, KindRole).toInt()))
            return;
        if (activateItem)
            activateItem(item);
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        QTreeWidgetItem *item = currentItem();
        const int kind = item ? item->data(0, KindRole).toInt()
                              : static_cast<int>(HostItemKind::Host);
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
            if (item) {
                if (isFolderKind(kind)) {
                    if (toggleFolder)
                        toggleFolder(item);
                } else if (activateItem) {
                    activateItem(item);
                }
                event->accept();
                return;
            }
        }
        if (event->key() == Qt::Key_Space && item && isFolderKind(kind)) {
            if (toggleFolder)
                toggleFolder(item);
            event->accept();
            return;
        }
        QTreeWidget::keyPressEvent(event);
    }

private:
    QPersistentModelIndex pressedIndex_;
};

} // namespace

HostTreeSidebar::HostTreeSidebar(ConfigRepository *repository, QWidget *parent)
    : QWidget(parent)
    , repository_(repository)
{
    setObjectName(QStringLiteral("hostTreeSidebar"));
    setAttribute(Qt::WA_StyledBackground, false);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);

    buildUi();
    search_->installEventFilter(this);
    tree_->installEventFilter(this);
    connect(search_, &QLineEdit::textChanged, this,
            [this](const QString &) { rebuild(); });
    connect(tree_, &QTreeWidget::itemExpanded, this,
            [this](QTreeWidgetItem *item) {
                if (!rebuilding_ && item && isFolderKind(item->data(0, KindRole).toInt())) {
                    const QString key = item->data(0, GroupKeyRole).toString();
                    collapsedGroups_.remove(key);
                    sessionCollapsedProfileGroups().remove(key);
                }
                updateItemIcon(item);
            });
    connect(tree_, &QTreeWidget::itemCollapsed, this,
            [this](QTreeWidgetItem *item) {
                if (!rebuilding_ && item && isFolderKind(item->data(0, KindRole).toInt())) {
                    const QString key = item->data(0, GroupKeyRole).toString();
                    collapsedGroups_.insert(key);
                    sessionCollapsedProfileGroups().insert(key);
                }
                updateItemIcon(item);
            });
    connect(tree_, &QWidget::customContextMenuRequested, this,
            &HostTreeSidebar::showContextMenu);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            [this]() {
                applyTheme();
                updateTreeIcons();
                update();
            });
    if (repository_) {
        connect(repository_, &ConfigRepository::profilesChanged, this,
                &HostTreeSidebar::rebuild);
        connect(repository_, &ConfigRepository::recentProfilesChanged, this,
                &HostTreeSidebar::rebuild);
    }

    applyTheme();
    rebuild();
}

void HostTreeSidebar::buildUi()
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *top = new QWidget(this);
    top->setObjectName(QStringLiteral("hostTreeTop"));
    auto *topLayout = new QHBoxLayout(top);
    topLayout->setContentsMargins(10, 8, 8, 6);
    topLayout->setSpacing(4);

    search_ = new QLineEdit(top);
    search_->setObjectName(QStringLiteral("hostTreeSearch"));
    search_->setPlaceholderText(QStringLiteral("搜索主机、地址或分组"));
    search_->setClearButtonEnabled(true);
    search_->setFixedHeight(30);
    search_->setAccessibleName(QStringLiteral("搜索主机"));
    topLayout->addWidget(search_, 1);

    newButton_ = new IconButton(IconType::Plus, IconButton::Variant::Normal,
                                QSize(28, 28), top);
    newButton_->setObjectName(QStringLiteral("hostTreeNewButton"));
    newButton_->setToolTip(QStringLiteral("新建 SSH 主机"));
    newButton_->setAccessibleName(QStringLiteral("新建 SSH 主机"));
    connect(newButton_, &QAbstractButton::clicked, this,
            [this]() { emit createProfileRequested(QString()); });
    topLayout->addWidget(newButton_);

    closeButton_ = new IconButton(IconType::ChevronLeft, IconButton::Variant::Normal,
                                  QSize(28, 28), top);
    closeButton_->setObjectName(QStringLiteral("hostTreeCloseButton"));
    closeButton_->setToolTip(QStringLiteral("收起主机侧栏"));
    closeButton_->setAccessibleName(QStringLiteral("收起主机侧栏"));
    connect(closeButton_, &QAbstractButton::clicked, this,
            &HostTreeSidebar::closeRequested);
    topLayout->addWidget(closeButton_);
    layout->addWidget(top);

    contentStack_ = new QStackedWidget(this);
    contentStack_->setObjectName(QStringLiteral("hostTreeContent"));

    auto *tree = new HostTreeWidget;
    tree_ = tree;
    tree_->setObjectName(QStringLiteral("hostTreeList"));
    tree_->setColumnCount(2);
    tree_->setHeaderHidden(true);
    tree_->setRootIsDecorated(true);
    tree_->setIndentation(14);
    tree_->setUniformRowHeights(true);
    tree_->setSelectionMode(QAbstractItemView::SingleSelection);
    tree_->setSelectionBehavior(QAbstractItemView::SelectRows);
    tree_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    tree_->setFocusPolicy(Qt::StrongFocus);
    tree_->setMouseTracking(true);
    tree_->setExpandsOnDoubleClick(false);
    tree_->setAnimated(false);
    tree_->setIconSize(QSize(16, 16));
    tree_->header()->setStretchLastSection(false);
    tree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    tree_->header()->setSectionResizeMode(1, QHeaderView::Fixed);
    tree_->setColumnWidth(1, 36);
    tree->activateItem = [this](QTreeWidgetItem *item) { activateItem(item); };
    tree->toggleFolder = [this](QTreeWidgetItem *item) { toggleFolderItem(item); };
    contentStack_->addWidget(tree_);

    emptyPage_ = new QWidget(contentStack_);
    emptyPage_->setObjectName(QStringLiteral("hostTreeEmptyPage"));
    auto *emptyLayout = new QVBoxLayout(emptyPage_);
    emptyLayout->setContentsMargins(20, 24, 20, 24);
    emptyLayout->setSpacing(8);
    emptyLayout->addStretch(1);
    emptyTitle_ = new QLabel(emptyPage_);
    emptyTitle_->setObjectName(QStringLiteral("hostTreeEmptyTitle"));
    emptyTitle_->setAlignment(Qt::AlignCenter);
    emptyTitle_->setWordWrap(true);
    emptyTitle_->setFont(uiFont(13, QFont::DemiBold));
    emptyLayout->addWidget(emptyTitle_);
    emptyHint_ = new QLabel(emptyPage_);
    emptyHint_->setObjectName(QStringLiteral("hostTreeEmptyHint"));
    emptyHint_->setAlignment(Qt::AlignCenter);
    emptyHint_->setWordWrap(true);
    emptyHint_->setProperty("role", QStringLiteral("hint"));
    emptyLayout->addWidget(emptyHint_);
    emptyLayout->addSpacing(8);
    emptyNewButton_ = new QPushButton(QStringLiteral("新建主机"), emptyPage_);
    emptyNewButton_->setObjectName(QStringLiteral("hostTreeEmptyNewButton"));
    emptyNewButton_->setProperty("role", QStringLiteral("primarySmall"));
    emptyNewButton_->setAutoDefault(false);
    connect(emptyNewButton_, &QPushButton::clicked, this,
            [this]() { emit createProfileRequested(QString()); });
    emptyLayout->addWidget(emptyNewButton_);
    emptyQuickButton_ = new QPushButton(QStringLiteral("快速连接"), emptyPage_);
    emptyQuickButton_->setObjectName(QStringLiteral("hostTreeEmptyQuickButton"));
    emptyQuickButton_->setProperty("role", QStringLiteral("small"));
    emptyQuickButton_->setAutoDefault(false);
    connect(emptyQuickButton_, &QPushButton::clicked, this,
            &HostTreeSidebar::quickConnectRequested);
    emptyLayout->addWidget(emptyQuickButton_);
    emptyLayout->addStretch(1);
    contentStack_->addWidget(emptyPage_);
    layout->addWidget(contentStack_, 1);

    footer_ = new QWidget(this);
    footer_->setObjectName(QStringLiteral("hostTreeFooter"));
    auto *footerLayout = new QGridLayout(footer_);
    footerLayout->setContentsMargins(8, 8, 8, 10);
    footerLayout->setHorizontalSpacing(6);
    footerLayout->setVerticalSpacing(6);
    auto makeFooterButton = [this](IconType icon, const QString &text,
                                   const QString &objectName) {
        auto *button = new QPushButton(text, footer_);
        button->setObjectName(objectName);
        button->setProperty("role", QStringLiteral("small"));
        button->setIcon(makeIcon(icon, theme().textSecondary, 16));
        button->setIconSize(QSize(16, 16));
        button->setAutoDefault(false);
        button->setCursor(Qt::PointingHandCursor);
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        button->setFixedHeight(30);
        return button;
    };
    quickConnectButton_ = makeFooterButton(
        IconType::Connections, QStringLiteral("快速连接"),
        QStringLiteral("hostTreeQuickConnect"));
    newHostButton_ = makeFooterButton(
        IconType::Plus, QStringLiteral("新建主机"),
        QStringLiteral("hostTreeNewHost"));
    tunnelButton_ = makeFooterButton(
        IconType::Link, QStringLiteral("SSH 隧道"),
        QStringLiteral("hostTreeTunnels"));
    manageButton_ = makeFooterButton(
        IconType::Settings, QStringLiteral("管理主机"),
        QStringLiteral("hostTreeManage"));
    footerLayout->addWidget(quickConnectButton_, 0, 0);
    footerLayout->addWidget(newHostButton_, 0, 1);
    footerLayout->addWidget(tunnelButton_, 1, 0);
    footerLayout->addWidget(manageButton_, 1, 1);
    connect(quickConnectButton_, &QPushButton::clicked, this,
            &HostTreeSidebar::quickConnectRequested);
    connect(newHostButton_, &QPushButton::clicked, this,
            [this]() { emit createProfileRequested(QString()); });
    connect(tunnelButton_, &QPushButton::clicked, this,
            &HostTreeSidebar::tunnelManagerRequested);
    connect(manageButton_, &QPushButton::clicked, this,
            &HostTreeSidebar::manageHostsRequested);
    layout->addWidget(footer_);
}

void HostTreeSidebar::applyTheme()
{
    const Theme &t = theme();
    const QColor accentSoft(t.accent.red(), t.accent.green(), t.accent.blue(), 38);
    const QString accentSoftCss = QStringLiteral("rgba(%1,%2,%3,%4)")
                                      .arg(accentSoft.red())
                                      .arg(accentSoft.green())
                                      .arg(accentSoft.blue())
                                      .arg(accentSoft.alpha());
    const QString hover = t.hoverBg.name();
    const QString border = t.border.name();
    const QString text = t.textPrimary.name();
    const QString muted = t.textMuted.name();
    const QString sidebar = t.sidebarBg.name();

    QString qss;
    qss += QStringLiteral(
               "QWidget#hostTreeSidebar { background: %1; }\n"
               "QWidget#hostTreeTop { background: transparent; }\n"
               "QWidget#hostTreeFooter { background: %2; border-top: 1px solid %3; }\n"
               "QWidget#hostTreeEmptyPage { background: transparent; }\n"
               "QLabel#hostTreeEmptyTitle { color: %4; }\n"
               "QLabel#hostTreeEmptyHint { color: %5; }\n")
               .arg(sidebar, sidebar, border, text, muted);
    qss += QStringLiteral(
               "QLineEdit#hostTreeSearch {\n"
               "  background: %1; color: %2; border: 1px solid %3;\n"
               "  border-radius: 6px; padding: 4px 8px; min-height: 20px; font-size: 12px;\n"
               "}\n"
               "QLineEdit#hostTreeSearch:hover { border-color: %4; }\n"
               "QLineEdit#hostTreeSearch:focus { border-color: %5; }\n")
               .arg(t.inputBg.name(), text, border, t.borderStrong.name(), t.accent.name());
    qss += QStringLiteral(
               "QStackedWidget#hostTreeContent { background: transparent; }\n"
               "QTreeWidget#hostTreeList {\n"
               "  background: transparent; color: %1; border: none; outline: 0;\n"
               "  font-size: 13px; padding: 4px 4px 6px 4px;\n"
               "}\n"
               "QTreeWidget#hostTreeList::item {\n"
               "  padding: 5px 4px; border-radius: 6px; min-height: 24px;\n"
               "}\n"
               "QTreeWidget#hostTreeList::item:hover { background: %2; }\n"
               "QTreeWidget#hostTreeList::item:selected { background: %3; color: %1; }\n"
               "QTreeWidget#hostTreeList::branch { background: transparent; }\n")
               .arg(text, hover, accentSoftCss);
    setStyleSheet(qss);

    if (search_) {
        QPalette palette = search_->palette();
        palette.setColor(QPalette::PlaceholderText, t.textMuted);
        palette.setColor(QPalette::Text, t.textPrimary);
        palette.setColor(QPalette::Base, t.inputBg);
        search_->setPalette(palette);
    }
    if (newButton_)
        newButton_->setIconType(IconType::Plus);
    if (closeButton_)
        closeButton_->setIconType(IconType::ChevronLeft);
    if (quickConnectButton_)
        quickConnectButton_->setIcon(makeIcon(IconType::Connections, t.textSecondary, 16));
    if (newHostButton_)
        newHostButton_->setIcon(makeIcon(IconType::Plus, t.textSecondary, 16));
    if (tunnelButton_)
        tunnelButton_->setIcon(makeIcon(IconType::Link, t.textSecondary, 16));
    if (manageButton_)
        manageButton_->setIcon(makeIcon(IconType::Settings, t.textSecondary, 16));
}

QString HostTreeSidebar::profileDescription(const SshProfile &profile) const
{
    QString address = profile.user.isEmpty()
        ? profile.host
        : profile.user + QLatin1Char('@') + profile.host;
    if (profile.port != 22)
        address += QLatin1Char(':') + QString::number(profile.port);
    if (profile.backend == SshBackend::Builtin)
        address += QStringLiteral(" · 内置 SSH");
    if (!profile.jumpHostIds.isEmpty())
        address += QStringLiteral(" · 跳板 ×%1").arg(profile.jumpHostIds.size());
    return address;
}

bool HostTreeSidebar::profileMatches(const SshProfile &profile,
                                     const QString &needle) const
{
    if (needle.isEmpty())
        return true;
    const QString haystack =
        profile.name + QLatin1Char(' ') + profile.host + QLatin1Char(' ')
        + profile.user + QLatin1Char(' ')
        + ConfigStore::normalizedProfileGroup(profile.group)
        + QLatin1Char(' ') + profileDescription(profile);
    return haystack.contains(needle, Qt::CaseInsensitive);
}

void HostTreeSidebar::rebuild()
{
    if (!tree_)
        return;
    const QString needle = search_ ? search_->text().trimmed() : QString();
    const bool searching = !needle.isEmpty();
    collapsedGroups_ = sessionCollapsedProfileGroups();
    QString selectedProfileId;
    QString selectedParentKey;
    if (QTreeWidgetItem *current = tree_->currentItem()) {
        if (current->data(0, KindRole).toInt() == static_cast<int>(HostItemKind::Host)) {
            selectedProfileId = current->data(0, ProfileIdRole).toString();
            selectedParentKey = current->parent()
                ? current->parent()->data(0, GroupKeyRole).toString()
                : QString();
        }
    }
    const int scrollValue =
        tree_->verticalScrollBar() ? tree_->verticalScrollBar()->value() : 0;

    rebuilding_ = true;
    tree_->clear();

    const Theme &t = theme();
    auto addProfileItem = [&](QTreeWidgetItem *parent, const SshProfile &profile) {
        QTreeWidgetItem *item = parent ? new QTreeWidgetItem(parent)
                                       : new QTreeWidgetItem(tree_);
        item->setText(0, profile.name.isEmpty() ? profile.host : profile.name);
        item->setText(1, QString());
        item->setToolTip(0, profileDescription(profile));
        item->setData(0, KindRole, static_cast<int>(HostItemKind::Host));
        item->setData(0, ProfileIdRole, profile.id);
        item->setData(0, GroupPathRole,
                      ConfigStore::normalizedProfileGroup(profile.group));
        item->setIcon(0, makeIcon(IconType::Server, t.textSecondary, 16));
        return item;
    };
    auto addFolderItem = [&](QTreeWidgetItem *parent, const QString &name,
                             const QString &key, const QString &groupPath,
                             HostItemKind kind, int count) {
        QTreeWidgetItem *item = parent ? new QTreeWidgetItem(parent)
                                       : new QTreeWidgetItem(tree_);
        item->setText(0, name);
        item->setText(1, QString::number(count));
        item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
        item->setData(0, KindRole, static_cast<int>(kind));
        item->setData(0, GroupKeyRole, key);
        item->setData(0, GroupPathRole, groupPath);
        item->setToolTip(0, QStringLiteral("%1 · %2 台主机").arg(name).arg(count));
        item->setFont(0, uiFont(12, QFont::DemiBold));
        item->setForeground(1, QBrush(t.textMuted));
        item->setIcon(0, makeIcon(kind == HostItemKind::RecentFolder
                                      ? IconType::History
                                      : IconType::Folder,
                                  t.textSecondary, 16));
        return item;
    };

    if (!repository_) {
        rebuilding_ = false;
        updateEmptyState();
        return;
    }
    const AppConfigData &data = repository_->data();

    QVector<SshProfile> recentProfiles;
    for (const QString &id : data.recentProfileIds) {
        if (recentProfiles.size() >= kHostTreeMaxRecent)
            break;
        const auto it = std::find_if(
            data.profiles.cbegin(), data.profiles.cend(),
            [&id](const SshProfile &profile) { return profile.id == id; });
        if (it == data.profiles.cend() || !profileMatches(*it, needle))
            continue;
        const bool duplicate = std::any_of(
            recentProfiles.cbegin(), recentProfiles.cend(),
            [&it](const SshProfile &profile) { return profile.id == it->id; });
        if (!duplicate)
            recentProfiles.append(*it);
    }
    if (!recentProfiles.isEmpty()) {
        auto *recentRoot = addFolderItem(
            nullptr, QStringLiteral("最近连接"), kRecentFolderKey, QString(),
            HostItemKind::RecentFolder, recentProfiles.size());
        for (const SshProfile &profile : recentProfiles)
            addProfileItem(recentRoot, profile);
        recentRoot->setExpanded(searching || !collapsedGroups_.contains(kRecentFolderKey));
        updateItemIcon(recentRoot);
    }

    const ProfileGroupTree groupTree = buildProfileGroupTree(
        data.profiles,
        [this, &needle](const SshProfile &profile) {
            return profileMatches(profile, needle);
        });

    std::function<void(QTreeWidgetItem *, const ProfileGroupNode &)> addGroupNode;
    addGroupNode = [&](QTreeWidgetItem *parent, const ProfileGroupNode &node) {
        auto *folder = addFolderItem(parent, node.name, node.key, node.path,
                                     HostItemKind::Folder, node.totalCount);
        for (auto it = node.children.cbegin(); it != node.children.cend(); ++it)
            addGroupNode(folder, *it->second);
        QVector<SshProfile> profiles = node.profiles;
        std::sort(profiles.begin(), profiles.end(),
                  [](const SshProfile &a, const SshProfile &b) {
                      const int cmp = a.name.compare(b.name, Qt::CaseInsensitive);
                      return cmp != 0 ? cmp < 0 : a.name < b.name;
                  });
        for (const SshProfile &profile : profiles)
            addProfileItem(folder, profile);
        folder->setExpanded(searching || !collapsedGroups_.contains(node.key));
        updateItemIcon(folder);
    };
    for (auto it = groupTree.children.cbegin(); it != groupTree.children.cend(); ++it)
        addGroupNode(nullptr, *it->second);

    if (!groupTree.ungrouped.isEmpty()) {
        QVector<SshProfile> ungrouped = groupTree.ungrouped;
        std::sort(ungrouped.begin(), ungrouped.end(),
                  [](const SshProfile &a, const SshProfile &b) {
                      const int cmp = a.name.compare(b.name, Qt::CaseInsensitive);
                      return cmp != 0 ? cmp < 0 : a.name < b.name;
                  });
        if (groupTree.children.empty()) {
            for (const SshProfile &profile : ungrouped)
                addProfileItem(nullptr, profile);
        } else {
            auto *folder = addFolderItem(
                nullptr, QStringLiteral("未分组"), kUngroupedFolderKey, QString(),
                HostItemKind::UngroupedFolder, ungrouped.size());
            for (const SshProfile &profile : ungrouped)
                addProfileItem(folder, profile);
            folder->setExpanded(
                searching || !collapsedGroups_.contains(kUngroupedFolderKey));
            updateItemIcon(folder);
        }
    }

    rebuilding_ = false;
    if (!selectedProfileId.isEmpty()) {
        std::function<QTreeWidgetItem *(QTreeWidgetItem *, bool)> findProfile =
            [&](QTreeWidgetItem *item, bool requireParentMatch) -> QTreeWidgetItem * {
            if (item->data(0, KindRole).toInt() == static_cast<int>(HostItemKind::Host)
                && item->data(0, ProfileIdRole).toString() == selectedProfileId) {
                const QString parentKey = item->parent()
                    ? item->parent()->data(0, GroupKeyRole).toString()
                    : QString();
                if (!requireParentMatch || parentKey == selectedParentKey)
                    return item;
            }
            for (int i = 0; i < item->childCount(); ++i) {
                if (QTreeWidgetItem *found =
                        findProfile(item->child(i), requireParentMatch)) {
                    return found;
                }
            }
            return nullptr;
        };
        QTreeWidgetItem *restored = nullptr;
        for (int i = 0; i < tree_->topLevelItemCount() && !restored; ++i)
            restored = findProfile(tree_->topLevelItem(i), true);
        for (int i = 0; i < tree_->topLevelItemCount() && !restored; ++i)
            restored = findProfile(tree_->topLevelItem(i), false);
        if (restored)
            tree_->setCurrentItem(restored);
    }
    if (tree_->verticalScrollBar())
        tree_->verticalScrollBar()->setValue(scrollValue);
    updateEmptyState();
}

void HostTreeSidebar::updateEmptyState()
{
    if (!contentStack_ || !tree_ || !emptyTitle_ || !emptyHint_)
        return;
    const bool hasItems = tree_->topLevelItemCount() > 0;
    if (hasItems) {
        contentStack_->setCurrentWidget(tree_);
        return;
    }
    const bool hasProfiles = repository_ && !repository_->data().profiles.isEmpty();
    if (hasProfiles) {
        emptyTitle_->setText(QStringLiteral("没有匹配的主机或分组"));
        emptyHint_->setText(QStringLiteral("尝试调整搜索词，或新建 SSH 主机。"));
    } else {
        emptyTitle_->setText(QStringLiteral("尚未配置 SSH 主机"));
        emptyHint_->setText(QStringLiteral("创建一个 SSH 主机，或使用快速连接临时登录。"));
    }
    contentStack_->setCurrentWidget(emptyPage_);
}

void HostTreeSidebar::updateItemIcon(QTreeWidgetItem *item)
{
    if (!item)
        return;
    const int kind = item->data(0, KindRole).toInt();
    const Theme &t = theme();
    IconType icon = IconType::Server;
    if (kind == static_cast<int>(HostItemKind::RecentFolder))
        icon = IconType::History;
    else if (isFolderKind(kind))
        icon = item->isExpanded() ? IconType::FolderOpen : IconType::Folder;
    item->setIcon(0, makeIcon(icon, t.textSecondary, 16));
    item->setForeground(1, QBrush(t.textMuted));
}

void HostTreeSidebar::updateTreeIcons()
{
    if (!tree_)
        return;
    std::function<void(QTreeWidgetItem *)> visit = [&](QTreeWidgetItem *item) {
        updateItemIcon(item);
        for (int i = 0; i < item->childCount(); ++i)
            visit(item->child(i));
    };
    for (int i = 0; i < tree_->topLevelItemCount(); ++i)
        visit(tree_->topLevelItem(i));
}

void HostTreeSidebar::toggleFolderItem(QTreeWidgetItem *item)
{
    if (!item || !isFolderKind(item->data(0, KindRole).toInt()))
        return;
    item->setExpanded(!item->isExpanded());
    updateItemIcon(item);
}

void HostTreeSidebar::activateItem(QTreeWidgetItem *item)
{
    if (!item || item->data(0, KindRole).toInt() != static_cast<int>(HostItemKind::Host))
        return;
    const QString profileId = item->data(0, ProfileIdRole).toString();
    if (!profileId.isEmpty())
        emit profileActivated(profileId);
}

void HostTreeSidebar::showContextMenu(const QPoint &pos)
{
    if (!tree_)
        return;
    QTreeWidgetItem *item = tree_->itemAt(pos);
    QMenu menu(this);
    if (!item) {
        QAction *createAction = menu.addAction(
            makeIcon(IconType::Plus, theme().textSecondary, 16),
            QStringLiteral("新建 SSH 主机"));
        QAction *quickAction = menu.addAction(
            makeIcon(IconType::Connections, theme().textSecondary, 16),
            QStringLiteral("快速连接"));
        QAction *chosen = menu.exec(tree_->viewport()->mapToGlobal(pos));
        if (chosen == createAction)
            emit createProfileRequested(QString());
        else if (chosen == quickAction)
            emit quickConnectRequested();
        return;
    }

    tree_->setCurrentItem(item);
    const int kind = item->data(0, KindRole).toInt();
    const QString profileId = item->data(0, ProfileIdRole).toString();
    const QString groupPath = item->data(0, GroupPathRole).toString();
    if (kind == static_cast<int>(HostItemKind::Host)) {
        const Theme &t = theme();
        QAction *connectAction = menu.addAction(
            makeIcon(IconType::Terminal, t.textSecondary, 16), QStringLiteral("连接"));
        QAction *proxyAction = menu.addAction(
            makeIcon(IconType::Shield, t.textSecondary, 16),
            QStringLiteral("通过临时代理连接"));
        menu.addSeparator();
        QAction *editAction = menu.addAction(
            makeIcon(IconType::Edit, t.textSecondary, 16), QStringLiteral("编辑"));
        QAction *duplicateAction = menu.addAction(
            makeIcon(IconType::Copy, t.textSecondary, 16), QStringLiteral("复制"));
        QAction *deleteAction = menu.addAction(
            makeIcon(IconType::Trash, t.danger, 16), QStringLiteral("删除"));
        QAction *chosen = menu.exec(tree_->viewport()->mapToGlobal(pos));
        if (chosen == connectAction)
            emit profileActivated(profileId);
        else if (chosen == proxyAction)
            emit profileProxyRequested(profileId);
        else if (chosen == editAction)
            emit editProfileRequested(profileId);
        else if (chosen == duplicateAction)
            emit duplicateProfileRequested(profileId);
        else if (chosen == deleteAction)
            emit deleteProfileRequested(profileId);
        return;
    }

    if (kind == static_cast<int>(HostItemKind::Folder)
        || kind == static_cast<int>(HostItemKind::UngroupedFolder)) {
        QAction *createAction = menu.addAction(
            makeIcon(IconType::Plus, theme().textSecondary, 16),
            QStringLiteral("在此分组新建主机"));
        QAction *renameAction = nullptr;
        if (kind == static_cast<int>(HostItemKind::Folder)) {
            renameAction = menu.addAction(
                makeIcon(IconType::Edit, theme().textSecondary, 16),
                QStringLiteral("重命名分组"));
        }
        QAction *chosen = menu.exec(tree_->viewport()->mapToGlobal(pos));
        if (chosen == createAction)
            emit createProfileRequested(groupPath);
        else if (renameAction && chosen == renameAction)
            emit renameGroupRequested(groupPath);
    }
}

bool HostTreeSidebar::eventFilter(QObject *watched, QEvent *event)
{
    if ((watched == search_ || watched == tree_)
        && event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (key->key() == Qt::Key_Escape) {
            emit closeRequested();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void HostTreeSidebar::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Escape) {
        emit closeRequested();
        return;
    }
    QWidget::keyPressEvent(event);
}

void HostTreeSidebar::focusSearch()
{
    if (!search_)
        return;
    search_->setFocus(Qt::OtherFocusReason);
    search_->selectAll();
}

void HostTreeSidebar::clearSearch()
{
    if (search_)
        search_->clear();
}

QString HostTreeSidebar::searchText() const
{
    return search_ ? search_->text() : QString();
}

void HostTreeSidebar::paintEvent(QPaintEvent *)
{
    const Theme &t = theme();
    QPainter painter(this);
    painter.fillRect(rect(), t.sidebarBg);
    painter.setPen(t.border);
    painter.drawLine(width() - 1, 0, width() - 1, height());
}

} // namespace zerminal
