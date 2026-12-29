#include "core/TerminalCompactCell.h"

namespace zerminal {

namespace {

bool singleCodepoint(const QString &glyph, uint32_t *codepoint)
{
    if (glyph.isEmpty() || !codepoint)
        return false;
    const QChar first = glyph.at(0);
    if (glyph.size() == 1) {
        *codepoint = first.unicode();
        return true;
    }
    if (glyph.size() == 2 && first.isHighSurrogate()
        && glyph.at(1).isLowSurrogate()) {
        *codepoint = QChar::surrogateToUcs4(first, glyph.at(1));
        return true;
    }
    return false;
}

uint32_t packAttributes(const CellAttributes &attributes)
{
    uint32_t packed = 0;
    if (attributes.bold)
        packed |= 1u << 0;
    if (attributes.dim)
        packed |= 1u << 1;
    if (attributes.italic)
        packed |= 1u << 2;
    if (attributes.underline)
        packed |= 1u << 3;
    if (attributes.blink)
        packed |= 1u << 4;
    if (attributes.reverse)
        packed |= 1u << 5;
    if (attributes.hidden)
        packed |= 1u << 6;
    if (attributes.strikethrough)
        packed |= 1u << 7;
    return packed;
}

CellAttributes unpackAttributes(uint32_t packed)
{
    CellAttributes attributes;
    attributes.bold = (packed & (1u << 0)) != 0;
    attributes.dim = (packed & (1u << 1)) != 0;
    attributes.italic = (packed & (1u << 2)) != 0;
    attributes.underline = (packed & (1u << 3)) != 0;
    attributes.blink = (packed & (1u << 4)) != 0;
    attributes.reverse = (packed & (1u << 5)) != 0;
    attributes.hidden = (packed & (1u << 6)) != 0;
    attributes.strikethrough = (packed & (1u << 7)) != 0;
    return attributes;
}

} // namespace

TerminalGlyphPool::TerminalGlyphPool(int maxGlyphs)
    : maxGlyphs_(qBound(1, maxGlyphs, static_cast<int>(kIndexMask)))
{
}

uint32_t TerminalGlyphPool::intern(const QString &glyph)
{
    const auto it = indices_.constFind(glyph);
    if (it != indices_.constEnd())
        return it.value();
    if (glyphs_.size() >= maxGlyphs_)
        return kInvalidIndex;
    const uint32_t index = static_cast<uint32_t>(glyphs_.size());
    glyphs_.append(glyph);
    indices_.insert(glyph, index);
    return index;
}

const QString &TerminalGlyphPool::glyph(uint32_t index) const
{
    return glyphFrom(&glyphs_, index);
}

const QString &TerminalGlyphPool::glyphFrom(const QVector<QString> *glyphs,
                                            uint32_t index)
{
    static const QString empty;
    if (!glyphs || index >= static_cast<uint32_t>(glyphs->size()))
        return empty;
    return glyphs->at(static_cast<int>(index));
}

void TerminalGlyphPool::clear()
{
    glyphs_.clear();
    indices_.clear();
    ++generation_;
}

CompactCell::CompactCell() = default;

CompactCell CompactCell::blank()
{
    return CompactCell();
}

uint32_t CompactCell::encodeColor(const TermColor &color)
{
    uint32_t kind = static_cast<uint32_t>(color.kind) & 0x3u;
    uint32_t value = color.value;
    if (color.kind == TermColor::Indexed)
        value &= 0xffu;
    else if (color.kind == TermColor::Rgb)
        value &= 0xffffffu;
    else {
        kind = TermColor::Default;
        value = 0;
    }
    return (kind << 30) | (value & kColorValueMask);
}

TermColor CompactCell::decodeColor(uint32_t packed)
{
    TermColor color;
    const uint32_t kind = (packed & kColorKindMask) >> 30;
    color.kind = static_cast<TermColor::Kind>(kind);
    color.value = packed & kColorValueMask;
    if (color.kind == TermColor::Default) {
        color.kind = TermColor::Default;
        color.value = 0;
    } else if (color.kind != TermColor::Indexed && color.kind != TermColor::Rgb) {
        color = TermColor::defaultColor();
    }
    return color;
}

void CompactCell::setRawCodepoint(uint32_t codepoint)
{
    glyph_ = codepoint & TerminalGlyphPool::kIndexMask;
}

QString CompactCell::glyph(const TerminalGlyphPool &pool) const
{
    return glyph(&pool.pooledGlyphs());
}

QString CompactCell::glyph(const QVector<QString> *pooledGlyphs) const
{
    if (glyphInPool()) {
        return TerminalGlyphPool::glyphFrom(
            pooledGlyphs, glyph_ & TerminalGlyphPool::kIndexMask);
    }
    // Terminal cells treat U+0000 as empty (wide-cell placeholder/unset).
    if (glyph_ == 0)
        return QString();
    if (glyph_ <= 0xffffu)
        return QString(QChar(static_cast<ushort>(glyph_)));
    const char32_t codepoint = static_cast<char32_t>(glyph_);
    return QString::fromUcs4(&codepoint, 1);
}

void CompactCell::appendGlyphTo(QString *out,
                                const QVector<QString> *pooledGlyphs) const
{
    if (!out)
        return;
    if (glyphInPool()) {
        out->append(TerminalGlyphPool::glyphFrom(
            pooledGlyphs, glyph_ & TerminalGlyphPool::kIndexMask));
        return;
    }
    if (glyph_ == 0)
        return;
    if (glyph_ <= 0xffffu) {
        out->append(QChar(static_cast<ushort>(glyph_)));
        return;
    }
    out->append(QChar::highSurrogate(glyph_));
    out->append(QChar::lowSurrogate(glyph_));
}

qsizetype CompactCell::glyphSize(const QVector<QString> *pooledGlyphs) const
{
    if (glyphInPool()) {
        return TerminalGlyphPool::glyphFrom(
                   pooledGlyphs, glyph_ & TerminalGlyphPool::kIndexMask)
            .size();
    }
    if (glyph_ == 0)
        return 0;
    return glyph_ <= 0xffffu ? 1 : 2;
}

bool CompactCell::setGlyph(const QString &glyphText, TerminalGlyphPool *pool)
{
    if (glyphText.isEmpty()) {
        glyph_ = 0;
        return true;
    }
    uint32_t codepoint = 0;
    if (singleCodepoint(glyphText, &codepoint)) {
        glyph_ = codepoint;
        return true;
    }
    if (!pool)
        return false;
    const uint32_t index = pool->intern(glyphText);
    if (index == TerminalGlyphPool::kInvalidIndex
        || (index & TerminalGlyphPool::kPoolFlag)) {
        return false;
    }
    glyph_ = TerminalGlyphPool::kPoolFlag | index;
    return true;
}

void CompactCell::setGlyphOrFallback(const QString &glyphText,
                                     TerminalGlyphPool *pool)
{
    if (setGlyph(glyphText, pool))
        return;
    if (glyphText.isEmpty()) {
        glyph_ = 0;
        return;
    }
    const QChar first = glyphText.at(0);
    if (glyphText.size() >= 2 && first.isHighSurrogate()
        && glyphText.at(1).isLowSurrogate()) {
        setRawCodepoint(QChar::surrogateToUcs4(first, glyphText.at(1)));
        return;
    }
    setRawCodepoint(first.unicode());
}

TermColor CompactCell::foreground() const
{
    return decodeColor(fg_);
}

void CompactCell::setForeground(const TermColor &color)
{
    fg_ = encodeColor(color);
}

TermColor CompactCell::background() const
{
    return decodeColor(bg_);
}

void CompactCell::setBackground(const TermColor &color)
{
    bg_ = encodeColor(color);
}

CellAttributes CompactCell::attributes() const
{
    return unpackAttributes(attrs_);
}

void CompactCell::setAttributes(const CellAttributes &attributes)
{
    attrs_ = (attrs_ & ~0xffu) | packAttributes(attributes);
}

void CompactCell::setWidth(int width)
{
    const uint32_t bounded = static_cast<uint32_t>(qBound(0, width, 2));
    attrs_ = (attrs_ & ~(0x3u << kWidthShift)) | (bounded << kWidthShift);
}

} // namespace zerminal
