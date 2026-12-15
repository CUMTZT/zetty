#include "ui/ProfileSelectorDialog.h"
#include "core/QtCompat.h"

#include "core/ConfigStore.h"
#include "ui/IconPainter.h"
#include "ui/Theme.h"

#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace zerminal {

namespace {

enum Role {
    KindRole = Qt::UserRole,
    ProfileIdRole,
    GroupRole,
    DescriptionRole,
    SearchTextRole,
};

QString profileDescription(const SshProfile &profile)
{
    QString address = profile.user.isEmpty()
        ? profile.host
        : profile.user + QLatin1Char('@') + profile.host;
    if (profile.port != 22)
        address += QLatin1Char(':') + QString::number(profile.port);
    if (ConfigStore::normalizedSshBackend(profile.backend) == QLatin1String("builtin"))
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
        case 0: return QSize(0, 36);
        case 1: return QSize(0, 44);
        case 2:
        case 3: return QSize(0, 42);
        case 4: return QSize(0, 12);
        case 5: return QSize(0, 48);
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
            QFont font = uiFont(12, QFont::DemiBold);
            painter->setFont(font);
            painter->setPen(t.textMuted);
            const QRectF textRect = option.rect.adjusted(14, 0, -14, 0);
            painter->drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, text);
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

        const QIcon icon = index.data(Qt::DecorationRole).value<QIcon>();
        const QRectF iconRect(row.left() + 10.0, row.center().y() - 8.0, 16.0, 16.0);
        if (!icon.isNull())
            icon.paint(painter, iconRect.toRect(), Qt::AlignCenter);

        const QString title = index.data(Qt::DisplayRole).toString();
        const QString description = index.data(Role::DescriptionRole).toString();
        const int textLeft = static_cast<int>(row.left()) + 36;
        const int right = static_cast<int>(row.right()) - 10 - (selected ? 66 : 0);
        const qreal baselineCenter = row.center().y();
        const QFont titleFont = uiFont(kind == 1 ? 13 : 13, kind == 1 ? QFont::Normal : QFont::Medium);
        const QFont descFont = uiFont(12);

        QFontMetrics titleMetrics(titleFont);
        QFontMetrics descMetrics(descFont);
        const int available = qMax(80, right - textLeft);
        const int titleNatural = titleMetrics.horizontalAdvance(title);
        const int descNatural = description.isEmpty() ? 0 : descMetrics.horizontalAdvance(description);
        const int gap = description.isEmpty() ? 0 : 12;
        int titleWidth = available;
        int descWidth = 0;
        if (!description.isEmpty()) {
            // Always reserve the complete title first; descriptions are
            // secondary and can be elided when the row is tight.
            const int titleRequired = qMax(80, titleNatural + 20);
            if (titleRequired + gap + descNatural <= available) {
                titleWidth = titleRequired;
                descWidth = descNatural;
            } else {
                titleWidth = qMin(available, titleRequired);
                descWidth = qMax(0, available - gap - titleWidth);
                if (descWidth < 60) {
                    descWidth = qMin(60, descNatural);
                    titleWidth = qMax(40, available - gap - descWidth);
                }
            }
        }
        const QRectF descRect(right - descWidth, row.top(), descWidth, row.height());

        painter->setFont(titleFont);
        painter->setPen(enabled ? t.textPrimary : t.textMuted);
        const QString elidedTitle = titleMetrics.elidedText(title, Qt::ElideRight, titleWidth);
        painter->drawText(QRectF(textLeft, row.top(), titleWidth, row.height()),
                          Qt::AlignLeft | Qt::AlignVCenter, elidedTitle);

        if (!description.isEmpty()) {
            painter->setFont(descFont);
            painter->setPen(t.textSecondary);
            const QString elidedDesc = descMetrics.elidedText(description, Qt::ElideRight, descWidth);
            painter->drawText(descRect, Qt::AlignRight | Qt::AlignVCenter, elidedDesc);
        }

        if (selected) {
            const QFont keyFont = uiFont(10, QFont::DemiBold);
            const QString key = QStringLiteral("ENTER");
            painter->setFont(keyFont);
            const QRectF badge(row.right() - 58, row.center().y() - 10, 48, 20);
            painter->setPen(QPen(t.borderStrong, 1.0));
            painter->setBrush(t.panelBg);
            painter->drawRoundedRect(badge, 5.0, 5.0);
            painter->setPen(t.textSecondary);
            painter->drawText(badge, Qt::AlignCenter, key);
        }

        painter->restore();
    }
};

} // namespace

ProfileSelectorDialog::ProfileSelectorDialog(const QVector<SshProfile> &profiles, QWidget *parent)
    : QDialog(parent)
    , profiles_(profiles)
    , groups_(ConfigStore::profileGroupNames(profiles))
{
    setObjectName(QStringLiteral("profileSelectorDialog"));
    setWindowTitle(QStringLiteral("配置与连接"));
    setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
    setModal(true);

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    outer->addStretch(1);

    auto *center = new QHBoxLayout;
    center->setContentsMargins(0, 0, 0, 0);
    center->addStretch(1);

    panel_ = new QFrame(this);
    panel_->setObjectName(QStringLiteral("profileSelectorPanel"));
    auto *panelLayout = new QVBoxLayout(panel_);
    panelLayout->setContentsMargins(0, 0, 0, 8);
    panelLayout->setSpacing(0);

    search_ = new QLineEdit(panel_);
    search_->setObjectName(QStringLiteral("profileSelectorSearch"));
    search_->setPlaceholderText(QStringLiteral("选择配置或搜索 SSH 主机…"));
    search_->setClearButtonEnabled(false);
    panelLayout->addWidget(search_);

    list_ = new QListWidget(panel_);
    list_->setObjectName(QStringLiteral("profileSelectorList"));
    list_->setFocusPolicy(Qt::NoFocus);
    list_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    list_->setSelectionMode(QAbstractItemView::SingleSelection);
    list_->setMouseTracking(true);
    list_->setUniformItemSizes(false);
    list_->setItemDelegate(new ProfileSelectorDelegate(list_));
    panelLayout->addWidget(list_);

    center->addWidget(panel_);
    center->addStretch(1);
    outer->addLayout(center);
    outer->addStretch(1);

    const Theme &t = theme();
    const QString style = QStringLiteral(
        "QDialog#profileSelectorDialog { background: transparent; }\n"
        "QFrame#profileSelectorPanel { background: %1; border: 1px solid %2; border-radius: 10px; }\n"
        "QLineEdit#profileSelectorSearch { background: transparent; border: none; border-bottom: 1px solid %3;"
        " border-radius: 0; padding: 14px 16px; font-size: 16px; color: %4; }\n"
        "QLineEdit#profileSelectorSearch:focus { border: none; border-bottom: 1px solid %5; }\n"
        "QListWidget#profileSelectorList { background: transparent; border: none; border-radius: 0; padding: 6px; }\n"
        "QListWidget#profileSelectorList::item { background: transparent; border: none; padding: 0; }\n")
        .arg(t.panelBg.name(), t.border.name(), t.border.name(), t.textPrimary.name(),
             t.accent.name());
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
    rebuild(QString());
}

void ProfileSelectorDialog::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    const Theme &t = theme();
    if (!backdrop_.isNull()) {
        painter.drawPixmap(rect(), backdrop_, backdrop_.rect());
    }
    painter.fillRect(rect(), QColor(0, 0, 0, t.light ? 70 : 120));
}

void ProfileSelectorDialog::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);
    if (!sized_) {
        sized_ = true;
        if (QWidget *p = parentWidget()) {
            backdrop_ = p->window()->grab();
            QRect target = p->window()->frameGeometry();
            setGeometry(target);
        }
        updatePanelSize();
        QTimer::singleShot(0, search_, [this]() { search_->setFocus(); });
    }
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
                                     const QString &filter)
{
    if (profiles.isEmpty())
        return;
    if (!title.isEmpty()) {
        auto *header = new QListWidgetItem(title, list_);
        header->setData(Role::KindRole, GroupHeader);
        header->setFlags(Qt::ItemIsEnabled);
        header->setSizeHint(QSize(0, 36));
    }
    const QColor iconColor = theme().textSecondary;
    for (const SshProfile &profile : profiles) {
        if (!profileMatches(profile, filter))
            continue;
        auto *item = new QListWidgetItem(profile.name, list_);
        item->setData(Role::KindRole, ProfileRow);
        item->setData(Role::ProfileIdRole, profile.id);
        item->setData(Role::DescriptionRole, profileDescription(profile));
        item->setData(Role::SearchTextRole,
                      profile.name + QLatin1Char(' ') + profile.group + QLatin1Char(' ')
                          + profileDescription(profile));
        item->setIcon(makeIcon(IconType::Server, iconColor, 18));
        item->setSizeHint(QSize(0, 44));
    }
}

void ProfileSelectorDialog::addAction(ItemKind kind, const QString &title,
                                      const QString &searchText)
{
    auto *item = new QListWidgetItem(title, list_);
    item->setData(Role::KindRole, kind);
    item->setData(Role::SearchTextRole, searchText);
    item->setIcon(makeIcon(kind == CreateRow ? IconType::Plus : IconType::Settings,
                           theme().textSecondary, 18));
    item->setSizeHint(QSize(0, 42));
}

void ProfileSelectorDialog::rebuild(const QString &filter)
{
    list_->clear();
    const QString needle = filter.trimmed();

    auto addMatches = [this, &needle](const QString &title, const QVector<SshProfile> &profiles) {
        QVector<SshProfile> matches;
        for (const SshProfile &profile : profiles) {
            if (profileMatches(profile, needle))
                matches.append(profile);
        }
        addGroup(title, matches, needle);
    };

    if (groups_.isEmpty()) {
        addMatches(QString(), profiles_);
    } else {
        for (const QString &group : groups_) {
            QVector<SshProfile> groupProfiles;
            for (const SshProfile &profile : profiles_) {
                if (profile.group.compare(group, Qt::CaseInsensitive) == 0)
                    groupProfiles.append(profile);
            }
            addMatches(group, groupProfiles);
        }
        QVector<SshProfile> ungrouped;
        for (const SshProfile &profile : profiles_) {
            if (profile.group.trimmed().isEmpty())
                ungrouped.append(profile);
        }
        if (!ungrouped.isEmpty())
            addMatches(QStringLiteral("未分组"), ungrouped);
    }

    int profileRows = 0;
    for (int i = 0; i < list_->count(); ++i) {
        if (list_->item(i)->data(Role::KindRole).toInt() == ProfileRow)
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

    const QString createText = QStringLiteral("新建 SSH 主机…");
    const QString createSearch = QStringLiteral("新建 SSH 主机 new profile ssh");
    if (needle.isEmpty() || createSearch.contains(needle, Qt::CaseInsensitive))
        appendAction(CreateRow, createText, createSearch);

    const QString manageText = QStringLiteral("管理 SSH 主机…");
    const QString manageSearch = QStringLiteral("管理 SSH 主机 manage profiles settings");
    if (needle.isEmpty() || manageSearch.contains(needle, Qt::CaseInsensitive))
        appendAction(ManageRow, manageText, manageSearch);

    if (list_->count() == 0) {
        auto *empty = new QListWidgetItem(QStringLiteral("没有匹配的主机或操作"), list_);
        empty->setData(Role::KindRole, EmptyRow);
        empty->setFlags(Qt::ItemIsEnabled);
        empty->setSizeHint(QSize(0, 48));
    }

    const int first = firstSelectableRow(0, 1);
    if (first >= 0)
        list_->setCurrentRow(first);
    updatePanelSize();
}

void ProfileSelectorDialog::updatePanelSize()
{
    if (!list_ || !panel_)
        return;
    int rowsHeight = 0;
    for (int i = 0; i < list_->count(); ++i)
        rowsHeight += list_->item(i)->sizeHint().height();
    const int available = parentWidget() ? qMax(240, parentWidget()->height() - 140) : 520;
    const int listHeight = qBound(80, rowsHeight + 12, qMin(available, 500));
    list_->setFixedHeight(listHeight);
    const int width = parentWidget() ? qBound(360, parentWidget()->width() - 60, 560) : 560;
    panel_->setFixedWidth(width);
    panel_->setFixedHeight(listHeight + 54 + 8);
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
    if (kind == ProfileRow) {
        choice_ = Choice::Profile;
        profileId_ = item->data(Role::ProfileIdRole).toString();
        accept();
    } else if (kind == CreateRow) {
        choice_ = Choice::CreateProfile;
        accept();
    } else if (kind == ManageRow) {
        choice_ = Choice::ManageProfiles;
        accept();
    }
}

} // namespace zerminal
