#pragma once

#include <QString>
#include <QVector>
#include <QtGlobal>

namespace zerminal {

struct Cell;
struct Row;

struct TerminalTextPosition {
    int row = 0;
    int column = 0;
};

struct TerminalTextCellSpan {
    qsizetype textOffset = 0;
    int row = 0;
    int column = 0;
};

struct TerminalLogicalRange {
    int startRow = 0;
    int endRow = 0;
};

struct TerminalTextRowOptions {
    int columns = 0;
    int row = 0;
    int firstColumn = 0;
    /// Inclusive last column, or -1 to continue up to columns.
    int lastColumnInclusive = -1;
    /// Replace hidden cells with a single space instead of their glyph.
    bool hiddenAsSpace = false;
    /// Stop before appending a cell if the text would exceed this many UTF-16
    /// code units.  A negative value disables the limit.
    qsizetype maxChars = -1;
    /// Column whose cell receives clickIndex in the result, or -1.
    int clickColumn = -1;
    TerminalTextPosition initialLineEnd;
    /// Optional pooled multi-codepoint glyphs for CompactCell decoding.
    const QVector<QString> *pooledGlyphs = nullptr;
};

struct TerminalTextRowResult {
    bool truncated = false;
    int clickIndex = -1;
    TerminalTextPosition lineEnd;
};

/// Appends the visible cells of one terminal row to text, optionally recording
/// one span per cell and one position per UTF-16 character.
TerminalTextRowResult appendTerminalRowText(
    const Row &row, QString *text, QVector<TerminalTextCellSpan> *spans,
    QVector<TerminalTextPosition> *charPositions,
    const TerminalTextRowOptions &options);

/// Finds the soft-wrapped logical line containing row.
template <typename RowAt>
TerminalLogicalRange terminalLogicalLineRange(int row, int totalRows, RowAt rowAt,
                                              int maxRowsBefore, int maxRowsAfter)
{
    int startRow = row;
    while (startRow > 0 && row - startRow < maxRowsBefore
           && rowAt(startRow - 1).wrapped) {
        --startRow;
    }
    int endRow = row;
    while (endRow + 1 < totalRows && endRow - row < maxRowsAfter
           && rowAt(endRow).wrapped) {
        ++endRow;
    }
    return TerminalLogicalRange{startRow, endRow};
}

} // namespace zerminal
