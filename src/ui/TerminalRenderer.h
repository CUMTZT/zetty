#pragma once

#include "core/TerminalEmulator.h"
#include "core/TerminalLink.h"
#include "core/TerminalSelection.h"
#include "ui/TerminalFontSet.h"
#include "ui/Theme.h"

#include <QPixmap>
#include <QRect>
#include <QString>
#include <QVector>

#include <functional>

class QPainter;

namespace zerminal {

/// Per-terminal line bitmap cache.  Rows whose cells, geometry and device
/// pixel ratio have not changed are blitted instead of re-shaping text every
/// frame; overlays (selection, search, links, cursor) are still painted live.
class TerminalRenderCache {
public:
    void invalidate() { rows_.clear(); }

private:
    friend class TerminalRenderer;
    struct RowEntry {
        QPixmap pixmap;
        quint64 hash = 0;
        bool valid = false;
    };
    QVector<RowEntry> rows_;
    int columns_ = 0;
    int rowsCount_ = 0;
    qreal cellWidth_ = 0.0;
    qreal cellHeight_ = 0.0;
    qreal devicePixelRatio_ = 1.0;
    quint64 themeKey_ = 0;
    int fontGeneration_ = 0;
    int glyphGeneration_ = 0;
};

struct TerminalSearchSegment {
    int row = 0;
    int startColumn = 0;
    int endColumn = 0;
    int matchIndex = 0;
};

struct TerminalRenderState {
    const Theme *theme = nullptr;
    const TerminalFontSet *fonts = nullptr;
    const QVector<QString> *pooledGlyphs = nullptr;
    int fontGeneration = 0;
    int glyphGeneration = 0;
    int columns = 0;
    int rows = 0;
    const TerminalSelection *selection = nullptr;
    const QVector<TerminalSearchSegment> *searchSegments = nullptr;
    int currentSearchMatch = -1;
    TerminalLinkMatch hoveredLink;

    bool cursorVisible = false;
    bool cursorFocused = false;
    bool cursorVisibleNow = true;
    CursorStyle cursorStyle = CursorStyle::Block;
    int cursorX = 0;
    int cursorY = 0;

    QString imePreedit;
    bool imeActive = false;

    std::function<const Row *(int viewportRow)> lineForViewportRow;
    std::function<int(int viewportRow)> globalRowForViewportRow;
    std::function<int(int globalRow)> viewportRowForGlobalRow;

    TerminalRenderCache *cache = nullptr;
    qreal devicePixelRatio = 1.0;
};

class TerminalRenderer {
public:
    static void paint(QPainter &painter, const QRect &dirty, int width, int height,
                      const TerminalRenderState &state);
};

} // namespace zerminal
