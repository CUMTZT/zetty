#pragma once

#include <QString>

namespace zerminal {
namespace terminal_glyphs {

QString decSpecialGlyph(uint cp);
const QString &latin1Glyph(ushort ch);
QString internCodepointGlyph(uint cp, const ushort *units, int unitCount);
QString internGlyph(const QString &glyph);

} // namespace terminal_glyphs
} // namespace zerminal
