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

    QPainter painter(this);
    TerminalRenderer::paint(painter, dirty, width(), height(), state);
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
