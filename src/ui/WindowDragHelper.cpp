#include "ui/WindowDragHelper.h"

#include "core/QtCompat.h"

#include <QMouseEvent>
#include <QWidget>

namespace zerminal {

void WindowDragHelper::begin(QWidget *window, const QMouseEvent *event,
                             int threshold)
{
    if (!window || !event)
        return;
    const QPoint global = mouseGlobalPosition(event);
    dragging_ = true;
    wasMaximized_ = window->isMaximized();
    threshold_ = qMax(0, threshold);
    dragOffset_ = global - window->frameGeometry().topLeft();
    pressGlobal_ = global;
    pressFraction_ = 0.5;
    if (window->width() > 0) {
        const qreal fraction =
            (global.x() - window->frameGeometry().left())
            / static_cast<qreal>(window->width());
        pressFraction_ = qBound<qreal>(0.0, fraction, 1.0);
    }
}

bool WindowDragHelper::move(QWidget *window, const QMouseEvent *event)
{
    if (!dragging_ || !window || !event
        || !(event->buttons() & Qt::LeftButton)) {
        return false;
    }
    const QPoint global = mouseGlobalPosition(event);
    if (threshold_ > 0
        && (global - pressGlobal_).manhattanLength() < threshold_) {
        return false;
    }
    if (wasMaximized_) {
        QRect normal = window->normalGeometry();
        if (normal.width() <= 0 || normal.height() <= 0) {
            QSize fallback = window->sizeHint();
            if (fallback.width() <= 0 || fallback.height() <= 0)
                fallback = QSize(1180, 760);
            normal = QRect(0, 0, fallback.width(), fallback.height());
        }
        window->showNormal();
        window->move(global.x() - qRound(normal.width() * pressFraction_),
                     global.y() - dragOffset_.y());
        dragOffset_ = global - window->frameGeometry().topLeft();
        wasMaximized_ = false;
    } else {
        window->move(global - dragOffset_);
    }
    return true;
}

} // namespace zerminal
