#include "ui/TerminalRenderer.h"

#include "ui/TerminalFont.h"
#include "ui/TerminalPalette.h"
#include "ui/TerminalViewInternal.h"

#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QtGlobal>

#include <algorithm>
#include <cmath>

namespace zerminal {

namespace {

bool sameBackgroundColor(const CompactCell &first, const CompactCell &next)
{
    if (first.isReverse() != next.isReverse())
        return false;
    if (!first.isReverse())
        return first.rawBackground() == next.rawBackground();
    return first.rawBackground() == next.rawBackground()
        && first.rawForeground() == next.rawForeground()
        && first.isBold() == next.isBold()
        && first.isDim() == next.isDim();
}

bool sameForegroundColor(const CompactCell &first, const CompactCell &next)
{
    if (first.isReverse() != next.isReverse())
        return false;
    if (first.isReverse())
        return first.rawBackground() == next.rawBackground();
    if (first.rawForeground() != next.rawForeground()
        || first.isBold() != next.isBold()) {
        return false;
    }
    return !first.isDim() || first.rawBackground() == next.rawBackground();
}

} // namespace

void TerminalRenderer::paint(QPainter &painter, const QRect &dirty, int widthValue,
                             int heightValue, const TerminalRenderState &state)
{
    if (!state.theme || !state.fonts || dirty.isEmpty())
        return;
    const Theme &t = *state.theme;
    const TerminalFontSet &fonts = *state.fonts;
    const int cols = state.columns;
    const int rows = state.rows;

    painter.setRenderHint(QPainter::Antialiasing, true);
    const qreal w = widthValue;
    const qreal h = heightValue;
    const qreal radius = qMin<qreal>(terminal_view::kCornerRadius, qMin(w, h) / 2.0);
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

    if (cols < 1 || rows < 1)
        return;

    const qreal lineOffset =
        (fonts.cellHeight() - fonts.lineHeight()) / 2.0 + fonts.ascent();
    const TerminalSelection *selection = state.selection;
    const TerminalSelection::Range range = selection
        ? selection->normalizedRange()
        : TerminalSelection::Range(QPoint(), QPoint());
    const QPoint selStart = range.first;
    const QPoint selEnd = range.second;
    const int selStartViewport =
        state.viewportRowForGlobalRow ? state.viewportRowForGlobalRow(selStart.y()) : selStart.y();
    const int selEndViewport =
        state.viewportRowForGlobalRow ? state.viewportRowForGlobalRow(selEnd.y()) : selEnd.y();
    const QColor selectionColor = [&]() {
        QColor c = t.selection;
        c.setAlpha(t.light ? 70 : 88);
        return c;
    }();
    const QVector<TerminalSearchSegment> *searchSegments = state.searchSegments;

    int firstRow = 0;
    int lastRow = rows - 1;
    if (fonts.cellHeight() > 0.0) {
        if (dirty.bottom() < terminal_view::kPadTop
            || dirty.top() >= terminal_view::kPadTop + rows * fonts.cellHeight()) {
            firstRow = 1;
            lastRow = 0;
        } else {
            firstRow = qBound(0, static_cast<int>(std::floor(
                                     (dirty.top() - terminal_view::kPadTop)
                                     / fonts.cellHeight())),
                              rows - 1);
            lastRow = qBound(0, static_cast<int>(std::floor(
                                    (dirty.bottom() - terminal_view::kPadTop)
                                    / fonts.cellHeight())),
                             rows - 1);
        }
    }
    for (int row = firstRow; row <= lastRow; ++row) {
        const Row *line = state.lineForViewportRow ? state.lineForViewportRow(row) : nullptr;
        if (!line)
            continue;
        const qreal top = terminal_view::kPadTop + row * fonts.cellHeight();
        const qreal baseline = top + lineOffset;

        // 1. Background colors, grouped into runs.
        painter.setRenderHint(QPainter::Antialiasing, false);
        int col = 0;
        while (col < cols) {
            const CompactCell &firstCell = line->cells.at(col);
            const QColor background =
                terminal_palette::effectiveBackground(firstCell, t);
            const int start = col;
            while (col + 1 < cols
                   && sameBackgroundColor(firstCell, line->cells.at(col + 1))) {
                ++col;
            }
            if (background != t.terminalBg) {
                painter.fillRect(
                    QRectF(terminal_view::kPadLeft + start * fonts.cellWidth(), top,
                           (col - start + 1) * fonts.cellWidth(), fonts.cellHeight()),
                    background);
            }
            ++col;
        }

        // 2. Selection/search overlays.
        if (selection && selection->isActive()
            && row >= selStartViewport && row <= selEndViewport) {
            const int from =
                row == selStartViewport ? qBound(0, selStart.x(), cols - 1) : 0;
            const int to =
                row == selEndViewport ? qBound(0, selEnd.x(), cols - 1) : cols - 1;
            if (to >= from) {
                painter.fillRect(
                    QRectF(terminal_view::kPadLeft + from * fonts.cellWidth(), top,
                           (to - from + 1) * fonts.cellWidth(), fonts.cellHeight()),
                    selectionColor);
            }
        }
        if (searchSegments && !searchSegments->isEmpty()) {
            const int globalRow = state.globalRowForViewportRow
                ? state.globalRowForViewportRow(row)
                : row;
            const auto first = std::lower_bound(
                searchSegments->cbegin(), searchSegments->cend(), globalRow,
                [](const TerminalSearchSegment &segment, int targetRow) {
                    return segment.row < targetRow;
                });
            for (auto it = first;
                 it != searchSegments->cend() && it->row == globalRow; ++it) {
                const int from = qBound(0, it->startColumn, cols);
                const int to = qBound(0, it->endColumn, cols);
                if (to <= from)
                    continue;
                QColor color = t.accent;
                color.setAlpha(it->matchIndex == state.currentSearchMatch
                                   ? (t.light ? 130 : 175)
                                   : (t.light ? 55 : 80));
                painter.fillRect(
                    QRectF(terminal_view::kPadLeft + from * fonts.cellWidth(), top,
                           (to - from) * fonts.cellWidth(), fonts.cellHeight()),
                    color);
            }
        }
        painter.setRenderHint(QPainter::Antialiasing, true);

        // 3. Glyphs.
        col = 0;
        while (col < cols) {
            const CompactCell &cell = line->cells.at(col);
            const CellAttributes attrs = cell.attributes();
            if (attrs.hidden) {
                col += qMax(1, cell.width());
                continue;
            }
            if (cell.width() == 0) {
                ++col;
                continue;
            }
            if (cell.width() == 2) {
                const QColor fg = terminal_palette::effectiveForeground(cell, t);
                const QString glyph = cell.glyph(state.pooledGlyphs);
                const bool cjk = isCjkGlyph(glyph);
                const QFont &font = fonts.font(cjk, attrs);
                const QFontMetricsF &fm = fonts.metrics(cjk, attrs);
                painter.setFont(font);
                painter.setPen(fg);
                const qreal textWidth = fm.horizontalAdvance(glyph);
                const qreal x = terminal_view::kPadLeft + col * fonts.cellWidth()
                    + qMax<qreal>(0.0, (2.0 * fonts.cellWidth() - textWidth) / 2.0);
                painter.drawText(QPointF(x, baseline), glyph);
                if (attrs.underline || attrs.strikethrough) {
                    QPen pen(fg, 1.0);
                    painter.setPen(pen);
                    if (attrs.underline) {
                        const qreal y = qMin(top + fonts.cellHeight() - 1.5, baseline + 1.5);
                        painter.drawLine(
                            QPointF(terminal_view::kPadLeft + col * fonts.cellWidth(), y),
                            QPointF(terminal_view::kPadLeft
                                        + (col + 2) * fonts.cellWidth() - 0.5,
                                    y));
                    }
                    if (attrs.strikethrough) {
                        const qreal y = baseline - fonts.ascent() * 0.35;
                        painter.drawLine(
                            QPointF(terminal_view::kPadLeft + col * fonts.cellWidth(), y),
                            QPointF(terminal_view::kPadLeft
                                        + (col + 2) * fonts.cellWidth() - 0.5,
                                    y));
                    }
                }
                col += 2;
                continue;
            }

            // Width-1 run: group same foreground and font attributes to let
            // shaping/ligatures work across cells.
            const QColor fg = terminal_palette::effectiveForeground(cell, t);
            const int start = col;
            QString run;
            while (col < cols) {
                const CompactCell &next = line->cells.at(col);
                if (next.width() != 1 || next.isHidden())
                    break;
                const CellAttributes nextAttrs = next.attributes();
                if (nextAttrs.bold != attrs.bold || nextAttrs.italic != attrs.italic
                    || nextAttrs.underline != attrs.underline
                    || nextAttrs.strikethrough != attrs.strikethrough
                    || nextAttrs.dim != attrs.dim) {
                    break;
                }
                if (!sameForegroundColor(cell, next))
                    break;
                next.appendGlyphTo(&run, state.pooledGlyphs);
                ++col;
            }
            if (run.isEmpty()) {
                ++col;
                continue;
            }
            const QFont &font = fonts.font(false, attrs);
            painter.setFont(font);
            painter.setPen(fg);
            const qreal x = terminal_view::kPadLeft + start * fonts.cellWidth();
            painter.drawText(QPointF(x, baseline), run);
            if (attrs.underline || attrs.strikethrough) {
                QPen pen(fg, 1.0);
                painter.setPen(pen);
                const qreal x1 = x;
                const qreal x2 = x + (col - start) * fonts.cellWidth() - 0.5;
                if (attrs.underline) {
                    const qreal y = qMin(top + fonts.cellHeight() - 1.5, baseline + 1.5);
                    painter.drawLine(QPointF(x1, y), QPointF(x2, y));
                }
                if (attrs.strikethrough) {
                    const qreal y = baseline - fonts.ascent() * 0.35;
                    painter.drawLine(QPointF(x1, y), QPointF(x2, y));
                }
            }
        }
        if (!state.hoveredLink.url.isEmpty()) {
            const int linkStartViewport = state.viewportRowForGlobalRow
                ? state.viewportRowForGlobalRow(state.hoveredLink.startRow)
                : state.hoveredLink.startRow;
            const int linkEndViewport = state.viewportRowForGlobalRow
                ? state.viewportRowForGlobalRow(state.hoveredLink.endRow)
                : state.hoveredLink.endRow;
            if (row >= linkStartViewport && row <= linkEndViewport) {
                const int from =
                    row == linkStartViewport ? state.hoveredLink.startColumn : 0;
                const int to =
                    row == linkEndViewport ? state.hoveredLink.endColumn : cols;
                const int clippedFrom = qBound(0, from, cols);
                const int clippedTo = qBound(0, to, cols);
                if (clippedTo > clippedFrom) {
                    const qreal y = qMin(top + fonts.cellHeight() - 1.5, baseline + 1.5);
                    QPen pen(t.terminalFg, 1.0);
                    painter.setPen(pen);
                    painter.drawLine(
                        QPointF(terminal_view::kPadLeft + clippedFrom * fonts.cellWidth(), y),
                        QPointF(terminal_view::kPadLeft + clippedTo * fonts.cellWidth() - 0.5,
                                y));
                }
            }
        }
    }

    // 4. Cursor.
    if (state.cursorVisible) {
        if (state.cursorVisibleNow) {
            const int cx = state.cursorX;
            const int cy = state.cursorY;
            const Row *line =
                state.lineForViewportRow ? state.lineForViewportRow(cy) : nullptr;
            const CompactCell *cell =
                (line && cx >= 0 && cx < line->cells.size()) ? &line->cells.at(cx) : nullptr;
            const qreal x = terminal_view::kPadLeft + cx * fonts.cellWidth();
            const qreal top = terminal_view::kPadTop + cy * fonts.cellHeight();
            const qreal baseline = top + lineOffset;
            const QColor cursorColor = t.terminalCursor;
            if (!state.cursorFocused) {
                QPen pen(cursorColor);
                pen.setWidthF(1.4);
                painter.setPen(pen);
                painter.setBrush(Qt::NoBrush);
                painter.drawRoundedRect(
                    QRectF(x + 0.5, top + 0.5, fonts.cellWidth() - 1.0,
                           fonts.cellHeight() - 1.0),
                    2.0, 2.0);
            } else if (state.cursorStyle == CursorStyle::Bar) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(cursorColor);
                const qreal barWidth = qMax<qreal>(2.0, fonts.cellWidth() * 0.2);
                painter.drawRoundedRect(QRectF(x, top, barWidth, fonts.cellHeight()),
                                        1.0, 1.0);
            } else if (state.cursorStyle == CursorStyle::Underline) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(cursorColor);
                painter.drawRoundedRect(QRectF(x, top + fonts.cellHeight() - 2.5,
                                               fonts.cellWidth(), 2.5),
                                        1.0, 1.0);
            } else {
                const qreal cursorWidth =
                    (cell && cell->width() == 2) ? 2.0 * fonts.cellWidth() : fonts.cellWidth();
                painter.setPen(Qt::NoPen);
                painter.setBrush(cursorColor);
                painter.drawRoundedRect(QRectF(x, top, cursorWidth, fonts.cellHeight()),
                                        1.5, 1.5);
                if (cell && cell->width() != 0 && !cell->isHidden()) {
                    const QString cursorGlyph = cell->glyph(state.pooledGlyphs);
                    if (!cursorGlyph.trimmed().isEmpty()) {
                        const CellAttributes attrs = cell->attributes();
                        const bool cjk = cell->width() == 2 && isCjkGlyph(cursorGlyph);
                        const QFont &font = fonts.font(cjk, attrs);
                        const QFontMetricsF &fm = fonts.metrics(cjk, attrs);
                        painter.setFont(font);
                        painter.setPen(t.terminalBg);
                        qreal textX = x;
                        if (cell->width() == 2) {
                            const qreal textWidth = fm.horizontalAdvance(cursorGlyph);
                            textX = x
                                + qMax<qreal>(0.0,
                                              (2.0 * fonts.cellWidth() - textWidth) / 2.0);
                        }
                        painter.drawText(QPointF(textX, baseline), cursorGlyph);
                    }
                }
            }
        }
    }

    // 5. In-progress IME composition.
    if (state.imeActive && !state.imePreedit.isEmpty()) {
        const qreal x = terminal_view::kPadLeft + state.cursorX * fonts.cellWidth();
        const qreal top = terminal_view::kPadTop + state.cursorY * fonts.cellHeight();
        const qreal baseline = top + lineOffset;
        painter.setFont(fonts.baseFont());
        painter.setPen(t.accent);
        painter.drawText(QPointF(x, baseline), state.imePreedit);
        const qreal width = fonts.baseMetrics().horizontalAdvance(state.imePreedit);
        painter.setPen(QPen(t.accent, 1.2));
        painter.drawLine(QPointF(x, baseline + 2.0), QPointF(x + width, baseline + 2.0));
    }
}

} // namespace zerminal
