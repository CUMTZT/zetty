#include "core/TerminalSearch.h"

#include "core/TerminalEmulator.h"

#include <QRegularExpression>
#include <QtGlobal>

namespace zerminal {

namespace {

struct TextPosition {
    int row = 0;
    int column = 0;
};

void appendSearchableRow(const Row &row, int globalRow, int columns, QString *text,
                         QVector<TextPosition> *positions, TextPosition *lineEnd)
{
    int column = 0;
    while (column < columns && column < row.cells.size()) {
        const Cell &cell = row.cells.at(column);
        if (cell.width <= 0) {
            ++column;
            continue;
        }
        if (cell.attrs.hidden) {
            text->append(QLatin1Char(' '));
            positions->append(TextPosition{globalRow, column});
            column += qMax(1, cell.width);
            if (lineEnd)
                *lineEnd = TextPosition{globalRow, column};
            continue;
        }
        for (int i = 0; i < cell.glyph.size(); ++i)
            positions->append(TextPosition{globalRow, column});
        text->append(cell.glyph);
        column += qMax(1, cell.width);
        if (lineEnd)
            *lineEnd = TextPosition{globalRow, column};
    }
}

} // namespace

QVector<TerminalSearchMatch> findTerminalMatches(const TerminalEmulator &emulator,
                                                 const QString &needle,
                                                 bool caseSensitive,
                                                 bool useRegularExpression,
                                                 QString *error)
{
    QVector<TerminalSearchMatch> matches;
    if (error)
        error->clear();
    if (needle.isEmpty())
        return matches;

    QRegularExpression expression;
    if (useRegularExpression) {
        expression.setPattern(needle);
        expression.setPatternOptions(
            caseSensitive ? QRegularExpression::NoPatternOption
                          : QRegularExpression::CaseInsensitiveOption);
        if (!expression.isValid()) {
            if (error)
                *error = expression.errorString();
            return matches;
        }
    }
    const Qt::CaseSensitivity sensitivity =
        caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    const bool alternate = emulator.isAlternateScreen();
    const int history = emulator.historySize();
    const int rows = emulator.rows();
    const int totalRows = alternate ? rows : history + rows;
    auto rowAt = [&](int row) -> const Row & {
        if (alternate) {
            return emulator.screenRow(row);
        }
        if (row < history)
            return emulator.historyRow(row);
        return emulator.screenRow(row - history);
    };

    int row = 0;
    while (row < totalRows) {
        int groupEnd = row;
        while (groupEnd + 1 < totalRows && rowAt(groupEnd).wrapped)
            ++groupEnd;

        QString text;
        QVector<TextPosition> positions;
        TextPosition lineEnd{groupEnd, 0};
        for (int current = row; current <= groupEnd; ++current) {
            appendSearchableRow(rowAt(current), current, emulator.cols(), &text,
                                &positions, &lineEnd);
        }

        int length = text.size();
        while (length > 0 && text.at(length - 1) == QLatin1Char(' '))
            --length;
        if (length == 0) {
            row = groupEnd + 1;
            continue;
        }
        TextPosition endBoundary = lineEnd;
        if (length < text.size())
            endBoundary = positions.at(length);
        text.truncate(length);
        positions.resize(length);
        positions.append(endBoundary);

        auto appendMatch = [&](int index, int end) {
            TerminalSearchMatch match;
            match.row = positions.at(index).row;
            match.startColumn = positions.at(index).column;
            match.endRow = positions.at(end).row;
            match.endColumn = positions.at(end).column;
            matches.append(match);
        };
        if (useRegularExpression) {
            QRegularExpressionMatchIterator iterator = expression.globalMatch(text);
            while (iterator.hasNext()) {
                const QRegularExpressionMatch match = iterator.next();
                if (match.capturedLength() > 0)
                    appendMatch(match.capturedStart(), match.capturedEnd());
            }
        } else {
            int from = 0;
            for (;;) {
                const int index = text.indexOf(needle, from, sensitivity);
                if (index < 0)
                    break;
                const int end = index + needle.size();
                appendMatch(index, end);
                from = end;
            }
        }
        row = groupEnd + 1;
    }
    return matches;
}

} // namespace zerminal
