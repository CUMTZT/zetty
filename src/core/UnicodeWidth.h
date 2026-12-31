#pragma once

#include <QtGlobal>

namespace zetty {

/// Shared terminal Unicode display-width and CJK glyph classification tables.
namespace UnicodeWidth {

int codepointWidth(uint cp);
bool isCjkGlyphCodepoint(uint cp);

} // namespace UnicodeWidth

} // namespace zetty
