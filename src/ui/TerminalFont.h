#pragma once

#include <QFont>
#include <QString>

namespace zerminal {

inline QFont::StyleStrategy terminalFontStyleStrategy()
{
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    return static_cast<QFont::StyleStrategy>(QFont::PreferAntialias
                                            | QFont::ForceIntegerMetrics);
#else
    // Qt 6 removed ForceIntegerMetrics; use its native glyph advances.
    return QFont::PreferAntialias;
#endif
}

/// True for a glyph that should be drawn with the CJK fallback metrics.
bool isCjkGlyph(const QString &glyph);

/// Picks the CJK fallback pixel size whose ink height does not exceed the
/// base font's nominal pixel size.  Returns basePixelSize when the fallback is
/// already compact enough (or when no CJK fallback is available).
int cjkFallbackPixelSize(const QFont &baseFont, int basePixelSize);

} // namespace zerminal
