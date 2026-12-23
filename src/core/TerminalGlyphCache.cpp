#include "core/TerminalGlyphCache.h"

#include <QChar>

#include <array>

namespace zerminal {
namespace terminal_glyphs {

namespace {

const std::array<QString, 256> &latin1GlyphTable()
{
    static const std::array<QString, 256> glyphs = [] {
        std::array<QString, 256> table;
        for (int i = 0x20; i < 0x7f; ++i)
            table[static_cast<size_t>(i)] = QString(QChar(i));
        for (int i = 0xa0; i < 0x100; ++i)
            table[static_cast<size_t>(i)] = QString(QChar(i));
        return table;
    }();
    return glyphs;
}

struct GlyphCacheEntry {
    uint codepoint = 0xffffffffu;
    QString glyph;
};

std::array<GlyphCacheEntry, 512> &glyphCache()
{
    thread_local std::array<GlyphCacheEntry, 512> cache;
    return cache;
}

} // namespace

QString decSpecialGlyph(uint cp)
{
    static const char16_t table[] = {
        0x25C6, 0x2592, 0x2409, 0x240C, 0x240D, 0x240A, 0x00B0, 0x00B1,
        0x2424, 0x240B, 0x2518, 0x2510, 0x250C, 0x2514, 0x253C, 0x23BA,
        0x23BB, 0x2500, 0x23BC, 0x23BD, 0x251C, 0x2524, 0x2534, 0x252C,
        0x2502, 0x2264, 0x2265, 0x03C0, 0x2260, 0x00A3, 0x00B7,
    };
    if (cp < 0x60 || cp > 0x7e)
        return QString();
    return QString(QChar(static_cast<ushort>(table[cp - 0x60])));
}

const QString &latin1Glyph(ushort ch)
{
    return latin1GlyphTable()[ch & 0xff];
}

QString internCodepointGlyph(uint cp, const ushort *units, int unitCount)
{
    if ((cp >= 0x20 && cp < 0x7f) || (cp >= 0xa0 && cp < 0x100))
        return latin1GlyphTable()[cp];
    std::array<GlyphCacheEntry, 512> &cache = glyphCache();
    GlyphCacheEntry &entry = cache[static_cast<size_t>(cp % cache.size())];
    if (entry.codepoint != cp) {
        entry.codepoint = cp;
        entry.glyph = QString::fromUtf16(units, unitCount);
    }
    return entry.glyph;
}

QString internGlyph(const QString &glyph)
{
    if (glyph.isEmpty())
        return QString();
    if (glyph.size() == 1) {
        const ushort unit = glyph.at(0).unicode();
        return internCodepointGlyph(unit, &unit, 1);
    }
    if (glyph.size() == 2 && glyph.at(0).isHighSurrogate()
        && glyph.at(1).isLowSurrogate()) {
        const ushort units[2] = {
            glyph.at(0).unicode(), glyph.at(1).unicode(),
        };
        const uint cp = QChar::surrogateToUcs4(glyph.at(0), glyph.at(1));
        return internCodepointGlyph(cp, units, 2);
    }
    return glyph;
}

} // namespace terminal_glyphs
} // namespace zerminal
