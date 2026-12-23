#include "ui/TerminalView.h"
#include "ui/TerminalViewInternal.h"
#include "core/QtCompat.h"

#include "core/BuiltinSshBackend.h"
#include "core/PromptDirectoryParser.h"
#include "core/PtyProcess.h"
#include "core/TerminalEmulator.h"
#include "core/TerminalLink.h"
#include "ui/IconPainter.h"
#include "ui/LocalFileDrop.h"
#include "ui/ShortcutUtils.h"
#include "ui/TerminalFont.h"
#include "ui/Theme.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFocusEvent>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QKeySequence>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QResizeEvent>
#include <QScrollBar>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace zerminal {

using namespace terminal_view;

namespace {

bool sameBackgroundColor(const Cell &first, const Cell &next)
{
    if (first.attrs.reverse != next.attrs.reverse)
        return false;
    if (!first.attrs.reverse)
        return first.bg == next.bg;
    return first.bg == next.bg && first.fg == next.fg
        && first.attrs.bold == next.attrs.bold
        && first.attrs.dim == next.attrs.dim;
}

bool sameForegroundColor(const Cell &first, const Cell &next)
{
    if (first.attrs.reverse != next.attrs.reverse)
        return false;
    if (first.attrs.reverse)
        return first.bg == next.bg;
    if (first.fg != next.fg || first.attrs.bold != next.attrs.bold)
        return false;
    return !first.attrs.dim || first.bg == next.bg;
}

} // namespace

QColor TerminalView::indexedColor(int index) const
{
    const Theme &t = theme();
    index = qBound(0, index, 255);
    if (index < 16)
        return t.terminalPalette[static_cast<size_t>(index)];
    if (index < 232) {
        static const int levels[] = {0, 95, 135, 175, 215, 255};
        const int cube = index - 16;
        const int r = cube / 36;
        const int g = (cube % 36) / 6;
        const int b = cube % 6;
        return QColor(levels[r], levels[g], levels[b]);
    }
    const int gray = 8 + (index - 232) * 10;
    return QColor(gray, gray, gray);
}

QColor TerminalView::effectiveForeground(const Cell &cell) const
{
    QColor fg;
    QColor bg;
    visibleColors(cell, &fg, &bg);
    return fg;
}

QColor TerminalView::effectiveBackground(const Cell &cell) const
{
    QColor fg;
    QColor bg;
    visibleColors(cell, &fg, &bg);
    return bg;
}

void TerminalView::visibleColors(const Cell &cell, QColor *fg, QColor *bg) const
{
    const Theme &t = theme();
    QColor foreground;
    if (cell.fg.isDefault()) {
        foreground = t.terminalFg;
    } else if (cell.fg.kind == TermColor::Rgb) {
        foreground = QColor((cell.fg.value >> 16) & 0xff, (cell.fg.value >> 8) & 0xff,
                            cell.fg.value & 0xff);
    } else {
        int index = static_cast<int>(cell.fg.value & 0xff);
        if (cell.attrs.bold && index < 8)
            index += 8;
        foreground = indexedColor(index);
    }
    QColor background;
    if (cell.bg.isDefault()) {
        background = t.terminalBg;
    } else if (cell.bg.kind == TermColor::Rgb) {
        background = QColor((cell.bg.value >> 16) & 0xff, (cell.bg.value >> 8) & 0xff,
                            cell.bg.value & 0xff);
    } else {
        background = indexedColor(static_cast<int>(cell.bg.value & 0xff));
    }
    if (cell.attrs.dim)
        foreground = blendColor(foreground, background, 0.35);
    if (cell.attrs.reverse)
        std::swap(foreground, background);
    if (fg)
        *fg = foreground;
    if (bg)
        *bg = background;
}


void TerminalView::paintEvent(QPaintEvent *event)
{
    const Theme &t = theme();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const QRect dirty = event ? event->rect() : rect();
    if (dirty.isEmpty())
        return;
    const qreal w = width();
    const qreal h = height();
    const qreal radius = qMin<qreal>(kCornerRadius, qMin(w, h) / 2.0);
    if (radius > 0.0) {
        QPainterPath shape;
        shape.moveTo(0, 0);
        shape.lineTo(w, 0);
        shape.lineTo(w, h - radius);
        shape.quadTo(w, h, w - radius, h);
        shape.lineTo(radius, h);
        shape.quadTo(0, h, 0, h - radius);
        shape.closeSubpath();
        painter.setClipPath(shape);
    }
    painter.setClipRect(dirty, Qt::IntersectClip);
    painter.fillRect(dirty, t.terminalBg);

    if (cols_ < 1 || rows_ < 1)
        return;

    const qreal lineOffset = (cellHeight_ - fontLineHeight_) / 2.0 + fontAscent_;
    const auto range = normalizedSelection(selectionAnchor_, selectionHead_);
    const QPoint selStart = range.first;
    const QPoint selEnd = range.second;
    const int selStartViewport = viewportRowForGlobalRow(selStart.y());
    const int selEndViewport = viewportRowForGlobalRow(selEnd.y());
    const QColor selectionColor = [&]() {
        QColor c = t.selection;
        c.setAlpha(t.light ? 70 : 88);
        return c;
    }();

    int firstRow = 0;
    int lastRow = rows_ - 1;
    if (cellHeight_ > 0.0) {
        if (dirty.bottom() < kPadTop || dirty.top() >= kPadTop + rows_ * cellHeight_) {
            firstRow = 1;
            lastRow = 0;
        } else {
            firstRow = qBound(0, static_cast<int>(
                                     std::floor((dirty.top() - kPadTop) / cellHeight_)),
                              rows_ - 1);
            lastRow = qBound(0, static_cast<int>(
                                    std::floor((dirty.bottom() - kPadTop) / cellHeight_)),
                             rows_ - 1);
        }
    }
    for (int row = firstRow; row <= lastRow; ++row) {
        const Row *line = lineForViewportRow(row);
        if (!line)
            continue;
        const qreal top = kPadTop + row * cellHeight_;
        const qreal baseline = top + lineOffset;

        // 1. Background colors, grouped into runs.
        painter.setRenderHint(QPainter::Antialiasing, false);
        int col = 0;
        while (col < cols_) {
            const Cell &firstCell = line->cells.at(col);
            const QColor background = effectiveBackground(firstCell);
            const int start = col;
            while (col + 1 < cols_
                   && sameBackgroundColor(firstCell, line->cells.at(col + 1))) {
                ++col;
            }
            if (background != t.terminalBg) {
                painter.fillRect(QRectF(kPadLeft + start * cellWidth_, top,
                                        (col - start + 1) * cellWidth_, cellHeight_),
                                 background);
            }
            ++col;
        }

        // 2. Selection overlay.
        if (hasSelection_ && row >= selStartViewport && row <= selEndViewport) {
            const int from =
                row == selStartViewport ? qBound(0, selStart.x(), cols_ - 1) : 0;
            const int to =
                row == selEndViewport ? qBound(0, selEnd.x(), cols_ - 1) : cols_ - 1;
            if (to >= from) {
                painter.fillRect(QRectF(kPadLeft + from * cellWidth_, top,
                                        (to - from + 1) * cellWidth_, cellHeight_),
                                 selectionColor);
            }
        }
        if (!searchSegments_.isEmpty()) {
            const int globalRow = globalRowForViewportRow(row);
            const auto first = std::lower_bound(
                searchSegments_.cbegin(), searchSegments_.cend(), globalRow,
                [](const SearchSegment &segment, int targetRow) {
                    return segment.row < targetRow;
                });
            for (auto it = first; it != searchSegments_.cend() && it->row == globalRow;
                 ++it) {
                const int from = qBound(0, it->startColumn, cols_);
                const int to = qBound(0, it->endColumn, cols_);
                if (to <= from)
                    continue;
                QColor color = t.accent;
                color.setAlpha(it->matchIndex == currentSearchMatch_
                                   ? (t.light ? 130 : 175)
                                   : (t.light ? 55 : 80));
                painter.fillRect(QRectF(kPadLeft + from * cellWidth_, top,
                                        (to - from) * cellWidth_, cellHeight_),
                                 color);
            }
        }
        painter.setRenderHint(QPainter::Antialiasing, true);

        // 3. Glyphs.
        col = 0;
        while (col < cols_) {
            const Cell &cell = line->cells.at(col);
            if (cell.attrs.hidden) {
                col += qMax(1, cell.width);
                continue;
            }
            if (cell.width == 0) {
                ++col;
                continue;
            }
            if (cell.width == 2) {
                const QColor fg = effectiveForeground(cell);
                const bool cjk = isCjkGlyph(cell.glyph);
                const QFont &font = cjk
                    ? (cell.attrs.bold
                           ? (cell.attrs.italic ? cjkBoldItalicFont_ : cjkBoldFont_)
                           : (cell.attrs.italic ? cjkItalicFont_ : cjkFont_))
                    : (cell.attrs.bold
                           ? (cell.attrs.italic ? boldItalicFont_ : boldFont_)
                           : (cell.attrs.italic ? italicFont_ : baseFont_));
                const QFontMetricsF &fm = cjk
                    ? (cell.attrs.bold
                           ? (cell.attrs.italic ? cjkBoldItalicFontMetrics_
                                                : cjkBoldFontMetrics_)
                           : (cell.attrs.italic ? cjkItalicFontMetrics_
                                                : cjkFontMetrics_))
                    : (cell.attrs.bold
                           ? (cell.attrs.italic ? boldItalicFontMetrics_
                                                : boldFontMetrics_)
                           : (cell.attrs.italic ? italicFontMetrics_
                                                : baseFontMetrics_));
                painter.setFont(font);
                painter.setPen(fg);
                const qreal textWidth = fm.horizontalAdvance(cell.glyph);
                const qreal x = kPadLeft + col * cellWidth_
                    + qMax<qreal>(0.0, (2.0 * cellWidth_ - textWidth) / 2.0);
                painter.drawText(QPointF(x, baseline), cell.glyph);
                if (cell.attrs.underline || cell.attrs.strikethrough) {
                    QPen pen(fg, 1.0);
                    painter.setPen(pen);
                    if (cell.attrs.underline) {
                        const qreal y = qMin(top + cellHeight_ - 1.5, baseline + 1.5);
                        painter.drawLine(QPointF(kPadLeft + col * cellWidth_, y),
                                         QPointF(kPadLeft + (col + 2) * cellWidth_ - 0.5, y));
                    }
                    if (cell.attrs.strikethrough) {
                        const qreal y = baseline - fontAscent_ * 0.35;
                        painter.drawLine(QPointF(kPadLeft + col * cellWidth_, y),
                                         QPointF(kPadLeft + (col + 2) * cellWidth_ - 0.5, y));
                    }
                }
                col += 2;
                continue;
            }

            // Width-1 run: group same foreground and font attributes to let
            // shaping/ligatures work across cells (JetBrains Mono, Fira Code, ...).
            const QColor fg = effectiveForeground(cell);
            const CellAttributes attrs = cell.attrs;
            const int start = col;
            QString run;
            while (col < cols_) {
                const Cell &next = line->cells.at(col);
                if (next.width != 1 || next.attrs.hidden)
                    break;
                if (next.attrs.bold != attrs.bold || next.attrs.italic != attrs.italic
                    || next.attrs.underline != attrs.underline
                    || next.attrs.strikethrough != attrs.strikethrough
                    || next.attrs.dim != attrs.dim) {
                    break;
                }
                if (!sameForegroundColor(cell, next))
                    break;
                run.append(next.glyph);
                ++col;
            }
            if (run.isEmpty()) {
                ++col;
                continue;
            }
            const QFont font = attrs.bold
                ? (attrs.italic ? boldItalicFont_ : boldFont_)
                : (attrs.italic ? italicFont_ : baseFont_);
            painter.setFont(font);
            painter.setPen(fg);
            const qreal x = kPadLeft + start * cellWidth_;
            painter.drawText(QPointF(x, baseline), run);
            if (attrs.underline || attrs.strikethrough) {
                QPen pen(fg, 1.0);
                painter.setPen(pen);
                const qreal x1 = x;
                const qreal x2 = x + (col - start) * cellWidth_ - 0.5;
                if (attrs.underline) {
                    const qreal y = qMin(top + cellHeight_ - 1.5, baseline + 1.5);
                    painter.drawLine(QPointF(x1, y), QPointF(x2, y));
                }
                if (attrs.strikethrough) {
                    const qreal y = baseline - fontAscent_ * 0.35;
                    painter.drawLine(QPointF(x1, y), QPointF(x2, y));
                }
            }
        }
        if (!hoveredLink_.url.isEmpty()) {
            const int linkStartViewport =
                viewportRowForGlobalRow(hoveredLink_.startRow);
            const int linkEndViewport =
                viewportRowForGlobalRow(hoveredLink_.endRow);
            if (row >= linkStartViewport && row <= linkEndViewport) {
                const int from =
                    row == linkStartViewport ? hoveredLink_.startColumn : 0;
                const int to =
                    row == linkEndViewport ? hoveredLink_.endColumn : cols_;
                const int clippedFrom = qBound(0, from, cols_);
                const int clippedTo = qBound(0, to, cols_);
                if (clippedTo > clippedFrom) {
                    const qreal y = qMin(top + cellHeight_ - 1.5, baseline + 1.5);
                    QPen pen(t.terminalFg, 1.0);
                    painter.setPen(pen);
                    painter.drawLine(
                        QPointF(kPadLeft + clippedFrom * cellWidth_, y),
                        QPointF(kPadLeft + clippedTo * cellWidth_ - 0.5, y));
                }
            }
        }
    }

    // 4. Cursor.
    const bool showCursor = (state_ == State::Running || state_ == State::Unknown)
        && emulator_->cursorVisible()
        && scrollOffset_ == 0 && imePreedit_.isEmpty()
        && emulator_->cursorX() >= 0 && emulator_->cursorX() < cols_
        && emulator_->cursorY() >= 0 && emulator_->cursorY() < rows_;
    if (showCursor) {
        CursorStyle cursorStyle = appearance_.cursorStyle;
        if (emulator_->hasApplicationCursorStyle())
            cursorStyle = emulator_->applicationCursorStyle();
        bool blink = appearance_.cursorBlink;
        if (emulator_->cursorBlinkSetByApp())
            blink = emulator_->applicationCursorBlink();
        const bool focused = hasFocus();
        const bool cursorVisibleNow = !focused || !blink || blinkOn_;
        if (cursorVisibleNow) {
            const int cx = emulator_->cursorX();
            const int cy = emulator_->cursorY();
            const Row *line = lineForViewportRow(cy);
            const Cell *cell = (line && cx < line->cells.size()) ? &line->cells.at(cx) : nullptr;
            const qreal x = kPadLeft + cx * cellWidth_;
            const qreal top = kPadTop + cy * cellHeight_;
            const qreal baseline = top + lineOffset;
            const QColor cursorColor = t.terminalCursor;
            if (!focused) {
                QPen pen(cursorColor);
                pen.setWidthF(1.4);
                painter.setPen(pen);
                painter.setBrush(Qt::NoBrush);
                painter.drawRoundedRect(QRectF(x + 0.5, top + 0.5, cellWidth_ - 1.0,
                                               cellHeight_ - 1.0),
                                        2.0, 2.0);
            } else if (cursorStyle == CursorStyle::Bar) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(cursorColor);
                const qreal barWidth = qMax<qreal>(2.0, cellWidth_ * 0.2);
                painter.drawRoundedRect(QRectF(x, top, barWidth, cellHeight_), 1.0, 1.0);
            } else if (cursorStyle == CursorStyle::Underline) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(cursorColor);
                painter.drawRoundedRect(QRectF(x, top + cellHeight_ - 2.5, cellWidth_, 2.5),
                                        1.0, 1.0);
            } else {
                const qreal cursorWidth = (cell && cell->width == 2) ? 2.0 * cellWidth_
                                                                    : cellWidth_;
                painter.setPen(Qt::NoPen);
                painter.setBrush(cursorColor);
                painter.drawRoundedRect(QRectF(x, top, cursorWidth, cellHeight_), 1.5, 1.5);
                if (cell && cell->width != 0 && !cell->attrs.hidden
                    && !cell->glyph.trimmed().isEmpty()) {
                    const bool cjk = cell->width == 2 && isCjkGlyph(cell->glyph);
                    const QFont font = cjk
                        ? (cell->attrs.bold
                               ? (cell->attrs.italic ? cjkBoldItalicFont_ : cjkBoldFont_)
                               : (cell->attrs.italic ? cjkItalicFont_ : cjkFont_))
                        : (cell->attrs.bold
                               ? (cell->attrs.italic ? boldItalicFont_ : boldFont_)
                               : (cell->attrs.italic ? italicFont_ : baseFont_));
                    const QFontMetricsF fm(font);
                    painter.setFont(font);
                    painter.setPen(t.terminalBg);
                    qreal textX = x;
                    if (cell->width == 2) {
                        const qreal textWidth = fm.horizontalAdvance(cell->glyph);
                        textX = x + qMax<qreal>(0.0, (2.0 * cellWidth_ - textWidth) / 2.0);
                    }
                    painter.drawText(QPointF(textX, baseline), cell->glyph);
                }
            }
        }
    }

    // 5. In-progress IME composition.
    if (!imePreedit_.isEmpty() && isSessionActive()) {
        const qreal x = kPadLeft + emulator_->cursorX() * cellWidth_;
        const qreal top = kPadTop + emulator_->cursorY() * cellHeight_;
        const qreal baseline = top + lineOffset;
        painter.setFont(baseFont_);
        painter.setPen(t.accent);
        painter.drawText(QPointF(x, baseline), imePreedit_);
        const qreal width = QFontMetricsF(baseFont_).horizontalAdvance(imePreedit_);
        painter.setPen(QPen(t.accent, 1.2));
        painter.drawLine(QPointF(x, baseline + 2.0), QPointF(x + width, baseline + 2.0));
    }
}

void TerminalView::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    geometryReady_ = true;
    if (layoutFrozen_)
        return;
    recalcGrid();
    updateScrollBarGeometry();
    updateScrollBar();
    update();
}

void TerminalView::setLayoutFrozen(bool frozen)
{
    if (layoutFrozen_ == frozen)
        return;
    layoutFrozen_ = frozen;
    if (!layoutFrozen_) {
        recalcGrid();
        updateScrollBarGeometry();
        updateScrollBar();
        update();
    }
}

} // namespace zerminal
