#pragma once

#include "core/TerminalEmulator.h"

#include <QFont>
#include <QFontMetricsF>
#include <QString>
#include <QtGlobal>

namespace zerminal {

/// Owns the terminal's regular/bold/italic/CJK font variants, their cached
/// metrics and the cell geometry derived from the base font.
class TerminalFontSet {
public:
    void configure(const QString &family, int fontSize, qreal lineHeight);

    const QFont &baseFont() const { return baseFont_; }
    const QFont &font(bool cjk, const CellAttributes &attrs) const;
    const QFontMetricsF &baseMetrics() const { return baseFontMetrics_; }
    const QFontMetricsF &metrics(bool cjk, const CellAttributes &attrs) const;

    qreal cellWidth() const { return cellWidth_; }
    qreal cellHeight() const { return cellHeight_; }
    qreal ascent() const { return fontAscent_; }
    qreal descent() const { return fontDescent_; }
    qreal lineHeight() const { return fontLineHeight_; }
    /// Incremented whenever configure() changes the font variants or metrics.
    int generation() const { return generation_; }

private:
    QFont baseFont_;
    QFont boldFont_;
    QFont italicFont_;
    QFont boldItalicFont_;
    QFont cjkFont_;
    QFont cjkBoldFont_;
    QFont cjkItalicFont_;
    QFont cjkBoldItalicFont_;
    QFontMetricsF baseFontMetrics_{QFont()};
    QFontMetricsF boldFontMetrics_{QFont()};
    QFontMetricsF italicFontMetrics_{QFont()};
    QFontMetricsF boldItalicFontMetrics_{QFont()};
    QFontMetricsF cjkFontMetrics_{QFont()};
    QFontMetricsF cjkBoldFontMetrics_{QFont()};
    QFontMetricsF cjkItalicFontMetrics_{QFont()};
    QFontMetricsF cjkBoldItalicFontMetrics_{QFont()};
    qreal cellWidth_ = 8.5;
    qreal cellHeight_ = 18.0;
    qreal fontAscent_ = 12.0;
    qreal fontDescent_ = 4.0;
    qreal fontLineHeight_ = 16.0;
    int generation_ = 0;
};

} // namespace zerminal
