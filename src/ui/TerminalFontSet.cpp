#include "ui/TerminalFontSet.h"

#include "ui/TerminalFont.h"

#include <cmath>

namespace zerminal {

void TerminalFontSet::configure(const QString &family, int fontSize, qreal lineHeight)
{
    QString resolvedFamily = family.trimmed();
    if (resolvedFamily.isEmpty())
        resolvedFamily = QStringLiteral("JetBrains Mono");
    baseFont_ = QFont(resolvedFamily);
    baseFont_.setPixelSize(qBound(8, fontSize, 48));
    baseFont_.setKerning(true);
    baseFont_.setStyleStrategy(terminalFontStyleStrategy());
    boldFont_ = baseFont_;
    boldFont_.setBold(true);
    italicFont_ = baseFont_;
    italicFont_.setItalic(true);
    boldItalicFont_ = baseFont_;
    boldItalicFont_.setBold(true);
    boldItalicFont_.setItalic(true);

    // Qt's CJK fallback glyphs are rasterized noticeably taller than the same
    // font in Chromium/xterm.js at the same pixel size.  Use a slightly smaller
    // fallback for CJK cells so the optical height stays close to Tabby without
    // changing the Latin glyph size.
    const int basePixelSize = baseFont_.pixelSize();
    const int cjkPixelSize = cjkFallbackPixelSize(baseFont_, basePixelSize);
    auto scaledCjkFont = [cjkPixelSize](const QFont &font) {
        QFont scaled = font;
        scaled.setPixelSize(cjkPixelSize);
        return scaled;
    };
    cjkFont_ = scaledCjkFont(baseFont_);
    cjkBoldFont_ = scaledCjkFont(boldFont_);
    cjkItalicFont_ = scaledCjkFont(italicFont_);
    cjkBoldItalicFont_ = scaledCjkFont(boldItalicFont_);
    baseFontMetrics_ = QFontMetricsF(baseFont_);
    boldFontMetrics_ = QFontMetricsF(boldFont_);
    italicFontMetrics_ = QFontMetricsF(italicFont_);
    boldItalicFontMetrics_ = QFontMetricsF(boldItalicFont_);
    cjkFontMetrics_ = QFontMetricsF(cjkFont_);
    cjkBoldFontMetrics_ = QFontMetricsF(cjkBoldFont_);
    cjkItalicFontMetrics_ = QFontMetricsF(cjkItalicFont_);
    cjkBoldItalicFontMetrics_ = QFontMetricsF(cjkBoldItalicFont_);

    cellWidth_ = baseFontMetrics_.horizontalAdvance(QLatin1Char('M'));
    if (cellWidth_ <= 1.0)
        cellWidth_ = qMax<qreal>(5.0, baseFontMetrics_.averageCharWidth());
    fontLineHeight_ = qMax<qreal>(1.0, baseFontMetrics_.height());
    fontAscent_ = baseFontMetrics_.ascent();
    fontDescent_ = baseFontMetrics_.descent();
    const qreal boundedLineHeight = qBound<qreal>(1.0, lineHeight, 2.0);
    cellHeight_ = qMax(fontLineHeight_, std::ceil(fontLineHeight_ * boundedLineHeight));
    ++generation_;
}

const QFont &TerminalFontSet::font(bool cjk, const CellAttributes &attrs) const
{
    if (cjk) {
        return attrs.bold
            ? (attrs.italic ? cjkBoldItalicFont_ : cjkBoldFont_)
            : (attrs.italic ? cjkItalicFont_ : cjkFont_);
    }
    return attrs.bold
        ? (attrs.italic ? boldItalicFont_ : boldFont_)
        : (attrs.italic ? italicFont_ : baseFont_);
}

const QFontMetricsF &TerminalFontSet::metrics(bool cjk,
                                              const CellAttributes &attrs) const
{
    if (cjk) {
        return attrs.bold
            ? (attrs.italic ? cjkBoldItalicFontMetrics_ : cjkBoldFontMetrics_)
            : (attrs.italic ? cjkItalicFontMetrics_ : cjkFontMetrics_);
    }
    return attrs.bold
        ? (attrs.italic ? boldItalicFontMetrics_ : boldFontMetrics_)
        : (attrs.italic ? italicFontMetrics_ : baseFontMetrics_);
}

} // namespace zerminal
