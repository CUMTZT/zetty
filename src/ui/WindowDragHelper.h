#pragma once

#include <QPoint>
#include <QtGlobal>

class QMouseEvent;
class QWidget;

namespace zerminal {

/// Shared frameless-window drag state for title bars and dialog headers.
/// Handles drag threshold, restoring a maximized window under the pointer and
/// relative offset tracking.
class WindowDragHelper {
public:
    void begin(QWidget *window, const QMouseEvent *event, int threshold = 3);
    bool move(QWidget *window, const QMouseEvent *event);
    void end() { dragging_ = false; }
    bool isDragging() const { return dragging_; }

private:
    bool dragging_ = false;
    bool wasMaximized_ = false;
    int threshold_ = 3;
    QPoint dragOffset_;
    QPoint pressGlobal_;
    qreal pressFraction_ = 0.5;
};

} // namespace zerminal
