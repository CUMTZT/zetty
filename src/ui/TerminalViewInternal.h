#pragma once

#include "core/TerminalEmulator.h"

#include <QColor>
#include <QString>
#include <Qt>

namespace zerminal {

namespace terminal_view {

constexpr qreal kPadLeft = 18.0;
constexpr qreal kPadRight = 6.0;
constexpr qreal kPadTop = 14.0;
constexpr qreal kPadBottom = 10.0;
constexpr qreal kScrollGutter = 14.0;
constexpr qreal kCornerRadius = 0.0;
constexpr int kLinesPerWheelNotch = 3;
constexpr qint64 kMaxPasteBytes = 4 * 1024 * 1024;
constexpr qint64 kMaxQueuedInputBytes = 8 * 1024 * 1024;
constexpr qint64 kMaxTerminalReplyBytes = 1 * 1024 * 1024;
constexpr qint64 kInputChunkBytes = 256 * 1024;

inline bool isWordCharacter(QChar ch)
{
    if (ch.isLetterOrNumber())
        return true;
    static const QString extra = QStringLiteral("_-./:@~?#%&+=");
    return extra.contains(ch);
}

inline int cellWordClass(const CompactCell &cell,
                         const QVector<QString> *pooledGlyphs)
{
    if (cell.width() == 0)
        return 2; // continuation of a wide glyph belongs to the same run
    QChar ch = QLatin1Char(' ');
    if (cell.glyphInPool()) {
        const QString &glyph = TerminalGlyphPool::glyphFrom(
            pooledGlyphs, cell.rawGlyph() & TerminalGlyphPool::kIndexMask);
        if (!glyph.isEmpty())
            ch = glyph.at(0);
    } else if (cell.rawGlyph() != 0) {
        ch = cell.rawGlyph() <= 0xffffu
            ? QChar(static_cast<ushort>(cell.rawGlyph()))
            : QChar::highSurrogate(cell.rawGlyph());
    }
    if (ch.isSpace())
        return 0;
    if (isWordCharacter(ch))
        return 2;
    return 1;
}

inline bool utf8EncodedSizeExceeds(const QString &text, qint64 limit)
{
    qint64 total = 0;
    for (int i = 0; i < text.size(); ++i) {
        const ushort unit = text.at(i).unicode();
        int bytes = 1;
        if (unit >= 0xD800 && unit <= 0xDBFF && i + 1 < text.size()) {
            const ushort next = text.at(i + 1).unicode();
            if (next >= 0xDC00 && next <= 0xDFFF) {
                bytes = 4;
                ++i;
            } else {
                bytes = 3;
            }
        } else if (unit >= 0x800) {
            bytes = 3;
        } else if (unit >= 0x80) {
            bytes = 2;
        }
        total += bytes;
        if (total > limit)
            return true;
    }
    return false;
}

} // namespace terminal_view

} // namespace zerminal
