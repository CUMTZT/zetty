#include "ui/ZTabBar.h"
#include "core/QtCompat.h"

#include "ui/IconPainter.h"
#include "ui/Theme.h"

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QWheelEvent>

#include <algorithm>

namespace zerminal {

namespace {

constexpr qreal kTabHeight = 38.0;
constexpr qreal kTabGap = 0.0;
constexpr qreal kCloseSize = 22.0;

} // namespace

ZTabBar::ZTabBar(QWidget *parent)
    : QWidget(parent)
{
    setMouseTracking(true);
    setFocusPolicy(Qt::NoFocus);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    setMinimumWidth(120);
    setFixedHeight(38);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            [this]() { update(); });
}

QRectF ZTabBar::tabVisualRect(const Entry &entry) const
{
    return entry.rect.translated(-scrollOffset_, 0);
}

void ZTabBar::setTabs(const QVector<TabInfo> &tabs, int current)
{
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
    const QFontMetricsF numberMetrics(uiFont(11, QFont::Medium));
    const qreal numberWidth =
        numberMetrics.horizontalAdvance(QString::number(qMax(1, entries_.size())));
    const qreal top = 0.0;
    qreal x = 0;
    for (Entry &entry : entries_) {
        const qreal textWidth = metrics.horizontalAdvance(entry.info.title);
        const qreal width = qBound<qreal>(116.0, textWidth + numberWidth + 58.0, 224.0);
        entry.rect = QRectF(x, top, width, kTabHeight);
        entry.closeRect = QRectF(x + width - kCloseSize - 5.0,
                                 top + (kTabHeight - kCloseSize) / 2.0,
                                 kCloseSize, kCloseSize);
        x += width + kTabGap;
    }
    totalWidth_ = entries_.isEmpty() ? 0 : x - kTabGap;
    clampScroll();
}

QSize ZTabBar::sizeHint() const
{
    return QSize(qMax(120, qRound(totalWidth_)), 38);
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

void ZTabBar::paintEvent(QPaintEvent *)
{
    const Theme &t = theme();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setClipRect(rect());
    painter.translate(-scrollOffset_, 0);

    const QFont titleFont = uiFont(13, QFont::Medium);
    const QFontMetricsF titleMetrics(titleFont);
    const QFont numberFont = uiFont(11, QFont::Medium);
    const QFontMetricsF numberMetrics(numberFont);
    const qreal numberWidth =
        numberMetrics.horizontalAdvance(QString::number(qMax(1, entries_.size())));

    for (int i = 0; i < entries_.size(); ++i) {
        const Entry &entry = entries_[i];
        if (!entry.rect.intersects(QRectF(scrollOffset_ - 2, 0, width() + 4, height())))
            continue;
        const bool active = (i == current_);
        const bool hovered = (i == hover_);
        const QRectF tabRect = entry.rect;

        if (active) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(t.windowBg);
            painter.drawRect(tabRect);
        } else if (hovered) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(t.hoverBg);
            painter.drawRect(tabRect);
        }

        // Tabby-style index: muted at rest, tinted for non-running sessions.
        QColor numberColor = t.textMuted;
        if (entry.info.status == TabInfo::Starting)
            numberColor = t.warning;
        else if (entry.info.status == TabInfo::Exited)
            numberColor = t.danger;
        else if (active)
            numberColor = t.textSecondary;
        const QRectF numberRect(tabRect.left() + 12.0, tabRect.top(), numberWidth, kTabHeight);
        painter.setFont(numberFont);
        painter.setPen(numberColor);
        painter.drawText(numberRect, Qt::AlignVCenter | Qt::AlignLeft, QString::number(i + 1));

        // Title.
        painter.setFont(titleFont);
        painter.setPen(active ? t.textPrimary : t.textSecondary);
        const qreal titleLeft = numberRect.right() + 6.0;
        const qreal titleRight = entry.closeRect.left() - 4.0;
        const qreal available = qMax<qreal>(10.0, titleRight - titleLeft);
        const QString elided = titleMetrics.elidedText(entry.info.title, Qt::ElideRight, available);
        const QRectF textRect(titleLeft, tabRect.top(), available, kTabHeight);
        painter.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, elided);

        // Tabby hides the close affordance until the tab is hovered.
        if (hovered) {
            if (closeHover_) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(t.activeBg);
                painter.drawRoundedRect(entry.closeRect.adjusted(1, 1, -1, -1), 4.0, 4.0);
            }
            const QColor closeColor = closeHover_ ? t.textPrimary
                                                  : (active ? t.textSecondary : t.textMuted);
            paintIcon(painter, entry.closeRect.adjusted(4.5, 4.5, -4.5, -4.5), IconType::Close,
                      closeColor, 1.9);
        }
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

void ZTabBar::mousePressEvent(QMouseEvent *event)
{
    bool onClose = false;
    const int index = indexAt(mouseLocalPosition(event), &onClose);
    if (event->button() == Qt::LeftButton) {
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
            emit tabSelected(index);
        }
        event->accept();
        return;
    }
    if (event->button() == Qt::MiddleButton && index >= 0) {
        emit tabCloseRequested(index);
        event->accept();
        return;
    }
    event->ignore();
}

void ZTabBar::mouseMoveEvent(QMouseEvent *event)
{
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
    if (dragging_ && event->button() == Qt::LeftButton) {
        dragging_ = false;
        event->accept();
        return;
    }
    updateHover(mouseLocalPosition(event));
    event->accept();
}

void ZTabBar::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && indexAt(mouseLocalPosition(event), nullptr) < 0) {
        dragging_ = false;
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
    if (!dragging_) {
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
