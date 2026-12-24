#include "core/TerminalTextExtractor.h"

#include "core/TerminalEmulator.h"

#include <QtGlobal>

namespace zerminal {

TerminalTextRowResult appendTerminalRowText(
    const Row &row, QString *text, QVector<TerminalTextCellSpan> *spans,
    QVector<TerminalTextPosition> *charPositions,
    const TerminalTextRowOptions &options)
{
    TerminalTextRowResult result;
    result.lineEnd = options.initialLineEnd;
    if (!text)
        return result;

    int column = qMax(0, options.firstColumn);
    const int limit = qMin(options.columns, static_cast<int>(row.cells.size()));
    while (column < limit
           && (options.lastColumnInclusive < 0
               || column <= options.lastColumnInclusive)) {
        const CompactCell &cell = row.cells.at(column);
        if (cell.width() <= 0) {
            ++column;
            continue;
        }
        const int width = qMax(1, cell.width());
        if (options.clickColumn >= column
            && options.clickColumn < column + width) {
            result.clickIndex = static_cast<int>(text->size());
        }
        const bool hidden = options.hiddenAsSpace && cell.isHidden();
        const qsizetype glyphSize =
            hidden ? 1 : cell.glyphSize(options.pooledGlyphs);
        if (options.maxChars >= 0
            && text->size() + glyphSize > options.maxChars) {
            result.truncated = true;
            break;
        }
        if (spans && (hidden || glyphSize > 0)) {
            spans->append(TerminalTextCellSpan{text->size(), options.row, column});
        }
        if (charPositions) {
            const int count = static_cast<int>(glyphSize);
            for (int i = 0; i < count; ++i)
                charPositions->append(TerminalTextPosition{options.row, column});
        }
        if (hidden)
            text->append(QLatin1Char(' '));
        else
            cell.appendGlyphTo(text, options.pooledGlyphs);
        column += width;
        result.lineEnd = TerminalTextPosition{options.row, column};
    }
    return result;
}

} // namespace zerminal
