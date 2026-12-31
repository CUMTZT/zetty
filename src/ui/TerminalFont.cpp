#include "ui/TerminalFont.h"

#include "core/UnicodeWidth.h"

#include <QFontMetricsF>
#include <QCoreApplication>

namespace zetty {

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
    return UnicodeWidth::isCjkGlyphCodepoint(firstCodepoint(glyph));
}

int cjkFallbackPixelSize(const QFont &baseFont, int basePixelSize)
{
    if (basePixelSize <= 0)
        return basePixelSize;
    int size = basePixelSize;
    while (size > 6) {
        QFont candidate = baseFont;
        candidate.setPixelSize(size);
        if (QFontMetricsF(candidate).tightBoundingRect(QCoreApplication::translate("zetty", "中")).height()
            <= basePixelSize) {
            break;
        }
        --size;
    }
    return size;
}

} // namespace zetty
