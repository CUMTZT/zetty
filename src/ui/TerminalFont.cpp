#include "ui/TerminalFont.h"

#include <QFontMetricsF>

namespace zerminal {

namespace {

uint firstCodepoint(const QString &text)
{
    if (text.isEmpty())
        return 0;
    if (text.size() >= 2 && text.at(0).isHighSurrogate()
        && text.at(1).isLowSurrogate()) {
        return QChar::surrogateToUcs4(text.at(0), text.at(1));
    }
    return text.at(0).unicode();
}

} // namespace

bool isCjkGlyph(const QString &glyph)
{
    const uint cp = firstCodepoint(glyph);
    return (cp >= 0x1100 && cp <= 0x11FF)
        || (cp >= 0x2E80 && cp <= 0x2FFF)
        || (cp >= 0x3000 && cp <= 0x33FF)
        || (cp >= 0x3400 && cp <= 0x4DBF)
        || (cp >= 0x4E00 && cp <= 0x9FFF)
        || (cp >= 0xA000 && cp <= 0xA4CF)
        || (cp >= 0xA960 && cp <= 0xA97F)
        || (cp >= 0xAC00 && cp <= 0xD7FF)
        || (cp >= 0xF900 && cp <= 0xFAFF)
        || (cp >= 0xFE10 && cp <= 0xFE6F)
        || (cp >= 0xFF00 && cp <= 0xFFEF)
        || (cp >= 0x20000 && cp <= 0x2FA1F);
}

int cjkFallbackPixelSize(const QFont &baseFont, int basePixelSize)
{
    if (basePixelSize <= 0)
        return basePixelSize;
    int size = basePixelSize;
    while (size > 6) {
        QFont candidate = baseFont;
        candidate.setPixelSize(size);
        if (QFontMetricsF(candidate).tightBoundingRect(QStringLiteral("中")).height()
            <= basePixelSize) {
            break;
        }
        --size;
    }
    return size;
}

} // namespace zerminal
