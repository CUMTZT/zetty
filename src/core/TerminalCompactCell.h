#pragma once

#include "core/TerminalCellTypes.h"

#include <QHash>
#include <QString>
#include <QVector>
#include <QtGlobal>

#include <cstdint>

namespace zerminal {

/// Interns multi-codepoint grapheme clusters referenced by CompactCell.
/// The pool has a hard size limit so a malformed combining-character stream
/// cannot grow memory without bound during a long-running session.
class TerminalGlyphPool {
public:
    static constexpr uint32_t kPoolFlag = 0x80000000u;
    static constexpr uint32_t kIndexMask = 0x7fffffffu;
    static constexpr uint32_t kInvalidIndex = 0xffffffffu;
    static constexpr int kDefaultMaxGlyphs = 65536;

    explicit TerminalGlyphPool(int maxGlyphs = kDefaultMaxGlyphs);

    /// Returns the pooled index, or kInvalidIndex when the pool is full.
    uint32_t intern(const QString &glyph);
    const QString &glyph(uint32_t index) const;
    static const QString &glyphFrom(const QVector<QString> *glyphs, uint32_t index);
    const QVector<QString> &pooledGlyphs() const { return glyphs_; }
    int size() const { return glyphs_.size(); }
    int maxGlyphs() const { return maxGlyphs_; }
    /// Incremented whenever clear() resets glyph indices.
    int generation() const { return generation_; }
    void clear();

private:
    int maxGlyphs_ = kDefaultMaxGlyphs;
    int generation_ = 0;
    QVector<QString> glyphs_;
    QHash<QString, uint32_t> indices_;
};

/// 16-byte compact terminal cell:
/// - glyph: bit31=0 stores one UCS-4 code point, bit31=1 indexes GlyphPool
/// - fg/bg: top two bits select Default/Indexed/Rgb, low bits store value
/// - attributes: 8 style flags, 2-bit display width and a 22-bit OSC 8
///   hyperlink id
class CompactCell {
public:
    static constexpr uint32_t kColorKindMask = 0xc0000000u;
    static constexpr uint32_t kColorValueMask = 0x3fffffffu;

    CompactCell();

    static CompactCell blank();

    bool glyphInPool() const { return (glyph_ & TerminalGlyphPool::kPoolFlag) != 0; }
    uint32_t rawGlyph() const { return glyph_; }
    void setRawCodepoint(uint32_t codepoint);
    QString glyph(const TerminalGlyphPool &pool) const;
    QString glyph(const QVector<QString> *pooledGlyphs) const;
    void appendGlyphTo(QString *out, const QVector<QString> *pooledGlyphs) const;
    qsizetype glyphSize(const QVector<QString> *pooledGlyphs) const;
    /// Returns false when a multi-codepoint glyph cannot be interned.
    bool setGlyph(const QString &glyph, TerminalGlyphPool *pool);
    /// Writes glyph into the cell, falling back to its first code point when
    /// the glyph pool is full.
    void setGlyphOrFallback(const QString &glyph, TerminalGlyphPool *pool);

    uint32_t rawForeground() const { return fg_; }
    uint32_t rawBackground() const { return bg_; }
    uint32_t rawAttributes() const { return attrs_; }
    uint32_t hyperlinkId() const
    {
        return (attrs_ >> kHyperlinkShift) & kHyperlinkMask;
    }
    void setHyperlinkId(uint32_t id)
    {
        attrs_ = (attrs_ & ~(kHyperlinkMask << kHyperlinkShift))
            | ((id & kHyperlinkMask) << kHyperlinkShift);
    }
    void clearHyperlink() { setHyperlinkId(0); }
    TermColor foreground() const;
    void setForeground(const TermColor &color);
    TermColor background() const;
    void setBackground(const TermColor &color);

    CellAttributes attributes() const;
    void setAttributes(const CellAttributes &attributes);
    bool isHidden() const { return (attrs_ & (1u << 6)) != 0; }
    bool isBold() const { return (attrs_ & (1u << 0)) != 0; }
    bool isDim() const { return (attrs_ & (1u << 1)) != 0; }
    bool isReverse() const { return (attrs_ & (1u << 5)) != 0; }
    int width() const { return static_cast<int>((attrs_ >> kWidthShift) & 0x3u); }
    void setWidth(int width);

    static uint32_t encodeColor(const TermColor &color);
    static TermColor decodeColor(uint32_t packed);

private:
    static constexpr int kWidthShift = 8;
    static constexpr int kHyperlinkShift = 10;
    static constexpr uint32_t kHyperlinkMask = 0x3fffffu;

    uint32_t glyph_ = ' ';
    uint32_t fg_ = 0;
    uint32_t bg_ = 0;
    uint32_t attrs_ = (1u << kWidthShift);
};

static_assert(sizeof(CompactCell) == 16, "CompactCell must remain 16 bytes");

} // namespace zerminal
