#pragma once

#include "core/TerminalEmulator.h"

#include <QColor>
#include <QPair>
#include <QPoint>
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

inline QPair<QPoint, QPoint> normalizedSelection(const QPoint &a, const QPoint &b)
{
    if (a.y() < b.y() || (a.y() == b.y() && a.x() <= b.x()))
        return qMakePair(a, b);
    return qMakePair(b, a);
}

inline QColor blendColor(const QColor &a, const QColor &b, qreal amount)
{
    QColor result;
    result.setRedF(a.redF() * (1.0 - amount) + b.redF() * amount);
    result.setGreenF(a.greenF() * (1.0 - amount) + b.greenF() * amount);
    result.setBlueF(a.blueF() * (1.0 - amount) + b.blueF() * amount);
    return result;
}

inline bool isWordCharacter(QChar ch)
{
    if (ch.isLetterOrNumber())
        return true;
    static const QString extra = QStringLiteral("_-./:@~?#%&+=");
    return extra.contains(ch);
}

inline bool terminalControlDown(Qt::KeyboardModifiers modifiers)
{
#ifdef Q_OS_MACOS
    // Qt maps the physical Control key to MetaModifier and the Command key
    // to ControlModifier on macOS.  Terminal input follows the physical key.
    return modifiers.testFlag(Qt::MetaModifier);
#else
    return modifiers.testFlag(Qt::ControlModifier);
#endif
}

inline bool terminalAltDown(Qt::KeyboardModifiers modifiers)
{
#ifdef Q_OS_MACOS
    return modifiers.testFlag(Qt::AltModifier);
#else
    return modifiers.testFlag(Qt::AltModifier) || modifiers.testFlag(Qt::MetaModifier);
#endif
}

inline bool terminalCommandDown(Qt::KeyboardModifiers modifiers)
{
#ifdef Q_OS_MACOS
    return modifiers.testFlag(Qt::ControlModifier);
#else
    Q_UNUSED(modifiers);
    return false;
#endif
}

inline int cellWordClass(const Cell &cell)
{
    if (cell.width == 0)
        return 2; // continuation of a wide glyph belongs to the same run
    const QChar ch = cell.glyph.isEmpty() ? QLatin1Char(' ') : cell.glyph.at(0);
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
