#include "core/TerminalSelection.h"

namespace zerminal {

TerminalSelection::Range TerminalSelection::normalizedRange() const
{
    if (anchor_.y() < head_.y()
        || (anchor_.y() == head_.y() && anchor_.x() <= head_.x())) {
        return qMakePair(anchor_, head_);
    }
    return qMakePair(head_, anchor_);
}

bool TerminalSelection::contains(int globalRow, int column) const
{
    if (!active_)
        return false;
    const Range range = normalizedRange();
    const QPoint &start = range.first;
    const QPoint &end = range.second;
    if (globalRow < start.y() || globalRow > end.y())
        return false;
    if (globalRow == start.y() && column < start.x())
        return false;
    if (globalRow == end.y() && column > end.x())
        return false;
    return true;
}

bool TerminalSelection::clear()
{
    const bool changed = active_;
    anchor_ = QPoint();
    head_ = QPoint();
    active_ = false;
    dragging_ = false;
    return changed;
}

void TerminalSelection::beginDrag(const QPoint &cell)
{
    anchor_ = cell;
    head_ = cell;
    active_ = false;
    dragging_ = true;
}

void TerminalSelection::extendDrag(const QPoint &cell)
{
    if (!dragging_)
        return;
    head_ = cell;
    active_ = (head_ != anchor_);
}

void TerminalSelection::extendActiveHead(const QPoint &cell)
{
    head_ = cell;
    dragging_ = true;
}

void TerminalSelection::finishDrag()
{
    dragging_ = false;
    if (!active_) {
        anchor_ = QPoint();
        head_ = QPoint();
    }
}

void TerminalSelection::setActiveRange(const QPoint &anchor, const QPoint &head)
{
    anchor_ = anchor;
    head_ = head;
    active_ = true;
    dragging_ = false;
}

void TerminalSelection::trimTop(int rows)
{
    if (rows <= 0 || (!active_ && !dragging_))
        return;
    const Range range = normalizedRange();
    QPoint start = range.first;
    QPoint end = range.second;
    end.setY(end.y() - rows);
    if (end.y() < 0) {
        clear();
        return;
    }
    start.setY(start.y() - rows);
    if (start.y() < 0)
        start = QPoint(0, 0);
    anchor_ = start;
    head_ = end;
    active_ = (anchor_ != head_);
}

} // namespace zerminal
