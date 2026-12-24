#pragma once

#include "core/TerminalEmulator.h"
#include "ui/Theme.h"

#include <QColor>

namespace zerminal {

/// Resolves terminal cell colors against a Theme without depending on the
/// widget that paints them.
namespace terminal_palette {

QColor indexedColor(int index, const Theme &theme);
void visibleColors(const Cell &cell, const Theme &theme, QColor *fg, QColor *bg);
void visibleColors(const CompactCell &cell, const Theme &theme, QColor *fg, QColor *bg);
QColor effectiveForeground(const Cell &cell, const Theme &theme);
QColor effectiveForeground(const CompactCell &cell, const Theme &theme);
QColor effectiveBackground(const Cell &cell, const Theme &theme);
QColor effectiveBackground(const CompactCell &cell, const Theme &theme);

} // namespace terminal_palette

} // namespace zerminal
