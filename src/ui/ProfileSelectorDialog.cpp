#include "ui/ProfileSelectorDialog.h"
#include "core/QtCompat.h"

#include "core/ConfigStore.h"
#include "ui/IconPainter.h"
#include "ui/Theme.h"

#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMap>
#include <QMouseEvent>
#include <QPainter>
#include <QEasingCurve>
#include <QResizeEvent>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QVariantAnimation>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>
#include <map>
#include <memory>

namespace zerminal {

namespace {

constexpr qreal kSelectorRevealOffset = 50.0;
constexpr int kFolderIndentPx = 18;
const QString kUngroupedFolderKey = QStringLiteral("__ungrouped__");

QSet<QString> &persistedCollapsedFolders()
{
    static QSet<QString> collapsed;
    return collapsed;
}

enum Role {
    KindRole = Qt::UserRole,
    ProfileIdRole,
    GroupRole,
    DescriptionRole,
    SearchTextRole,
    DepthRole,
    FolderPathRole,
    ExpandedRole,
    ChildCountRole,
};

struct FolderTreeNode {
    QString name;
    QString key;
    std::map<QString, std::unique_ptr<FolderTreeNode>> children;
    QVector<SshProfile> profiles;
    int totalCount = 0;

    int computeCounts()
    {
        totalCount = profiles.size();
        for (auto it = children.begin(); it != children.end(); ++it)
            totalCount += it->second->computeCounts();
        return totalCount;
    }
};

QString parentFolderKeyOf(const QString &key)
{
    if (key.isEmpty() || key == kUngroupedFolderKey)
        return QString();
    const int slash = key.lastIndexOf(QLatin1Char('/'));
    return slash > 0 ? key.left(slash) : QString();
}

QString profileDescription(const SshProfile &profile)
{
    QString address = profile.user.isEmpty()
        ? profile.host
        : profile.user + QLatin1Char('@') + profile.host;
    if (profile.port != 22)
        address += QLatin1Char(':') + QString::number(profile.port);
    if (profile.backend == SshBackend::Builtin)
        address += QStringLiteral(" · 内置");
    if (!profile.jumpHostIds.isEmpty())
        address += QStringLiteral(" · 跳板 ×%1").arg(profile.jumpHostIds.size());
    return address;
}

bool profileMatches(const SshProfile &profile, const QString &filter)
{
    if (filter.isEmpty())
        return true;
    const QString haystack = profile.name + QLatin1Char(' ') + profile.group
        + QLatin1Char(' ') + profileDescription(profile);
    return haystack.contains(filter, Qt::CaseInsensitive);
}

class ProfileSelectorDelegate : public QStyledItemDelegate {
public:
    explicit ProfileSelectorDelegate(QObject *parent)
        : QStyledItemDelegate(parent)
    {
    }

    QSize sizeHint(const QStyleOptionViewItem &, const QModelIndex &index) const override
    {
        switch (index.data(Role::KindRole).toInt()) {
        case 0: return QSize(0, 32);
        case 1: return QSize(0, 56);
        case 2:
        case 3: return QSize(0, 42);
        case 4: return QSize(0, 12);
        case 5: return QSize(0, 48);
        case 6: return QSize(0, 42);
        case 7: return QSize(0, 42);
        case 8: return QSize(0, 56);
        case 9: return QSize(0, 42);
        case 10: return QSize(0, 36);
        default: return QSize(0, 40);
        }
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override
    {
        const Theme &t = theme();
        const int kind = index.data(Role::KindRole).toInt();
        const bool selected = option.state & QStyle::State_Selected;
        const bool hovered = option.state & QStyle::State_MouseOver;
        const bool enabled = option.state & QStyle::State_Enabled;
        const QRectF row = option.rect.adjusted(4, 2, -4, -2);
        const int depth = qMax(0, index.data(Role::DepthRole).toInt());
        const int indent = depth * kFolderIndentPx;

        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);

        if (kind == 4) {
            painter->setPen(QPen(t.border, 1.0));
            const qreal y = option.rect.center().y();
            painter->drawLine(QPointF(option.rect.left() + 12, y),
                              QPointF(option.rect.right() - 12, y));
            painter->restore();
            return;
        }

        if (kind == 0) {
            const QString text = index.data(Qt::DisplayRole).toString();
            QFont font = uiFont(11, QFont::DemiBold);
            painter->setFont(font);
            painter->setPen(t.textMuted);
            const QRectF textRect = option.rect.adjusted(14, 0, -14, 0);
            painter->drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter,
                              QFontMetrics(font).elidedText(text, Qt::ElideRight, int(textRect.width())));
            painter->restore();
            return;
        }

        if (kind == 5) {
            painter->setPen(t.textMuted);
            painter->setFont(uiFont(13));
            painter->drawText(option.rect.adjusted(14, 0, -14, 0),
                              Qt::AlignCenter, index.data(Qt::DisplayRole).toString());
            painter->restore();
            return;
        }

        if (selected || hovered) {
            QColor background = selected ? t.activeBg : t.hoverBg;
            if (selected) {
                background = QColor(t.accent.red(), t.accent.green(), t.accent.blue(), 38);
            }
            painter->setPen(Qt::NoPen);
            painter->setBrush(background);
            painter->drawRoundedRect(row, 7.0, 7.0);
        }

        if (kind == 10) {
            const bool expanded = index.data(Role::ExpandedRole).toBool();
            const int childCount = index.data(Role::ChildCountRole).toInt();
            const QString title = index.data(Qt::DisplayRole).toString();
            const qreal center = row.center().y();
            const qreal chevronX = row.left() + 12 + indent;

            painter->setPen(QPen(selected ? t.accent : t.textMuted, 1.5,
                                 Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            if (expanded) {
                painter->drawPolyline(QPolygonF({
                    QPointF(chevronX, center - 2.0),
                    QPointF(chevronX + 4.0, center + 2.5),
                    QPointF(chevronX + 8.0, center - 2.0)}));
            } else {
                painter->drawPolyline(QPolygonF({
                    QPointF(chevronX + 2.0, center - 4.0),
                    QPointF(chevronX + 6.5, center),
                    QPointF(chevronX + 2.0, center + 4.0)}));
            }

            const qreal iconX = chevronX + 15;
            paintIcon(*painter, QRectF(iconX, center - 9, 18, 18),
                      expanded ? IconType::FolderOpen : IconType::Folder,
                      selected ? t.accent : t.textSecondary);

            const QString countText = QString::number(childCount);
            const QFont countFont = uiFont(11, QFont::Medium);
            const int countWidth = QFontMetrics(countFont).horizontalAdvance(countText) + 12;
            const QRectF badgeRect(row.right() - countWidth - 10, center - 9, countWidth, 18);
            QColor badgeBg = t.hoverBg;
            badgeBg.setAlpha(selected ? 220 : 170);
            painter->setPen(Qt::NoPen);
            painter->setBrush(badgeBg);
            painter->drawRoundedRect(badgeRect, 9.0, 9.0);
            painter->setFont(countFont);
            painter->setPen(selected ? t.accent : t.textMuted);
            painter->drawText(badgeRect, Qt::AlignCenter, countText);

            const int left = int(iconX) + 26;
            const int available = qMax(0, int(badgeRect.left()) - left - 8);
            const QFont titleFont = uiFont(13, QFont::DemiBold);
            painter->setFont(titleFont);
            painter->setPen(t.textPrimary);
            painter->drawText(
                QRectF(left, center - 10, available, 20),
                Qt::AlignLeft | Qt::AlignVCenter,
                QFontMetrics(titleFont).elidedText(title, Qt::ElideRight, available));
            painter->restore();
            return;
        }

        const QString title = index.data(Qt::DisplayRole).toString();
        const QString description = index.data(Role::DescriptionRole).toString();
        IconType icon = IconType::Settings;
        switch (kind) {
        case 1: icon = IconType::Server; break;
        case 2: icon = IconType::Plus; break;
        case 6: icon = IconType::Connections; break;
        case 7: icon = IconType::Link; break;
        case 8: icon = IconType::History; break;
        case 9: icon = IconType::Trash; break;
        default: break;
        }
        const int rowIndent = (kind == 1) ? indent : 0;
        paintIcon(*painter, QRectF(row.left() + 12 + rowIndent, row.center().y() - 10, 20, 20),
                  icon, selected ? t.accent : t.textSecondary);
        const int left = int(row.left()) + 44 + rowIndent;
        const int available = qMax(0, int(row.right()) - left - (selected ? 56 : 14));
        const qreal center = row.center().y();
        const QFont titleFont = uiFont(13, QFont::Medium);
        painter->setFont(titleFont);
        painter->setPen(enabled ? t.textPrimary : t.textMuted);
        painter->drawText(QRectF(left, center - (description.isEmpty() ? 10 : 20), available, 20),
                          Qt::AlignLeft | Qt::AlignVCenter,
                          QFontMetrics(titleFont).elidedText(title, Qt::ElideRight, available));
        if (!description.isEmpty()) {
            const QFont detailFont = uiFont(12);
            painter->setFont(detailFont);
            painter->setPen(t.textSecondary);
            painter->drawText(QRectF(left, center + 1, available, 18),
                              Qt::AlignLeft | Qt::AlignVCenter,
                              QFontMetrics(detailFont).elidedText(description, Qt::ElideMiddle, available));
        }
        if (selected) {
            painter->setPen(QPen(t.accent, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            const qreal x = row.right() - 32;
            painter->drawPolyline(QPolygonF({QPointF(x + 13, center - 6), QPointF(x + 13, center + 2),
                                             QPointF(x, center + 2), QPointF(x + 4, center - 2)}));
            painter->drawLine(QPointF(x, center + 2), QPointF(x + 4, center + 6));
        }
        painter->restore();
    }
};

} // namespace

ProfileSelectorDialog::ProfileSelectorDialog(const QVector<SshProfile> &profiles,
                                             const QStringList &recentProfileIds,
                                             QWidget *parent)
    : QDialog(parent)
    , profiles_(profiles)
    , recentProfileIds_(recentProfileIds)
    , groups_(ConfigStore::profileGroupNames(profiles))
    , collapsedFolders_(persistedCollapsedFolders())
{
    setObjectName(QStringLiteral("profileSelectorDialog"));
    setWindowTitle(QStringLiteral("配置与连接"));
    setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
    setModal(true);

    panel_ = new QFrame(this);
    panel_->setObjectName(QStringLiteral("profileSelectorPanel"));
    auto *panelLayout = new QVBoxLayout(panel_);
    panelLayout->setContentsMargins(0, 0, 0, 8);
    panelLayout->setSpacing(0);

    auto *shadow = new QGraphicsDropShadowEffect(panel_);
    shadow->setBlurRadius(40);
    shadow->setOffset(0, 12);
    shadow->setColor(QColor(0, 0, 0, 75));
    panel_->setGraphicsEffect(shadow);
    auto *bar = new QFrame(panel_);
    bar->setObjectName(QStringLiteral("searchBar"));
    bar->setFixedHeight(56);
    auto *row = new QHBoxLayout(bar);
    row->setContentsMargins(18, 0, 16, 0);
    row->setSpacing(10);
    auto *lens = new QLabel(bar);
    lens->setPixmap(makeIcon(IconType::Search, theme().textSecondary, 22).pixmap(22));
    row->addWidget(lens);
    search_ = new QLineEdit(bar);
    search_->setObjectName(QStringLiteral("profileSelectorSearch"));
    search_->setPlaceholderText(QStringLiteral("搜索主机、文件夹或地址"));
    search_->setClearButtonEnabled(false);
    row->addWidget(search_, 1);
    auto *escape = new QLabel(QStringLiteral("Esc"), bar);
    escape->setProperty("role", "keycap");
    row->addWidget(escape, 0, Qt::AlignVCenter);
    panelLayout->addWidget(bar);

    list_ = new QListWidget(panel_);
    list_->setObjectName(QStringLiteral("profileSelectorList"));
    list_->setFocusPolicy(Qt::NoFocus);
    list_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    list_->setSelectionMode(QAbstractItemView::SingleSelection);
    list_->setMouseTracking(true);
    list_->setUniformItemSizes(false);
    list_->setItemDelegate(new ProfileSelectorDelegate(list_));
    panelLayout->addWidget(list_);

    const Theme &t = theme();
    const QString style = QStringLiteral(
        "QDialog#profileSelectorDialog { background: transparent; }\n"
        "QFrame#profileSelectorPanel { background: %1; border: 1px solid %2; border-radius: 14px; }\n"
        "QFrame#searchBar { border: none; border-bottom: 1px solid %3; }\n"
        "QLineEdit#profileSelectorSearch { background: transparent; border: none;"
        " padding: 0; font-size: 15px; color: %4; }\n"
        "QListWidget#profileSelectorList { background: transparent; border: none; border-radius: 0; padding: 6px; }\n"
        "QListWidget#profileSelectorList::item { background: transparent; border: none; padding: 0; }\n")
        .arg(t.panelBg.name(), t.borderStrong.name(), t.border.name(), t.textPrimary.name());
    setStyleSheet(style);
    QPalette pal = search_->palette();
    pal.setColor(QPalette::PlaceholderText, t.textMuted);
    search_->setPalette(pal);

    connect(search_, &QLineEdit::textChanged, this,
            [this](const QString &text) { rebuild(text.trimmed()); });
    connect(list_, &QListWidget::itemClicked, this,
            [this](QListWidgetItem *item) {
                if (item)
                    activateRow(list_->row(item));
            });

    search_->installEventFilter(this);

    revealAnimation_ = new QVariantAnimation(this);
    revealAnimation_->setDuration(300);
    revealAnimation_->setEasingCurve(QEasingCurve::OutCubic);
    revealAnimation_->setStartValue(0.0);
    revealAnimation_->setEndValue(1.0);
    connect(revealAnimation_, &QVariantAnimation::valueChanged, this,
            [this](const QVariant &value) {
                revealProgress_ = value.toReal();
                positionPanel();
                update();
            });

    rebuild(QString());
}

void ProfileSelectorDialog::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    const Theme &t = theme();
    if (!backdrop_.isNull()) {
        painter.drawPixmap(rect(), backdrop_, backdrop_.rect());
    }
    const int dim = t.light ? 70 : 120;
    painter.fillRect(rect(), QColor(0, 0, 0, qRound(dim * revealProgress_)));
}

void ProfileSelectorDialog::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);
    if (!sized_) {
        sized_ = true;
        QWidget *host = anchor_ ? anchor_.data() : parentWidget();
        QWidget *window = host ? host->window() : nullptr;
        if (window && window->isVisible()) {
            backdrop_ = window->grab();
            const QRect target = window->geometry();
            setGeometry(target);
        }
        updatePanelSize();
        QTimer::singleShot(0, search_, [this]() { search_->setFocus(); });
    }
    revealProgress_ = 0.0;
    positionPanel();
    if (revealAnimation_)
        revealAnimation_->start();
}

void ProfileSelectorDialog::resizeEvent(QResizeEvent *event)
{
    QDialog::resizeEvent(event);
    positionPanel();
}

void ProfileSelectorDialog::mousePressEvent(QMouseEvent *event)
{
    if (panel_ && !panel_->geometry().contains(mapFromGlobal(mouseGlobalPosition(event)))) {
        reject();
        return;
    }
    QDialog::mousePressEvent(event);
}

void ProfileSelectorDialog::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Escape) {
        reject();
        return;
    }
    QDialog::keyPressEvent(event);
}

bool ProfileSelectorDialog::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == search_ && event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        switch (key->key()) {
        case Qt::Key_Down:
            moveSelection(1);
            return true;
        case Qt::Key_Up:
            moveSelection(-1);
            return true;
        case Qt::Key_PageDown:
            moveSelection(8);
            return true;
        case Qt::Key_PageUp:
            moveSelection(-8);
            return true;
        case Qt::Key_Return:
        case Qt::Key_Enter:
            activateCurrent();
            return true;
        case Qt::Key_Space:
            if (search_->text().isEmpty()) {
                const QListWidgetItem *item = list_->currentItem();
                if (item && item->data(Role::KindRole).toInt() == FolderRow) {
                    toggleFolder(item->data(Role::FolderPathRole).toString());
                    return true;
                }
            }
            break;
        case Qt::Key_Right: {
            const QListWidgetItem *item = list_->currentItem();
            if (item && item->data(Role::KindRole).toInt() == FolderRow
                && !item->data(Role::ExpandedRole).toBool()
                && search_->text().trimmed().isEmpty()) {
                setFolderExpanded(item->data(Role::FolderPathRole).toString(), true);
                return true;
            }
            break;
        }
        case Qt::Key_Left: {
            const QListWidgetItem *item = list_->currentItem();
            if (item && search_->text().trimmed().isEmpty()) {
                const int kind = item->data(Role::KindRole).toInt();
                const QString folderKey = item->data(Role::FolderPathRole).toString();
                if (kind == FolderRow && item->data(Role::ExpandedRole).toBool()) {
                    setFolderExpanded(folderKey, false);
                    return true;
                }
                const QString parentKey =
                    (kind == FolderRow) ? parentFolderKeyOf(folderKey) : folderKey;
                if (!parentKey.isEmpty()) {
                    const int parentRow = findFolderRow(parentKey);
                    if (parentRow >= 0) {
                        list_->setCurrentRow(parentRow);
                        list_->scrollToItem(list_->currentItem());
                        return true;
                    }
                }
            }
            break;
        }
        case Qt::Key_Escape:
            reject();
            return true;
        default:
            break;
        }
    }
    return QDialog::eventFilter(watched, event);
}

int ProfileSelectorDialog::firstSelectableRow(int start, int step) const
{
    if (list_->count() == 0)
        return -1;
    int row = start;
    if (row < 0)
        row = step > 0 ? 0 : list_->count() - 1;
    for (int i = 0; i < list_->count(); ++i) {
        const int candidate = row;
        if (candidate >= 0 && candidate < list_->count()) {
            const auto *item = list_->item(candidate);
            if (item && (item->flags() & Qt::ItemIsSelectable))
                return candidate;
        }
        row += step;
        if (row < 0)
            row = list_->count() - 1;
        else if (row >= list_->count())
            row = 0;
    }
    return -1;
}

void ProfileSelectorDialog::addGroup(const QString &title, const QVector<SshProfile> &profiles,
                                     const QString &filter, ItemKind rowKind, int depth)
{
    if (profiles.isEmpty())
        return;
    if (!title.isEmpty()) {
        auto *header = new QListWidgetItem(title, list_);
        header->setData(Role::KindRole, GroupHeader);
        header->setFlags(Qt::ItemIsEnabled);
        header->setSizeHint(QSize(0, 32));
    }
    for (const SshProfile &profile : profiles) {
        if (!profileMatches(profile, filter))
            continue;
        auto *item = new QListWidgetItem(profile.name, list_);
        item->setData(Role::KindRole, rowKind);
        item->setData(Role::ProfileIdRole, profile.id);
        item->setData(Role::DescriptionRole, profileDescription(profile));
        item->setData(Role::SearchTextRole,
                      profile.name + QLatin1Char(' ') + profile.group + QLatin1Char(' ')
                          + profileDescription(profile));
        item->setData(Role::DepthRole, depth);
        const QString normalized = ConfigStore::normalizedProfileGroup(profile.group);
        item->setData(Role::FolderPathRole,
                      normalized.isEmpty() ? kUngroupedFolderKey : normalized.toCaseFolded());
        item->setToolTip(profileDescription(profile));
        item->setSizeHint(QSize(0, 56));
    }
}

void ProfileSelectorDialog::addFolderRow(const QString &title, const QString &folderKey,
                                         int depth, bool expanded, int childCount)
{
    auto *item = new QListWidgetItem(title, list_);
    item->setData(Role::KindRole, FolderRow);
    item->setData(Role::FolderPathRole, folderKey);
    item->setData(Role::DepthRole, depth);
    item->setData(Role::ExpandedRole, expanded);
    item->setData(Role::ChildCountRole, childCount);
    item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    item->setSizeHint(QSize(0, 36));
}

int ProfileSelectorDialog::findFolderRow(const QString &folderKey) const
{
    for (int i = 0; i < list_->count(); ++i) {
        const QListWidgetItem *item = list_->item(i);
        if (item && item->data(Role::KindRole).toInt() == FolderRow
            && item->data(Role::FolderPathRole).toString() == folderKey) {
            return i;
        }
    }
    return -1;
}

void ProfileSelectorDialog::setFolderExpanded(const QString &folderKey, bool expanded)
{
    if (folderKey.isEmpty())
        return;
    if (expanded)
        collapsedFolders_.remove(folderKey);
    else
        collapsedFolders_.insert(folderKey);
    persistedCollapsedFolders() = collapsedFolders_;
    rebuild(search_->text().trimmed(), folderKey);
}

void ProfileSelectorDialog::toggleFolder(const QString &folderKey)
{
    setFolderExpanded(folderKey, collapsedFolders_.contains(folderKey));
}

void ProfileSelectorDialog::addAction(ItemKind kind, const QString &title,
                                      const QString &searchText)
{
    auto *item = new QListWidgetItem(title, list_);
    item->setData(Role::KindRole, kind);
    item->setData(Role::SearchTextRole, searchText);
    item->setSizeHint(QSize(0, 42));
}

void ProfileSelectorDialog::rebuild(const QString &filter,
                                    const QString &selectFolderKey,
                                    const QString &selectProfileId)
{
    list_->clear();
    const QString needle = filter.trimmed();
    const bool searching = !needle.isEmpty();

    auto addMatches = [this, &needle](const QString &title, const QVector<SshProfile> &profiles,
                                      int depth = 0) {
        QVector<SshProfile> matches;
        for (const SshProfile &profile : profiles) {
            if (profileMatches(profile, needle))
                matches.append(profile);
        }
        addGroup(title, matches, needle, ProfileRow, depth);
    };

    QVector<SshProfile> recentMatches;
    for (const QString &id : recentProfileIds_) {
        const auto it = std::find_if(
            profiles_.cbegin(), profiles_.cend(),
            [&id](const SshProfile &profile) { return profile.id == id; });
        if (it != profiles_.cend() && profileMatches(*it, needle))
            recentMatches.append(*it);
    }
    if (!recentMatches.isEmpty()) {
        addGroup(QStringLiteral("最近连接"), recentMatches, needle, RecentProfileRow);
        if (needle.isEmpty()) {
            addAction(ClearRecentRow, QStringLiteral("清除最近连接"),
                      QStringLiteral("清除最近连接 clear recent"));
        }
    }

    if (groups_.isEmpty()) {
        addMatches(QString(), profiles_);
    } else {
        FolderTreeNode root;
        QVector<SshProfile> ungrouped;
        for (const SshProfile &profile : profiles_) {
            if (!profileMatches(profile, needle))
                continue;
            const QStringList segments = ConfigStore::profileGroupSegments(profile.group);
            if (segments.isEmpty()) {
                ungrouped.append(profile);
                continue;
            }
            FolderTreeNode *node = &root;
            QString keyPrefix;
            for (const QString &segment : segments) {
                const QString lower = segment.toCaseFolded();
                keyPrefix = keyPrefix.isEmpty() ? lower : keyPrefix + QLatin1Char('/') + lower;
                auto &child = node->children[lower];
                if (!child) {
                    child = std::make_unique<FolderTreeNode>();
                    child->name = segment;
                    child->key = keyPrefix;
                }
                node = child.get();
            }
            node->profiles.append(profile);
        }
        root.computeCounts();

        if (!root.children.empty() || !ungrouped.isEmpty()) {
            auto *section = new QListWidgetItem(QStringLiteral("主机目录"), list_);
            section->setData(Role::KindRole, GroupHeader);
            section->setFlags(Qt::ItemIsEnabled);
            section->setSizeHint(QSize(0, 32));
        }

        std::function<void(const FolderTreeNode &, int)> emitNode;
        emitNode = [&](const FolderTreeNode &node, int depth) {
            const bool expanded = searching || !collapsedFolders_.contains(node.key);
            addFolderRow(node.name, node.key, depth, expanded, node.totalCount);
            if (!expanded)
                return;
            for (auto it = node.children.cbegin(); it != node.children.cend(); ++it)
                emitNode(*it->second, depth + 1);
            addGroup(QString(), node.profiles, needle, ProfileRow, depth + 1);
        };
        for (auto it = root.children.cbegin(); it != root.children.cend(); ++it)
            emitNode(*it->second, 0);

        if (!ungrouped.isEmpty()) {
            const bool expanded = searching || !collapsedFolders_.contains(kUngroupedFolderKey);
            addFolderRow(QStringLiteral("未分组"), kUngroupedFolderKey, 0,
                         expanded, ungrouped.size());
            if (expanded)
                addGroup(QString(), ungrouped, needle, ProfileRow, 1);
        }
    }

    int profileRows = 0;
    for (int i = 0; i < list_->count(); ++i) {
        const int kind = list_->item(i)->data(Role::KindRole).toInt();
        if (kind == ProfileRow || kind == RecentProfileRow || kind == FolderRow)
            ++profileRows;
    }

    if (profiles_.isEmpty() && needle.isEmpty()) {
        auto *empty = new QListWidgetItem(QStringLiteral("尚未配置 SSH 主机"), list_);
        empty->setData(Role::KindRole, EmptyRow);
        empty->setFlags(Qt::ItemIsEnabled);
        empty->setSizeHint(QSize(0, 48));
    }

    bool separatorAdded = false;
    auto appendAction = [this, &separatorAdded, profileRows](ItemKind kind,
                                                             const QString &title,
                                                             const QString &searchText) {
        if (profileRows > 0 && !separatorAdded) {
            auto *sep = new QListWidgetItem(list_);
            sep->setData(Role::KindRole, SeparatorRow);
            sep->setFlags(Qt::ItemIsEnabled);
            sep->setSizeHint(QSize(0, 12));
            separatorAdded = true;
        }
        addAction(kind, title, searchText);
    };

    const QString createText = QStringLiteral("新建 SSH 主机");
    const QString createSearch = QStringLiteral("新建 SSH 主机 new profile ssh");
    const QString quickText = QStringLiteral("快速连接");
    const QString quickSearch = QStringLiteral("快速连接 quick connect ssh user@host ssh://");
    if (needle.isEmpty() || quickSearch.contains(needle, Qt::CaseInsensitive))
        appendAction(QuickConnectRow, quickText, quickSearch);
    const QString tunnelText = QStringLiteral("SSH 隧道");
    const QString tunnelSearch = QStringLiteral("SSH 隧道 tunnel forward -L -R -D");
    if (needle.isEmpty() || tunnelSearch.contains(needle, Qt::CaseInsensitive))
        appendAction(TunnelRow, tunnelText, tunnelSearch);

    if (needle.isEmpty() || createSearch.contains(needle, Qt::CaseInsensitive))
        appendAction(CreateRow, createText, createSearch);

    const QString manageText = QStringLiteral("管理 SSH 主机");
    const QString manageSearch = QStringLiteral("管理 SSH 主机 manage profiles settings");
    if (needle.isEmpty() || manageSearch.contains(needle, Qt::CaseInsensitive))
        appendAction(ManageRow, manageText, manageSearch);

    if (list_->count() == 0) {
        auto *empty = new QListWidgetItem(QStringLiteral("没有匹配的主机或操作"), list_);
        empty->setData(Role::KindRole, EmptyRow);
        empty->setFlags(Qt::ItemIsEnabled);
        empty->setSizeHint(QSize(0, 48));
    }

    int restoreRow = -1;
    if (!selectFolderKey.isEmpty()) {
        restoreRow = findFolderRow(selectFolderKey);
    } else if (!selectProfileId.isEmpty()) {
        for (int i = 0; i < list_->count(); ++i) {
            const auto *item = list_->item(i);
            if (item && item->data(Role::ProfileIdRole).toString() == selectProfileId) {
                restoreRow = i;
                break;
            }
        }
    }
    const int targetRow = restoreRow >= 0 ? restoreRow : firstSelectableRow(0, 1);
    if (targetRow >= 0) {
        list_->setCurrentRow(targetRow);
        list_->scrollToItem(list_->currentItem());
    }
    updatePanelSize();
}

void ProfileSelectorDialog::updatePanelSize()
{
    if (!list_ || !panel_)
        return;
    int rowsHeight = 0;
    for (int i = 0; i < list_->count(); ++i)
        rowsHeight += list_->item(i)->sizeHint().height();
    QWidget *host = anchor_ ? anchor_.data() : parentWidget();
    QWidget *window = host ? host->window() : nullptr;
    const int available = window ? qMax(240, window->height() - 140) : 520;
    const int listHeight = qBound(80, rowsHeight + 12, qMin(available, 500));
    list_->setFixedHeight(listHeight);
    const int width = window ? qBound(360, window->width() - 60, 560) : 560;
    panel_->setFixedWidth(width);
    panel_->setFixedHeight(listHeight + 56 + 10);
    positionPanel();
}

void ProfileSelectorDialog::positionPanel()
{
    if (!panel_)
        return;
    const qreal offset = -kSelectorRevealOffset * (1.0 - revealProgress_);
    const int x = (width() - panel_->width()) / 2;
    const int y = qRound((height() - panel_->height()) / 2.0 + offset);
    panel_->move(x, y);
}

void ProfileSelectorDialog::moveSelection(int delta)
{
    if (list_->count() == 0)
        return;
    int row = list_->currentRow();
    if (row < 0)
        row = firstSelectableRow(0, delta > 0 ? 1 : -1);
    else {
        const int start = row + (delta > 0 ? 1 : -1);
        row = firstSelectableRow(start, delta > 0 ? 1 : -1);
    }
    if (row >= 0) {
        list_->setCurrentRow(row);
        list_->scrollToItem(list_->currentItem());
    }
}

void ProfileSelectorDialog::activateCurrent()
{
    const int row = list_->currentRow();
    if (row < 0)
        return;
    activateRow(row);
}

void ProfileSelectorDialog::activateRow(int row)
{
    if (row < 0 || row >= list_->count())
        return;
    const QListWidgetItem *item = list_->item(row);
    if (!item || !(item->flags() & Qt::ItemIsSelectable))
        return;
    const int kind = item->data(Role::KindRole).toInt();
    if (kind == FolderRow) {
        if (search_->text().trimmed().isEmpty())
            toggleFolder(item->data(Role::FolderPathRole).toString());
        return;
    }
    if (kind == ProfileRow || kind == RecentProfileRow) {
        choice_ = Choice::Profile;
        profileId_ = item->data(Role::ProfileIdRole).toString();
        accept();
    } else if (kind == CreateRow) {
        choice_ = Choice::CreateProfile;
        accept();
    } else if (kind == ManageRow) {
        choice_ = Choice::ManageProfiles;
        accept();
    } else if (kind == QuickConnectRow) {
        choice_ = Choice::QuickConnect;
        accept();
    } else if (kind == TunnelRow) {
        choice_ = Choice::Tunnels;
        accept();
    } else if (kind == ClearRecentRow) {
        choice_ = Choice::ClearRecent;
        accept();
    }
}

} // namespace zerminal
