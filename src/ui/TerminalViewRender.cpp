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
#include "ui/TerminalPalette.h"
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

void TerminalView::paintEvent(QPaintEvent *event)
{
    const QRect dirty = event ? event->rect() : rect();
    if (dirty.isEmpty())
        return;
    if (dirty == rect()) {
        pendingFullFrame_ = false;
        pendingFrameRect_ = QRect();
    }

    const Theme &t = theme();
    const int cx = emulator_->cursorX();
    const int cy = emulator_->cursorY();
    const bool cursorVisible = (state_ == State::Running || state_ == State::Unknown)
        && emulator_->cursorVisible() && scrollOffset_ == 0 && imePreedit_.isEmpty()
        && cx >= 0 && cx < cols_ && cy >= 0 && cy < rows_;

    TerminalRenderState state;
    state.theme = &t;
    state.fonts = &fonts_;
    state.pooledGlyphs = &emulator_->glyphPool().pooledGlyphs();
    state.fontGeneration = fonts_.generation();
    state.glyphGeneration = emulator_->glyphPool().generation();
    state.columns = cols_;
    state.rows = rows_;
    state.selection = &selection_;
    state.searchSegments = &searchSegments_;
    state.currentSearchMatch = currentSearchMatch_;
    state.hoveredLink = hoveredLink_;
    state.cursorVisible = cursorVisible;
    state.cursorX = cx;
    state.cursorY = cy;
    if (cursorVisible) {
        state.cursorStyle = appearance_.cursorStyle;
        if (emulator_->hasApplicationCursorStyle())
            state.cursorStyle = emulator_->applicationCursorStyle();
        bool blink = appearance_.cursorBlink;
        if (emulator_->cursorBlinkSetByApp())
            blink = emulator_->applicationCursorBlink();
        state.cursorFocused = hasFocus();
        state.cursorVisibleNow = !state.cursorFocused || !blink || blinkOn_;
        lastCursorPaintRect_ =
            state.cursorVisibleNow ? cursorCellRect() : QRect();
    } else {
        lastCursorPaintRect_ = QRect();
    }
    state.imePreedit = imePreedit_;
    state.imeActive = isSessionActive();
    state.lineForViewportRow = [this](int row) { return lineForViewportRow(row); };
    state.globalRowForViewportRow =
        [this](int row) { return globalRowForViewportRow(row); };
    state.viewportRowForGlobalRow =
        [this](int row) { return viewportRowForGlobalRow(row); };
    state.cache = &renderCache_;
    state.devicePixelRatio = devicePixelRatioF();

    QPainter painter(this);
    TerminalRenderer::paint(painter, dirty, width(), height(), state);
    paintStickyCommandHeader(painter);
}

const StickyCommandEntry *TerminalView::activeStickyCommand() const
{
    if (!terminalSettings_.stickyCommandHeader || !emulator_
        || emulator_->isAlternateScreen() || cols_ <= 0 || rows_ <= 0) {
        return nullptr;
    }
    return commandHistory_.activeForTopRow(globalRowForViewportRow(0));
}

QRectF TerminalView::stickyHeaderRect() const
{
    const qreal barWidth = qMax<qreal>(0.0, width() - kScrollGutter);
    const qreal barHeight = std::ceil(kPadTop + fonts_.cellHeight() + 4.0);
    return QRectF(0.0, 0.0, barWidth, barHeight);
}

QRectF TerminalView::stickyCopyRect() const
{
    const QRectF bar = stickyHeaderRect();
    const qreal size = 20.0;
    const qreal rowCenterY = kPadTop + fonts_.cellHeight() / 2.0;
    return QRectF(bar.right() - size - 8.0, rowCenterY - size / 2.0,
                  size, size);
}

void TerminalView::paintStickyCommandHeader(QPainter &painter) const
{
    const StickyCommandEntry *entry = activeStickyCommand();
    if (!entry)
        return;
    const QRectF bar = stickyHeaderRect();
    if (bar.width() <= kPadLeft + 8.0 || bar.height() <= 0.0)
        return;
    const Theme &t = theme();
    const qreal cellW = fonts_.cellWidth();
    const qreal cellH = fonts_.cellHeight();
    const qreal lineOffset =
        (cellH - fonts_.lineHeight()) / 2.0 + fonts_.ascent();
    const qreal rowTop = kPadTop;
    const qreal baseline = rowTop + lineOffset;
    const QRectF copyRect = stickyCopyRect();
    const qreal clipRight = stickyHeaderHovered_
        ? (copyRect.left() - 6.0)
        : (bar.right() - kPadRight);

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);

    painter.fillRect(bar, t.terminalBg);
    if (stickyHeaderHovered_) {
        QColor hoverWash = t.hoverBg;
        hoverWash.setAlpha(90);
        painter.fillRect(bar, hoverWash);
    }
    painter.setPen(QPen(t.border, 1.0));
    painter.drawLine(QPointF(bar.left(), bar.bottom() - 0.5),
                     QPointF(bar.right(), bar.bottom() - 0.5));

    painter.save();
    painter.setClipRect(QRectF(kPadLeft, 0.0, qMax<qreal>(0.0, clipRight - kPadLeft),
                               bar.height() - 1.0),
                        Qt::IntersectClip);

    if (!entry->cells.isEmpty()) {
        int col = 0;
        for (const Cell &cell : entry->cells) {
            const qreal x = kPadLeft + col * cellW;
            if (x >= clipRight)
                break;
            if (cell.width == 0)
                continue;
            const int span = qMax(1, cell.width);
            QColor fg;
            QColor bg;
            terminal_palette::visibleColors(cell, t, &fg, &bg);
            if (bg.isValid() && bg != t.terminalBg)
                painter.fillRect(QRectF(x, rowTop, span * cellW, cellH), bg);
            if (!cell.attrs.hidden && !cell.glyph.isEmpty()
                && cell.glyph != QLatin1String(" ")) {
                const bool cjk = span == 2 && isCjkGlyph(cell.glyph);
                const QFont &font = fonts_.font(cjk, cell.attrs);
                painter.setFont(font);
                painter.setPen(fg);
                if (cjk) {
                    const QFontMetricsF &fm = fonts_.metrics(true, cell.attrs);
                    const qreal glyphW = fm.horizontalAdvance(cell.glyph);
                    const qreal drawX = x + (span * cellW - glyphW) / 2.0;
                    painter.drawText(QPointF(drawX, baseline), cell.glyph);
                } else {
                    painter.drawText(QPointF(x, baseline), cell.glyph);
                }
            }
            if (cell.attrs.underline) {
                painter.setPen(QPen(fg, 1.0));
                const qreal uy = baseline + 1.5;
                painter.drawLine(QPointF(x, uy), QPointF(x + span * cellW, uy));
            }
            if (cell.attrs.strikethrough) {
                painter.setPen(QPen(fg, 1.0));
                const qreal sy = rowTop + cellH * 0.52;
                painter.drawLine(QPointF(x, sy), QPointF(x + span * cellW, sy));
            }
            col += span;
        }
    } else {
        const qreal availW = qMax<qreal>(0.0, clipRight - kPadLeft);
        if (availW > 0.0) {
            const QFont &mono = fonts_.font(false, CellAttributes());
            const QFontMetricsF metrics(mono);
            painter.setFont(mono);
            painter.setPen(t.terminalFg);
            const QString elided =
                metrics.elidedText(entry->text, Qt::ElideRight, availW);
            painter.drawText(QPointF(kPadLeft, baseline), elided);
        }
    }
    painter.restore();

    if (stickyHeaderHovered_) {
        if (stickyCopyHovered_) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(t.activeBg);
            painter.drawRoundedRect(copyRect, 4.0, 4.0);
        }
        paintIcon(painter, copyRect.adjusted(3.0, 3.0, -3.0, -3.0),
                  IconType::Copy,
                  stickyCopyHovered_ ? t.textPrimary : t.textSecondary, 1.7);
    }

    painter.restore();
}

void TerminalView::captureStickyCommand()
{
    if (!terminalSettings_.stickyCommandHeader || !emulator_
        || emulator_->isAlternateScreen() || cols_ <= 0 || rows_ <= 0) {
        return;
    }
    const int history = emulator_->historySize();
    const int totalRows = history + rows_;
    int row = history + emulator_->cursorY();
    if (row < 0 || row >= totalRows)
        return;
    while (row > 0) {
        const Row *prev = lineForGlobalRow(row - 1);
        if (!prev || !prev->wrapped)
            break;
        --row;
    }
    const int startGlobalRow = row;
    QString line;
    QVector<Cell> cells;
    while (row < totalRows) {
        const Row *current = lineForGlobalRow(row);
        if (!current)
            break;
        for (const CompactCell &compact : current->cells) {
            const QString glyph = emulator_->cellGlyph(compact);
            if (compact.width() != 0)
                line.append(glyph);
            Cell cell;
            cell.glyph = glyph;
            cell.fg = compact.foreground();
            cell.bg = compact.background();
            cell.attrs = compact.attributes();
            cell.width = compact.width();
            cells.append(cell);
        }
        if (!current->wrapped)
            break;
        ++row;
    }
    while (!cells.isEmpty()) {
        const Cell &last = cells.last();
        const bool blank = last.width != 0
            && (last.glyph.isEmpty() || last.glyph == QLatin1String(" "))
            && last.bg.isDefault() && !last.attrs.reverse
            && !last.attrs.underline && !last.attrs.strikethrough;
        if (!blank)
            break;
        cells.removeLast();
    }
    commandHistory_.record(startGlobalRow, line, cells);
}

void TerminalView::clearStickyCommands()
{
    commandHistory_.clear();
    lastStickyCommandRow_ = -1;
    lastStickyCommandText_.clear();
    stickyHeaderHovered_ = false;
    stickyCopyHovered_ = false;
}

void TerminalView::jumpToStickyCommand()
{
    const StickyCommandEntry *entry = activeStickyCommand();
    if (!entry || !emulator_)
        return;
    const int targetOffset = emulator_->historySize() - entry->globalRow;
    setScrollOffset(qBound(0, targetOffset, maxScrollOffset()));
}

void TerminalView::copyStickyCommand()
{
    const StickyCommandEntry *entry = activeStickyCommand();
    if (!entry)
        return;
    const QString cmd = TerminalCommandHistory::extractCommandText(entry->text);
    if (cmd.isEmpty())
        return;
    if (QClipboard *clipboard = QApplication::clipboard())
        clipboard->setText(cmd, QClipboard::Clipboard);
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
