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

void visibleColors(const Cell &cell, const Theme &theme, QColor *fg, QColor *bg)
{
    QColor foreground;
    if (cell.fg.isDefault()) {
        foreground = theme.terminalFg;
    } else if (cell.fg.kind == TermColor::Rgb) {
        foreground = QColor((cell.fg.value >> 16) & 0xff, (cell.fg.value >> 8) & 0xff,
                            cell.fg.value & 0xff);
    } else {
        int index = static_cast<int>(cell.fg.value & 0xff);
        if (cell.attrs.bold && index < 8)
            index += 8;
        foreground = indexedColor(index, theme);
    }

    QColor background;
    if (cell.bg.isDefault()) {
        background = theme.terminalBg;
    } else if (cell.bg.kind == TermColor::Rgb) {
        background = QColor((cell.bg.value >> 16) & 0xff, (cell.bg.value >> 8) & 0xff,
                            cell.bg.value & 0xff);
    } else {
        background = indexedColor(static_cast<int>(cell.bg.value & 0xff), theme);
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

QColor effectiveForeground(const Cell &cell, const Theme &theme)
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

} // namespace terminal_palette
} // namespace zerminal
