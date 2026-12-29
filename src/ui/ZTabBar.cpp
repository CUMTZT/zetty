#include "ui/ZTabBar.h"
#include "core/QtCompat.h"

#include "ui/IconPainter.h"
#include "ui/Theme.h"

#include <QApplication>
#include <QContextMenuEvent>
#include <QEasingCurve>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QTimer>
#include <QVariantAnimation>
#include <QWheelEvent>

#include <cmath>

namespace zerminal {

namespace {

constexpr qreal kTabHeight = 36.0;
constexpr qreal kTabGap = 0.0;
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
    setFixedHeight(36);
    tabMoveAnimation_ = new QVariantAnimation(this);
    tabMoveAnimation_->setDuration(180);
    tabMoveAnimation_->setEasingCurve(QEasingCurve::OutCubic);
    connect(tabMoveAnimation_, &QVariantAnimation::valueChanged, this,
            [this](const QVariant &value) {
                const qreal progress = value.toReal();
                const int count = qMin(entries_.size(), tabMoveTargets_.size());
                for (int i = 0; i < count; ++i) {
                    const qreal start = i < tabMoveStarts_.size()
                        ? tabMoveStarts_.at(i)
                        : entries_.at(i).visualOffset;
                    entries_[i].visualOffset =
                        start + (tabMoveTargets_.at(i) - start) * progress;
                }
                update();
            });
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
        updateTabDragOffsets();
        update();
    });
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            [this]() { update(); });
}

QRectF ZTabBar::tabVisualRect(const Entry &entry) const
{
    return entry.rect.translated(entry.visualOffset - scrollOffset_, 0);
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

void ZTabBar::setLeadingSeparatorVisible(bool visible)
{
    if (leadingSeparatorVisible_ == visible)
        return;
    leadingSeparatorVisible_ = visible;
    update();
}

void ZTabBar::relayout()
{
    const QFontMetricsF metrics(uiFont(13, QFont::Medium));
    const qreal top = (height() - kTabHeight) / 2.0;
    qreal tabWidth = 132.0;
    for (const Entry &entry : entries_) {
        const qreal textWidth = metrics.horizontalAdvance(entry.info.title);
        tabWidth = qMax(tabWidth, qBound<qreal>(132.0, std::ceil(textWidth) + 58.0, 242.0));
    }
    qreal x = 0;
    for (Entry &entry : entries_) {
        entry.rect = QRectF(x, top, tabWidth, kTabHeight);
        entry.closeRect = QRectF(x + tabWidth - kCloseSize - 5.0,
                                 top + 4.0 + (kTabHeight - 4.0 - kCloseSize) / 2.0,
                                 kCloseSize, kCloseSize);
        x += tabWidth + kTabGap;
    }
    totalWidth_ = entries_.isEmpty() ? 0 : x - kTabGap;
    clampScroll();
    if (tabDragging_)
        updateTabDragOffsets();
}

QSize ZTabBar::sizeHint() const
{
    return QSize(entries_.isEmpty() ? 0 : qMax(120, qRound(totalWidth_ + 6.0)), height());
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
    auto drawTab = [&](int i) {
        if (tabDragging_ && i == tabPressIndex_)
            return;
        const Entry &entry = entries_[i];
        const QRectF tabRect = entry.rect.translated(entry.visualOffset, 0);
        if (!tabRect.intersects(QRectF(scrollOffset_ - 8, 0, width() + 16, height())))
            return;
        const QRectF closeRect =
            entry.closeRect.translated(entry.visualOffset, 0);
        const bool active = (i == current_);
        const bool hovered = (i == hover_);

        if (i > 0) {
            const bool previousActive = (i - 1 == current_);
            const bool previousHovered = (i - 1 == hover_);
            if (!active && !hovered && !previousActive && !previousHovered) {
                QColor separator = t.border;
                separator.setAlpha(150);
                painter.setPen(QPen(separator, 1.0));
                painter.drawLine(QPointF(tabRect.left(), tabRect.top() + 8.0),
                                 QPointF(tabRect.left(), tabRect.bottom() - 6.0));
            }
        } else if (leadingSeparatorVisible_ && !active && !hovered
                   && scrollOffset_ <= 0.5) {
            QColor separator = t.border;
            separator.setAlpha(150);
            painter.setPen(QPen(separator, 1.0));
            painter.drawLine(QPointF(tabRect.left() + 0.5, tabRect.top() + 8.0),
                             QPointF(tabRect.left() + 0.5, tabRect.bottom() - 6.0));
        }

        const qreal tabTopInset = 4.0;
        const QRectF activeRect(tabRect.left(), tabRect.top() + tabTopInset,
                                tabRect.width(), tabRect.height() - tabTopInset);
        if (active || hovered) {
            constexpr qreal kTopRadius = 6.0;
            constexpr qreal kBottomRadius = 6.0;
            const qreal left = activeRect.left();
            const qreal right = activeRect.right();
            const qreal top = activeRect.top();
            const qreal bottom = activeRect.bottom();
            const bool flushLeft = (i == 0 && left <= 0.5 && scrollOffset_ <= 0.5);
            const qreal leftFlare = flushLeft ? 0.0 : kBottomRadius;
            const qreal rightFlare = kBottomRadius;
            const qreal topLeftR =
                qMin<qreal>(kTopRadius,
                            qMin(activeRect.width() / 2.0,
                                 qMax<qreal>(0.0, activeRect.height() - kBottomRadius)));
            const qreal topRightR = topLeftR;

            QPainterPath fillPath;
            fillPath.moveTo(left - leftFlare, bottom);
            if (leftFlare > 0.0)
                fillPath.quadTo(left, bottom, left, bottom - leftFlare);
            if (topLeftR > 0.0) {
                fillPath.lineTo(left, top + topLeftR);
                fillPath.quadTo(left, top, left + topLeftR, top);
            } else {
                fillPath.lineTo(left, top);
            }
            fillPath.lineTo(right - topRightR, top);
            fillPath.quadTo(right, top, right, top + topRightR);
            fillPath.lineTo(right, bottom - rightFlare);
            fillPath.quadTo(right, bottom, right + rightFlare, bottom);
            fillPath.closeSubpath();

            QColor fillColor = t.terminalBg;
            if (!active)
                fillColor.setAlpha(125);
            painter.fillPath(fillPath, fillColor);

            // Stroke the outer silhouette (concave bottom shoulders, vertical
            // sides, and 6px rounded top corners) with bottom left open.
            QPainterPath borderPath;
            const qreal bl = left + 0.5;
            const qreal br = right - 0.5;
            const qreal bt = top + 0.5;
            const qreal bb = bottom - 0.5;
            borderPath.moveTo(left - leftFlare, bb);
            if (leftFlare > 0.0)
                borderPath.quadTo(bl, bb, bl, bb - leftFlare);
            if (topLeftR > 0.0) {
                borderPath.lineTo(bl, bt + topLeftR);
                borderPath.quadTo(bl, bt, bl + topLeftR, bt);
            } else {
                borderPath.lineTo(bl, bt);
            }
            borderPath.lineTo(br - topRightR, bt);
            borderPath.quadTo(br, bt, br, bt + topRightR);
            borderPath.lineTo(br, bb - rightFlare);
            borderPath.quadTo(br, bb, right + rightFlare, bb);
            QColor sideBorder = t.border;
            sideBorder.setAlpha(active ? 190 : 95);
            painter.setPen(QPen(sideBorder, 1.0));
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(borderPath);
        }

        const qreal contentCenterY = activeRect.center().y();
        QColor dotColor = t.textMuted;
        if (entry.info.attention) {
            dotColor = t.accent;
        } else {
            switch (entry.info.status) {
            case TabInfo::Status::Starting:
                dotColor = t.warning;
                break;
            case TabInfo::Status::Running:
                dotColor = t.success;
                break;
            case TabInfo::Status::Exited:
                dotColor = t.danger;
                break;
            case TabInfo::Status::Unknown:
            default:
                dotColor = t.textMuted;
                break;
            }
        }
        painter.setPen(Qt::NoPen);
        painter.setBrush(dotColor);
        painter.drawEllipse(QPointF(tabRect.left() + 10.0, contentCenterY),
                            3.0, 3.0);
        painter.setBrush(Qt::NoBrush);

        painter.setFont(titleFont);
        const QColor titleColor = active
            ? t.textPrimary
            : (entry.info.status == TabInfo::Status::Exited
                   || entry.info.status == TabInfo::Status::Unknown
                   ? t.textMuted
                   : t.textSecondary);
        painter.setPen(titleColor);
        const qreal titleLeft = tabRect.left() + 19;
        const qreal titleRight = closeRect.left() - 4.0;
        const qreal available = qMax<qreal>(10.0, titleRight - titleLeft);
        const QString elided = titleMetrics.elidedText(entry.info.title, Qt::ElideRight, available);
        const QRectF textRect(titleLeft, activeRect.top(), available, activeRect.height());
        painter.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, elided);

        if (hovered) {
            if (closeHover_) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(t.activeBg);
                painter.drawRoundedRect(closeRect.adjusted(1, 1, -1, -1), 4.0, 4.0);
            }
            const QColor closeColor = closeHover_ ? t.textPrimary : t.textMuted;
            paintIcon(painter, closeRect.adjusted(3, 3, -3, -3), IconType::Close,
                      closeColor, 1.9);
        }
    };

    for (int i = 0; i < entries_.size(); ++i) {
        if (i != current_ && i != hover_)
            drawTab(i);
    }
    if (hover_ >= 0 && hover_ < entries_.size() && hover_ != current_)
        drawTab(hover_);
    if (current_ >= 0 && current_ < entries_.size())
        drawTab(current_);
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
    windowDrag_.end();
    updateTabDragOffsets();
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

void ZTabBar::updateTabDragOffsets()
{
    if (!tabMoveAnimation_)
        return;
    if (!tabDragging_ || tabPressIndex_ < 0 || tabPressIndex_ >= entries_.size()) {
        tabMoveAnimation_->stop();
        tabMoveTargets_.clear();
        tabMoveStarts_.clear();
        return;
    }

    QVector<qreal> targets(entries_.size(), 0.0);
    const int from = tabPressIndex_;
    const int drop = qBound(0, tabDropIndex_, entries_.size());
    const qreal distance = entries_.at(from).rect.width() + kTabGap;
    if (drop > from) {
        for (int i = from + 1; i < drop; ++i)
            targets[i] = -distance;
    } else if (drop < from) {
        for (int i = drop; i < from; ++i)
            targets[i] = distance;
    }

    bool unchanged = targets.size() == tabMoveTargets_.size();
    if (unchanged) {
        for (int i = 0; i < targets.size(); ++i) {
            if (!qFuzzyCompare(targets.at(i) + 1.0, tabMoveTargets_.at(i) + 1.0)) {
                unchanged = false;
                break;
            }
        }
    }
    if (unchanged)
        return;

    tabMoveTargets_ = targets;
    tabMoveStarts_.resize(entries_.size());
    bool needsAnimation = false;
    for (int i = 0; i < entries_.size(); ++i) {
        tabMoveStarts_[i] = entries_.at(i).visualOffset;
        if (!qFuzzyCompare(tabMoveStarts_.at(i) + 1.0,
                           tabMoveTargets_.at(i) + 1.0)) {
            needsAnimation = true;
        }
    }
    if (!needsAnimation) {
        tabMoveAnimation_->stop();
        for (int i = 0; i < entries_.size(); ++i)
            entries_[i].visualOffset = tabMoveTargets_.at(i);
        update();
        return;
    }
    tabMoveAnimation_->stop();
    tabMoveAnimation_->setStartValue(0.0);
    tabMoveAnimation_->setEndValue(1.0);
    tabMoveAnimation_->start();
}

void ZTabBar::clearTabDrag()
{
    if (tabDragScrollTimer_)
        tabDragScrollTimer_->stop();
    if (tabMoveAnimation_)
        tabMoveAnimation_->stop();
    tabDragScrollDirection_ = 0;
    tabMoveTargets_.clear();
    tabMoveStarts_.clear();
    for (Entry &entry : entries_)
        entry.visualOffset = 0.0;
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
        windowDrag_.end();
        if (index < 0) {
            // Empty tab-strip space belongs to our window chrome. Start the
            // move here instead of relying on mouse-event propagation, which
            // does not reach the parent title bar for accepted child widgets.
            windowDrag_.begin(window(), event, 3);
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
            updateTabDragOffsets();
            updateTabDragAutoScroll(mouseLocalPosition(event));
            update();
            event->accept();
            return;
        }
    }
    if (windowDrag_.isDragging() && (event->buttons() & Qt::LeftButton)) {
        if (windowDrag_.move(window(), event))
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
    if (windowDrag_.isDragging() && event->button() == Qt::LeftButton) {
        windowDrag_.end();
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
        windowDrag_.end();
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
    if (!windowDrag_.isDragging() && !tabDragging_) {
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
