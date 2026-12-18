#include "ui/ZTabBar.h"
#include "core/QtCompat.h"

#include "ui/IconPainter.h"
#include "ui/Theme.h"

#include <QApplication>
#include <QContextMenuEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QTimer>
#include <QWheelEvent>

#include <cmath>

namespace zerminal {

namespace {

constexpr qreal kTabHeight = 32.0;
constexpr qreal kTabGap = 4.0;
constexpr qreal kCloseSize = 22.0;

class TabDragGhost : public QWidget {
public:
    explicit TabDragGhost(const QPixmap &pixmap, QWidget *owner)
        : QWidget(owner, Qt::ToolTip | Qt::FramelessWindowHint
                              | Qt::WindowTransparentForInput
                              | Qt::WindowDoesNotAcceptFocus)
        , pixmap_(pixmap)
    {
        setObjectName(QStringLiteral("tabDragGhost"));
        setAttribute(Qt::WA_ShowWithoutActivating);
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
        const qreal ratio = pixmap_.devicePixelRatio();
        setFixedSize(qRound(pixmap_.width() / ratio), qRound(pixmap_.height() / ratio));
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setOpacity(0.88);
        painter.drawPixmap(0, 0, pixmap_);
    }

private:
    QPixmap pixmap_;
};

} // namespace

ZTabBar::ZTabBar(QWidget *parent)
    : QWidget(parent)
{
    setMouseTracking(true);
    setFocusPolicy(Qt::NoFocus);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    setFixedHeight(46);
    tabDragScrollTimer_ = new QTimer(this);
    tabDragScrollTimer_->setInterval(40);
    connect(tabDragScrollTimer_, &QTimer::timeout, this, [this]() {
        if (!tabDragging_ || entries_.isEmpty())
            return;
        const qreal overflow = qMax<qreal>(0.0, totalWidth_ - width());
        qreal next = scrollOffset_;
        if (tabDragScrollDirection_ < 0)
            next = qMax<qreal>(0.0, scrollOffset_ - 16.0);
        else if (tabDragScrollDirection_ > 0)
            next = qMin(overflow, scrollOffset_ + 16.0);
        if (qFuzzyCompare(next + 1.0, scrollOffset_ + 1.0)) {
            tabDragScrollTimer_->stop();
            tabDragScrollDirection_ = 0;
            return;
        }
        scrollOffset_ = next;
        tabDropIndex_ = dropIndexAt(tabDragLocalPos_);
        update();
    });
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            [this]() { update(); });
}

QRectF ZTabBar::tabVisualRect(const Entry &entry) const
{
    return entry.rect.translated(-scrollOffset_, 0);
}

void ZTabBar::setTabs(const QVector<TabInfo> &tabs, int current)
{
    clearTabDrag();
    entries_.clear();
    entries_.reserve(tabs.size());
    for (const TabInfo &info : tabs) {
        Entry e;
        e.info = info;
        entries_.append(e);
    }
    current_ = entries_.isEmpty() ? -1 : qBound(0, current, entries_.size() - 1);
    hover_ = -1;
    closeHover_ = false;
    relayout();
    ensureCurrentVisible();
    updateGeometry();
    update();
}

void ZTabBar::setCurrentIndex(int index)
{
    if (entries_.isEmpty()) {
        current_ = -1;
        update();
        return;
    }
    index = qBound(0, index, entries_.size() - 1);
    if (current_ == index) {
        update();
        return;
    }
    current_ = index;
    ensureCurrentVisible();
    update();
}

void ZTabBar::updateTab(int index, const TabInfo &info)
{
    if (index < 0 || index >= entries_.size())
        return;
    entries_[index].info = info;
    relayout();
    ensureCurrentVisible();
    updateGeometry();
    update();
}

void ZTabBar::relayout()
{
    const QFontMetricsF metrics(uiFont(13, QFont::Medium));
    const qreal top = (height() - kTabHeight) / 2.0;
    qreal tabWidth = 132.0;
    for (const Entry &entry : entries_) {
        const qreal textWidth = metrics.horizontalAdvance(entry.info.title);
        tabWidth = qMax(tabWidth, qBound<qreal>(132.0, std::ceil(textWidth) + 72.0, 242.0));
    }
    qreal x = 0;
    for (Entry &entry : entries_) {
        entry.rect = QRectF(x, top, tabWidth, kTabHeight);
        entry.closeRect = QRectF(x + tabWidth - kCloseSize - 5.0,
                                 top + (kTabHeight - kCloseSize) / 2.0,
                                 kCloseSize, kCloseSize);
        x += tabWidth + kTabGap;
    }
    totalWidth_ = entries_.isEmpty() ? 0 : x - kTabGap;
    clampScroll();
}

QSize ZTabBar::sizeHint() const
{
    return QSize(entries_.isEmpty() ? 0 : qMax(120, qRound(totalWidth_)), height());
}

void ZTabBar::clampScroll()
{
    const qreal overflow = qMax<qreal>(0.0, totalWidth_ - width());
    scrollOffset_ = qBound<qreal>(0.0, scrollOffset_, overflow);
}

void ZTabBar::ensureCurrentVisible()
{
    if (current_ < 0 || current_ >= entries_.size())
        return;
    const qreal left = entries_[current_].rect.left() - scrollOffset_;
    const qreal right = entries_[current_].rect.right() - scrollOffset_;
    if (left < 0)
        scrollOffset_ += left;
    else if (right > width())
        scrollOffset_ += right - width();
    clampScroll();
}

int ZTabBar::indexAt(const QPointF &pos, bool *onClose) const
{
    if (onClose)
        *onClose = false;
    const QPointF contentPos(pos.x() + scrollOffset_, pos.y());
    for (int i = entries_.size() - 1; i >= 0; --i) {
        if (!entries_[i].rect.contains(contentPos))
            continue;
        if (onClose)
            *onClose = entries_[i].closeRect.contains(contentPos);
        return i;
    }
    return -1;
}

int ZTabBar::dropIndexAt(const QPointF &pos) const
{
    if (entries_.isEmpty())
        return 0;
    const qreal x = pos.x() + scrollOffset_;
    for (int i = 0; i < entries_.size(); ++i) {
        if (x < entries_.at(i).rect.center().x())
            return i;
    }
    return entries_.size();
}

void ZTabBar::paintEvent(QPaintEvent *)
{
    const Theme &t = theme();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setClipRect(rect());
    painter.translate(-scrollOffset_, 0);

    const QFont titleFont = uiFont(13, QFont::Medium);
    const QFontMetricsF titleMetrics(titleFont);
    for (int i = 0; i < entries_.size(); ++i) {
        if (tabDragging_ && i == tabPressIndex_)
            continue;
        const Entry &entry = entries_[i];
        if (!entry.rect.intersects(QRectF(scrollOffset_ - 2, 0, width() + 4, height())))
            continue;
        const bool active = (i == current_);
        const bool hovered = (i == hover_);
        const QRectF tabRect = entry.rect;

        if (active || hovered) {
            painter.setPen(active ? QPen(t.borderStrong, 1) : QPen(Qt::NoPen));
            painter.setBrush(active ? t.activeBg : t.hoverBg);
            painter.drawRoundedRect(tabRect.adjusted(0.5, 0.5, -0.5, -0.5), 7, 7);
        }

        QColor iconColor = active ? t.accent : t.textMuted;
        if (entry.info.status == TabInfo::Starting)
            iconColor = t.warning;
        else if (entry.info.status == TabInfo::Unknown)
            iconColor = t.textMuted;
        else if (entry.info.status == TabInfo::Exited)
            iconColor = t.danger;
        const auto icon = entry.info.kind == TabInfo::Local ? IconType::Terminal : IconType::Server;
        paintIcon(painter, QRectF(tabRect.left() + 10, tabRect.center().y() - 9, 18, 18),
                  icon, iconColor);
        if (entry.info.attention && !active) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(t.accent);
            painter.drawEllipse(QPointF(tabRect.left() + 25.0,
                                        tabRect.center().y() - 8.0),
                                3.0, 3.0);
            painter.setBrush(Qt::NoBrush);
        }
        painter.setFont(titleFont);
        painter.setPen(active ? t.textPrimary : t.textSecondary);
        const qreal titleLeft = tabRect.left() + 35;
        const qreal titleRight = entry.closeRect.left() - 4.0;
        const qreal available = qMax<qreal>(10.0, titleRight - titleLeft);
        const QString elided = titleMetrics.elidedText(entry.info.title, Qt::ElideRight, available);
        const QRectF textRect(titleLeft, tabRect.top(), available, kTabHeight);
        painter.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, elided);

        if (active || hovered) {
            if (hovered && closeHover_) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(t.activeBg);
                painter.drawRoundedRect(entry.closeRect.adjusted(1, 1, -1, -1), 4.0, 4.0);
            }
            const QColor closeColor = hovered && closeHover_ ? t.textPrimary
                                                  : (active ? t.textSecondary : t.textMuted);
            paintIcon(painter, entry.closeRect.adjusted(3, 3, -3, -3), IconType::Close,
                      closeColor, 1.9);
        }
    }
    if (tabDragging_ && tabDropIndex_ >= 0 && !entries_.isEmpty()) {
        const int drop = qBound(0, tabDropIndex_, entries_.size());
        qreal x = 0;
        if (drop <= 0)
            x = entries_.first().rect.left();
        else if (drop >= entries_.size())
            x = entries_.last().rect.right();
        else
            x = (entries_.at(drop - 1).rect.right()
                 + entries_.at(drop).rect.left()) / 2.0;
        painter.setPen(QPen(t.accent, 2.0));
        painter.drawLine(QPointF(x, 7.0), QPointF(x, height() - 7.0));
    }
}

void ZTabBar::updateHover(const QPointF &pos)
{
    bool onClose = false;
    const int index = indexAt(pos, &onClose);
    if (index != hover_ || onClose != closeHover_) {
        hover_ = index;
        closeHover_ = onClose;
        setCursor(index >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
        update();
    }
}

void ZTabBar::beginTabDrag(const QPoint &globalPos)
{
    if (tabPressIndex_ < 0 || tabPressIndex_ >= entries_.size())
        return;
    const QRectF visualRect = tabVisualRect(entries_.at(tabPressIndex_));
    const QPixmap pixmap = grab(visualRect.toAlignedRect());
    if (pixmap.isNull())
        return;
    tabDragging_ = true;
    dragging_ = false;
    tabDragOffset_ = globalPos - mapToGlobal(visualRect.topLeft().toPoint());
    tabDragGhost_ = new TabDragGhost(pixmap, this);
    tabDragGhost_->move(globalPos - tabDragOffset_);
    tabDragGhost_->show();
    setCursor(Qt::ClosedHandCursor);
    update();
}

void ZTabBar::updateTabDragAutoScroll(const QPointF &pos)
{
    tabDragLocalPos_ = pos;
    const qreal edge = 28.0;
    const qreal overflow = qMax<qreal>(0.0, totalWidth_ - width());
    int direction = 0;
    if (pos.x() < edge && scrollOffset_ > 0)
        direction = -1;
    else if (pos.x() > width() - edge && scrollOffset_ < overflow)
        direction = 1;
    tabDragScrollDirection_ = direction;
    if (direction != 0) {
        if (!tabDragScrollTimer_->isActive())
            tabDragScrollTimer_->start();
    } else {
        tabDragScrollTimer_->stop();
    }
}

void ZTabBar::clearTabDrag()
{
    if (tabDragScrollTimer_)
        tabDragScrollTimer_->stop();
    tabDragScrollDirection_ = 0;
    if (tabDragGhost_) {
        tabDragGhost_->hide();
        tabDragGhost_->deleteLater();
        tabDragGhost_ = nullptr;
    }
    tabDragging_ = false;
    tabPressIndex_ = -1;
    tabDropIndex_ = -1;
}

void ZTabBar::mousePressEvent(QMouseEvent *event)
{
    bool onClose = false;
    const int index = indexAt(mouseLocalPosition(event), &onClose);
    if (event->button() == Qt::LeftButton) {
        clearTabDrag();
        dragging_ = false;
        if (index < 0) {
            // Empty tab-strip space belongs to our window chrome. Start the
            // move here instead of relying on mouse-event propagation, which
            // does not reach the parent title bar for accepted child widgets.
            dragging_ = true;
            wasMaximized_ = window()->isMaximized();
            dragOffset_ = mouseGlobalPosition(event) - window()->frameGeometry().topLeft();
            pressGlobal_ = mouseGlobalPosition(event);
            if (window()->width() > 0) {
                pressFraction_ =
                    (mouseGlobalPosition(event).x() - window()->frameGeometry().left())
                    / static_cast<qreal>(window()->width());
            }
            event->accept();
            return;
        }
        if (onClose) {
            emit tabCloseRequested(index);
        } else {
            tabPressIndex_ = index;
            tabDropIndex_ = index;
            tabPressGlobal_ = mouseGlobalPosition(event);
            emit tabSelected(index);
        }
        event->accept();
        return;
    }
    if (event->button() == Qt::MiddleButton && index >= 0) {
        clearTabDrag();
        emit tabCloseRequested(index);
        event->accept();
        return;
    }
    event->ignore();
}

void ZTabBar::mouseMoveEvent(QMouseEvent *event)
{
    if (tabPressIndex_ >= 0 && (event->buttons() & Qt::LeftButton)) {
        if (!tabDragging_
            && (mouseGlobalPosition(event) - tabPressGlobal_).manhattanLength()
                   >= QApplication::startDragDistance()) {
            beginTabDrag(mouseGlobalPosition(event));
        }
        if (tabDragging_) {
            if (tabDragGhost_)
                tabDragGhost_->move(mouseGlobalPosition(event) - tabDragOffset_);
            tabDropIndex_ = dropIndexAt(mouseLocalPosition(event));
            updateTabDragAutoScroll(mouseLocalPosition(event));
            update();
            event->accept();
            return;
        }
    }
    if (dragging_ && (event->buttons() & Qt::LeftButton)) {
        if ((mouseGlobalPosition(event) - pressGlobal_).manhattanLength() < 3)
            return;
        const QPoint global = mouseGlobalPosition(event);
        if (wasMaximized_) {
            QRect normal = window()->normalGeometry();
            if (normal.width() <= 0)
                normal = QRect(0, 0, 1180, 760);
            window()->showNormal();
            window()->move(global.x() - qRound(normal.width() * pressFraction_),
                           global.y() - dragOffset_.y());
            dragOffset_ = global - window()->frameGeometry().topLeft();
            wasMaximized_ = false;
        } else {
            window()->move(global - dragOffset_);
        }
        event->accept();
        return;
    }
    updateHover(mouseLocalPosition(event));
    event->accept();
}

void ZTabBar::mouseReleaseEvent(QMouseEvent *event)
{
    if (tabPressIndex_ >= 0 && event->button() == Qt::LeftButton) {
        const int from = tabPressIndex_;
        const int insert = tabDropIndex_;
        const bool wasDragging = tabDragging_;
        clearTabDrag();
        if (wasDragging) {
            const int to = insert > from ? insert - 1 : insert;
            if (to >= 0 && to < entries_.size() && to != from)
                emit tabMoveRequested(from, to);
            updateHover(mouseLocalPosition(event));
            setCursor(indexAt(mouseLocalPosition(event)) >= 0 ? Qt::PointingHandCursor
                                                              : Qt::ArrowCursor);
            update();
            event->accept();
            return;
        }
    }
    if (dragging_ && event->button() == Qt::LeftButton) {
        dragging_ = false;
        event->accept();
        return;
    }
    updateHover(mouseLocalPosition(event));
    event->accept();
}

void ZTabBar::contextMenuEvent(QContextMenuEvent *event)
{
    const int index = indexAt(event->pos());
    if (index < 0) {
        event->ignore();
        return;
    }
    emit tabContextMenuRequested(index, event->globalPos());
    event->accept();
}

void ZTabBar::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && indexAt(mouseLocalPosition(event), nullptr) < 0) {
        dragging_ = false;
        clearTabDrag();
        if (window()->isMaximized() || window()->isFullScreen())
            window()->showNormal();
        else
            window()->showMaximized();
        event->accept();
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

void ZTabBar::leaveEvent(QEvent *event)
{
    if (!dragging_ && !tabDragging_) {
        hover_ = -1;
        closeHover_ = false;
        unsetCursor();
        update();
    }
    QWidget::leaveEvent(event);
}

void ZTabBar::wheelEvent(QWheelEvent *event)
{
    const qreal overflow = qMax<qreal>(0.0, totalWidth_ - width());
    if (overflow <= 0) {
        event->ignore();
        return;
    }
    const int delta = event->angleDelta().y() != 0 ? event->angleDelta().y()
                                                   : event->angleDelta().x();
    scrollOffset_ -= (delta / 120.0) * 80.0;
    clampScroll();
    update();
    event->accept();
}

void ZTabBar::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    relayout();
    ensureCurrentVisible();
}

} // namespace zerminal
