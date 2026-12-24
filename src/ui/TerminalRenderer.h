#pragma once

#include "core/TerminalEmulator.h"
#include "core/TerminalLink.h"
#include "core/TerminalSelection.h"
#include "ui/TerminalFontSet.h"
#include "ui/Theme.h"

#include <QRect>
#include <QString>
#include <QVector>

#include <functional>

class QPainter;

namespace zerminal {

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
};

class TerminalRenderer {
public:
    static void paint(QPainter &painter, const QRect &dirty, int width, int height,
                      const TerminalRenderState &state);
};

} // namespace zerminal
