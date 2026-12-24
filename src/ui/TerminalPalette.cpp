#include "ui/TerminalPalette.h"

#include <QtGlobal>

#include <utility>

namespace zerminal {
namespace terminal_palette {

namespace {

QColor blendColor(const QColor &a, const QColor &b, qreal amount)
{
    QColor result;
    result.setRedF(a.redF() * (1.0 - amount) + b.redF() * amount);
    result.setGreenF(a.greenF() * (1.0 - amount) + b.greenF() * amount);
    result.setBlueF(a.blueF() * (1.0 - amount) + b.blueF() * amount);
    return result;
}

} // namespace

QColor indexedColor(int index, const Theme &theme)
{
    index = qBound(0, index, 255);
    if (index < 16)
        return theme.terminalPalette[static_cast<size_t>(index)];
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

void resolveVisibleColors(const TermColor &fgColor, const TermColor &bgColor,
                          const CellAttributes &attrs, const Theme &theme,
                          QColor *fg, QColor *bg)
{
    QColor foreground;
    if (fgColor.isDefault()) {
        foreground = theme.terminalFg;
    } else if (fgColor.kind == TermColor::Rgb) {
        foreground = QColor((fgColor.value >> 16) & 0xff, (fgColor.value >> 8) & 0xff,
                            fgColor.value & 0xff);
    } else {
        int index = static_cast<int>(fgColor.value & 0xff);
        if (attrs.bold && index < 8)
            index += 8;
        foreground = indexedColor(index, theme);
    }

    QColor background;
    if (bgColor.isDefault()) {
        background = theme.terminalBg;
    } else if (bgColor.kind == TermColor::Rgb) {
        background = QColor((bgColor.value >> 16) & 0xff, (bgColor.value >> 8) & 0xff,
                            bgColor.value & 0xff);
    } else {
        background = indexedColor(static_cast<int>(bgColor.value & 0xff), theme);
    }
    if (attrs.dim)
        foreground = blendColor(foreground, background, 0.35);
    if (attrs.reverse)
        std::swap(foreground, background);
    if (fg)
        *fg = foreground;
    if (bg)
        *bg = background;
}

void visibleColors(const Cell &cell, const Theme &theme, QColor *fg, QColor *bg)
{
    resolveVisibleColors(cell.fg, cell.bg, cell.attrs, theme, fg, bg);
}

void visibleColors(const CompactCell &cell, const Theme &theme, QColor *fg, QColor *bg)
{
    resolveVisibleColors(cell.foreground(), cell.background(), cell.attributes(),
                         theme, fg, bg);
}

QColor effectiveForeground(const Cell &cell, const Theme &theme)
{
    QColor fg;
    QColor bg;
    visibleColors(cell, theme, &fg, &bg);
    return fg;
}

QColor effectiveForeground(const CompactCell &cell, const Theme &theme)
{
    QColor fg;
    QColor bg;
    visibleColors(cell, theme, &fg, &bg);
    return fg;
}

QColor effectiveBackground(const Cell &cell, const Theme &theme)
{
    QColor fg;
    QColor bg;
    visibleColors(cell, theme, &fg, &bg);
    return bg;
}

QColor effectiveBackground(const CompactCell &cell, const Theme &theme)
{
    QColor fg;
    QColor bg;
    visibleColors(cell, theme, &fg, &bg);
    return bg;
}

} // namespace terminal_palette
} // namespace zerminal
