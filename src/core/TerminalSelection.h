#pragma once

#include <QPair>
#include <QPoint>

namespace zerminal {

/// Widget-independent terminal cell selection state.  Coordinates use
/// x = column and y = global row (history rows followed by screen rows).
class TerminalSelection {
public:
    using Range = QPair<QPoint, QPoint>;

    bool isActive() const { return active_; }
    bool isDragging() const { return dragging_; }
    QPoint anchor() const { return anchor_; }
    QPoint head() const { return head_; }

    Range normalizedRange() const;
    bool contains(int globalRow, int column) const;

    /// Clears the selection and drag state.  Returns whether a visible
    /// selection was active before the call.
    bool clear();

    void beginDrag(const QPoint &cell);
    void extendDrag(const QPoint &cell);
    void extendActiveHead(const QPoint &cell);
    void finishDrag();

    void setActiveRange(const QPoint &anchor, const QPoint &head);
    void trimTop(int rows);

private:
    QPoint anchor_;
    QPoint head_;
    bool active_ = false;
    bool dragging_ = false;
};

} // namespace zerminal
