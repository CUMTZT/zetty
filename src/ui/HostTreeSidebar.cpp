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
#include <QFontMetricsF>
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
#include <QStyledItemDelegate>
#include <QToolTip>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>
#include <utility>
#include <QCoreApplication>

namespace zetty {

namespace {

enum class HostItemKind {
    Folder = 0,
    UngroupedFolder = 1,
    Host = 2,
};

enum HostItemRole {
    KindRole = Qt::UserRole + 1,
    ProfileIdRole,
    GroupKeyRole,
    GroupPathRole,
    SubtitleRole,
    TagRole,
};

const QString kUngroupedFolderKey = QStringLiteral("__ungrouped__");

bool isFolderKind(int kind)
{
    return kind != static_cast<int>(HostItemKind::Host);
}

constexpr int kFolderRowHeight = 30;
constexpr int kHostRowHeight = 42;
constexpr int kBaseLeft = 10;
constexpr int kIndentStep = 18;
constexpr int kChevronSize = 11;

class HostTreeItemDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QSize sizeHint(const QStyleOptionViewItem &option,
                   const QModelIndex &index) const override
    {
        QSize hint = QStyledItemDelegate::sizeHint(option, index);
        const bool folder = isFolderKind(index.data(KindRole).toInt());
        if (folder) {
            hint.setHeight(kFolderRowHeight);
        } else {
            const bool hasSubtitle =
                !index.data(SubtitleRole).toString().isEmpty();
            hint.setHeight(hasSubtitle ? kHostRowHeight : 32);
        }
        return hint;
    }
};

class HostTreeWidget : public QTreeWidget {
public:
    std::function<void(QTreeWidgetItem *)> activateItem;
    std::function<void(QTreeWidgetItem *)> toggleFolder;

protected:
    void drawRow(QPainter *painter, const QStyleOptionViewItem &option,
                 const QModelIndex &index) const override
    {
        if (!painter || !index.isValid())
            return;
        const Theme &t = theme();
        const int kind = index.data(KindRole).toInt();
        const bool folder = isFolderKind(kind);
        const bool expanded = folder && isExpanded(index);
        const bool selected =
            selectionModel() && selectionModel()->isSelected(index);
        const bool hovered = hoveredIndex_.isValid() && hoveredIndex_ == index;

        int depth = 0;
        QModelIndex cursor = index;
        while (cursor.parent().isValid()) {
            cursor = cursor.parent();
            ++depth;
        }

        const QRect fullRect(0, option.rect.top(),
                             viewport() ? viewport()->width() : option.rect.width(),
                             option.rect.height());
        const QRectF rowRect = QRectF(fullRect).adjusted(6.0, 1.0, -6.0, -1.0);

        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);

        // Folders only show a calm hover fill so clicking to expand/collapse
        // never competes with the active host selection highlight.
        if (!folder && selected) {
            QColor fill = t.accent;
            fill.setAlpha(34);
            painter->setPen(Qt::NoPen);
            painter->setBrush(fill);
            painter->drawRoundedRect(rowRect, 6.0, 6.0);
            const QRectF bar(rowRect.left() + 1.0, rowRect.top() + 7.0,
                             2.5, qMax<qreal>(8.0, rowRect.height() - 14.0));
            painter->setBrush(t.accent);
            painter->drawRoundedRect(bar, 1.25, 1.25);
        } else if (hovered) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(t.hoverBg);
            painter->drawRoundedRect(rowRect, 6.0, 6.0);
        }

        // Subtle continuous vertical indent guides (VS Code / Termius style).
        if (depth > 0) {
            QColor guideColor = t.borderStrong;
            guideColor.setAlpha(90);
            painter->setPen(QPen(guideColor, 1.0));
            for (int level = 0; level < depth; ++level) {
                const qreal lineX =
                    kBaseLeft + level * kIndentStep + kChevronSize / 2.0 + 0.5;
                painter->drawLine(QPointF(lineX, fullRect.top()),
                                  QPointF(lineX, fullRect.bottom() + 1));
            }
        }

        const qreal centerY = rowRect.center().y();
        const int baseX = kBaseLeft + depth * kIndentStep;
        qreal textLeft = baseX;
        qreal textRight = rowRect.right() - 8.0;

        if (folder) {
            const QRectF chevronRect(baseX, centerY - kChevronSize / 2.0,
                                     kChevronSize, kChevronSize);
            const QColor chevronColor = hovered ? t.textPrimary : t.textMuted;
            paintIcon(*painter, chevronRect,
                      expanded ? IconType::ChevronDown : IconType::ChevronRight,
                      chevronColor, 1.8);

            const qreal iconSize = 15.0;
            const qreal iconX = chevronRect.right() + 5.0;
            const QRectF iconRect(iconX, centerY - iconSize / 2.0,
                                  iconSize, iconSize);
            QColor folderColor = t.textSecondary;
            if (expanded) {
                folderColor = t.accent;
                folderColor.setAlpha(215);
            } else if (hovered) {
                folderColor = t.textPrimary;
            }
            paintIcon(*painter, iconRect,
                      expanded ? IconType::FolderOpen : IconType::Folder,
                      folderColor, 1.7);
            textLeft = iconRect.right() + 6.0;

            const QString countText =
                index.sibling(index.row(), 1).data(Qt::DisplayRole).toString();
            if (!countText.isEmpty()) {
                const QFont countFont = uiFont(11, QFont::Normal);
                const QFontMetricsF countMetrics(countFont);
                const qreal countW = countMetrics.horizontalAdvance(countText);
                const QRectF countRect(rowRect.right() - 8.0 - countW,
                                       rowRect.top(), countW, rowRect.height());
                painter->setFont(countFont);
                painter->setPen(hovered ? t.textSecondary : t.textMuted);
                painter->drawText(countRect, Qt::AlignVCenter | Qt::AlignRight,
                                  countText);
                textRight = countRect.left() - 8.0;
            }

            const QString title = index.data(Qt::DisplayRole).toString();
            const QFont titleFont = uiFont(12, QFont::DemiBold);
            const QFontMetricsF titleMetrics(titleFont);
            const qreal availW = qMax<qreal>(0.0, textRight - textLeft);
            if (availW > 0.0) {
                painter->setFont(titleFont);
                painter->setPen(t.textPrimary);
                const QString elided =
                    titleMetrics.elidedText(title, Qt::ElideRight, availW);
                const QRectF textRect(textLeft, rowRect.top(), availW, rowRect.height());
                painter->drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, elided);
            }
        } else {
            const QString subtitle = index.data(SubtitleRole).toString();
            const QString tag = index.data(TagRole).toString();
            const qreal iconSize = 14.0;
            const qreal iconX = baseX + 4.0;
            const QRectF iconRect(iconX, centerY - iconSize / 2.0,
                                  iconSize, iconSize);
            const QColor iconColor = (hovered || selected)
                ? t.accent
                : t.textMuted;
            paintIcon(*painter, iconRect, IconType::Server, iconColor, 1.65);
            textLeft = iconRect.right() + 8.0;

            qreal firstLineRight = textRight;
            if (!tag.isEmpty()) {
                const QFont tagFont = uiFont(10, QFont::Medium);
                const QFontMetricsF tagMetrics(tagFont);
                const qreal tagTextW = tagMetrics.horizontalAdvance(tag);
                const qreal tagW = tagTextW + 10.0;
                const qreal tagH = 15.0;
                const qreal tagY = subtitle.isEmpty()
                    ? (centerY - tagH / 2.0)
                    : (rowRect.top() + 5.0);
                const QRectF tagRect(rowRect.right() - 6.0 - tagW,
                                     tagY, tagW, tagH);
                QColor tagBg = t.activeBg;
                tagBg.setAlpha(selected ? 200 : 145);
                painter->setPen(Qt::NoPen);
                painter->setBrush(tagBg);
                painter->drawRoundedRect(tagRect, 4.0, 4.0);
                painter->setFont(tagFont);
                painter->setPen(t.textMuted);
                painter->drawText(tagRect, Qt::AlignCenter, tag);
                firstLineRight = tagRect.left() - 6.0;
            }

            const QString title = index.data(Qt::DisplayRole).toString();
            const QFont titleFont = uiFont(13, QFont::Medium);
            const QFontMetricsF titleMetrics(titleFont);
            QColor titleColor = t.textPrimary;
            if (!hovered && !selected)
                titleColor.setAlpha(225);

            if (subtitle.isEmpty()) {
                const qreal availW = qMax<qreal>(0.0, firstLineRight - textLeft);
                if (availW > 0.0) {
                    painter->setFont(titleFont);
                    painter->setPen(titleColor);
                    const QString elided =
                        titleMetrics.elidedText(title, Qt::ElideRight, availW);
                    painter->drawText(
                        QRectF(textLeft, rowRect.top(), availW, rowRect.height()),
                        Qt::AlignVCenter | Qt::AlignLeft, elided);
                }
            } else {
                const qreal topY = rowRect.top() + 3.0;
                const qreal line1H = 18.0;
                const qreal availW1 = qMax<qreal>(0.0, firstLineRight - textLeft);
                if (availW1 > 0.0) {
                    painter->setFont(titleFont);
                    painter->setPen(titleColor);
                    const QString elided =
                        titleMetrics.elidedText(title, Qt::ElideRight, availW1);
                    painter->drawText(
                        QRectF(textLeft, topY, availW1, line1H),
                        Qt::AlignVCenter | Qt::AlignLeft, elided);
                }
                const QFont subFont = uiFont(11, QFont::Normal);
                const QFontMetricsF subMetrics(subFont);
                const qreal availW2 = qMax<qreal>(0.0, textRight - textLeft);
                if (availW2 > 0.0) {
                    QColor subColor = (hovered || selected)
                        ? t.textSecondary
                        : t.textMuted;
                    painter->setFont(subFont);
                    painter->setPen(subColor);
                    const QString elidedSub =
                        subMetrics.elidedText(subtitle, Qt::ElideRight, availW2);
                    painter->drawText(
                        QRectF(textLeft, topY + line1H - 1.0, availW2, 16.0),
                        Qt::AlignVCenter | Qt::AlignLeft, elidedSub);
                }
            }
        }

        painter->restore();
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        const QModelIndex idx = indexAt(event->pos());
        const QModelIndex normalized = idx.isValid() ? idx.sibling(idx.row(), 0)
                                                     : QModelIndex();
        if (hoveredIndex_ != normalized) {
            hoveredIndex_ = normalized;
            if (viewport()) {
                viewport()->setCursor(normalized.isValid()
                                          ? Qt::PointingHandCursor
                                          : Qt::ArrowCursor);
                viewport()->update();
            }
        }
        QTreeWidget::mouseMoveEvent(event);
    }

    void leaveEvent(QEvent *event) override
    {
        if (hoveredIndex_.isValid()) {
            hoveredIndex_ = QPersistentModelIndex();
            if (viewport()) {
                viewport()->setCursor(Qt::ArrowCursor);
                viewport()->update();
            }
        }
        QTreeWidget::leaveEvent(event);
    }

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
    QPersistentModelIndex hoveredIndex_;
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
                    bool changed = collapsedGroups_.remove(key);
                    changed = sessionCollapsedProfileGroups().remove(key) || changed;
                    if (changed)
                        emit collapsedGroupsChanged();
                }
                updateItemIcon(item);
            });
    connect(tree_, &QTreeWidget::itemCollapsed, this,
            [this](QTreeWidgetItem *item) {
                if (!rebuilding_ && item && isFolderKind(item->data(0, KindRole).toInt())) {
                    const QString key = item->data(0, GroupKeyRole).toString();
                    bool changed = false;
                    if (!collapsedGroups_.contains(key)) {
                        collapsedGroups_.insert(key);
                        changed = true;
                    }
                    if (!sessionCollapsedProfileGroups().contains(key)) {
                        sessionCollapsedProfileGroups().insert(key);
                        changed = true;
                    }
                    if (changed)
                        emit collapsedGroupsChanged();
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
    search_->setPlaceholderText(QCoreApplication::translate("zetty", "搜索主机、地址或分组"));
    search_->setClearButtonEnabled(true);
    search_->setFixedHeight(30);
    search_->setAccessibleName(QCoreApplication::translate("zetty", "搜索主机"));
    topLayout->addWidget(search_, 1);

    newButton_ = new IconButton(IconType::Plus, IconButton::Variant::Normal,
                                QSize(28, 28), top);
    newButton_->setObjectName(QStringLiteral("hostTreeNewButton"));
    newButton_->setToolTip(QCoreApplication::translate("zetty", "新建 SSH 主机"));
    newButton_->setAccessibleName(QCoreApplication::translate("zetty", "新建 SSH 主机"));
    connect(newButton_, &QAbstractButton::clicked, this,
            [this]() { emit createProfileRequested(QString()); });
    topLayout->addWidget(newButton_);

    closeButton_ = new IconButton(IconType::ChevronLeft, IconButton::Variant::Normal,
                                  QSize(28, 28), top);
    closeButton_->setObjectName(QStringLiteral("hostTreeCloseButton"));
    closeButton_->setToolTip(QCoreApplication::translate("zetty", "收起主机侧栏"));
    closeButton_->setAccessibleName(QCoreApplication::translate("zetty", "收起主机侧栏"));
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
    tree_->setRootIsDecorated(false);
    tree_->setIndentation(kIndentStep);
    tree_->setUniformRowHeights(false);
    tree_->setItemDelegate(new HostTreeItemDelegate(tree_));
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
    emptyNewButton_ = new QPushButton(QCoreApplication::translate("zetty", "新建主机"), emptyPage_);
    emptyNewButton_->setObjectName(QStringLiteral("hostTreeEmptyNewButton"));
    emptyNewButton_->setProperty("role", QStringLiteral("primarySmall"));
    emptyNewButton_->setAutoDefault(false);
    connect(emptyNewButton_, &QPushButton::clicked, this,
            [this]() { emit createProfileRequested(QString()); });
    emptyLayout->addWidget(emptyNewButton_);
    emptyQuickButton_ = new QPushButton(QCoreApplication::translate("zetty", "快速连接"), emptyPage_);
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
        IconType::Connections, QCoreApplication::translate("zetty", "快速连接"),
        QStringLiteral("hostTreeQuickConnect"));
    newHostButton_ = makeFooterButton(
        IconType::Plus, QCoreApplication::translate("zetty", "新建主机"),
        QStringLiteral("hostTreeNewHost"));
    tunnelButton_ = makeFooterButton(
        IconType::Link, QCoreApplication::translate("zetty", "SSH 隧道"),
        QStringLiteral("hostTreeTunnels"));
    manageButton_ = makeFooterButton(
        IconType::Settings, QCoreApplication::translate("zetty", "管理主机"),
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
               "  padding: 4px 0px 6px 0px;\n"
               "}\n")
               .arg(text);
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
        address += QCoreApplication::translate("zetty", " · 内置 SSH");
    if (!profile.jumpHostIds.isEmpty())
        address += QCoreApplication::translate("zetty", " · 跳板 ×%1").arg(profile.jumpHostIds.size());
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
        const QString displayName =
            profile.name.isEmpty() ? profile.host : profile.name;
        QString subtitle = profile.user.isEmpty()
            ? profile.host
            : profile.user + QLatin1Char('@') + profile.host;
        if (profile.port > 0 && profile.port != 22)
            subtitle += QLatin1Char(':') + QString::number(profile.port);
        if (subtitle.compare(displayName, Qt::CaseInsensitive) == 0)
            subtitle.clear();
        QString tag;
        if (profile.proxy.isEnabled())
            tag = QCoreApplication::translate("zetty", "代理");
        else if (!profile.jumpHostIds.isEmpty())
            tag = QCoreApplication::translate("zetty", "跳板");
        else if (profile.backend == SshBackend::Builtin)
            tag = QCoreApplication::translate("zetty", "内置");
        item->setText(0, displayName);
        item->setText(1, QString());
        item->setToolTip(0, profileDescription(profile));
        item->setData(0, KindRole, static_cast<int>(HostItemKind::Host));
        item->setData(0, ProfileIdRole, profile.id);
        item->setData(0, GroupPathRole,
                      ConfigStore::normalizedProfileGroup(profile.group));
        item->setData(0, SubtitleRole, subtitle);
        item->setData(0, TagRole, tag);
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
        item->setToolTip(0, QCoreApplication::translate("zetty", "%1 · %2 台主机").arg(name).arg(count));
        item->setFont(0, uiFont(12, QFont::DemiBold));
        item->setForeground(1, QBrush(t.textMuted));
        item->setIcon(0, makeIcon(IconType::Folder, t.textSecondary, 16));
        return item;
    };

    if (!repository_) {
        rebuilding_ = false;
        updateEmptyState();
        return;
    }
    const AppConfigData &data = repository_->data();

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
                nullptr, QCoreApplication::translate("zetty", "未分组"), kUngroupedFolderKey, QString(),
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
        emptyTitle_->setText(QCoreApplication::translate("zetty", "没有匹配的主机或分组"));
        emptyHint_->setText(QCoreApplication::translate("zetty", "尝试调整搜索词，或新建 SSH 主机。"));
    } else {
        emptyTitle_->setText(QCoreApplication::translate("zetty", "尚未配置 SSH 主机"));
        emptyHint_->setText(QCoreApplication::translate("zetty", "创建一个 SSH 主机，或使用快速连接临时登录。"));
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
    if (isFolderKind(kind))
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
            QCoreApplication::translate("zetty", "新建 SSH 主机"));
        QAction *quickAction = menu.addAction(
            makeIcon(IconType::Connections, theme().textSecondary, 16),
            QCoreApplication::translate("zetty", "快速连接"));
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
            makeIcon(IconType::Terminal, t.textSecondary, 16), QCoreApplication::translate("zetty", "连接"));
        QAction *proxyAction = menu.addAction(
            makeIcon(IconType::Shield, t.textSecondary, 16),
            QCoreApplication::translate("zetty", "通过临时代理连接"));
        menu.addSeparator();
        QAction *editAction = menu.addAction(
            makeIcon(IconType::Edit, t.textSecondary, 16), QCoreApplication::translate("zetty", "编辑"));
        QAction *duplicateAction = menu.addAction(
            makeIcon(IconType::Copy, t.textSecondary, 16), QCoreApplication::translate("zetty", "复制"));
        QAction *deleteAction = menu.addAction(
            makeIcon(IconType::Trash, t.danger, 16), QCoreApplication::translate("zetty", "删除"));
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
            QCoreApplication::translate("zetty", "在此分组新建主机"));
        QAction *renameAction = nullptr;
        if (kind == static_cast<int>(HostItemKind::Folder)) {
            renameAction = menu.addAction(
                makeIcon(IconType::Edit, theme().textSecondary, 16),
                QCoreApplication::translate("zetty", "重命名分组"));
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

} // namespace zetty
