#include "core/TerminalSearch.h"

#include "core/TerminalEmulator.h"

#include <QRegularExpression>
#include <QtGlobal>

#include <algorithm>

namespace zerminal {

namespace {

constexpr int kMaxTerminalMatches = 10000;

struct CellSpan {
    qsizetype textOffset = 0;
    int row = 0;
    int column = 0;
};

struct TextPosition {
    int row = 0;
    int column = 0;
};

void appendSearchableRow(const Row &row, int globalRow, int columns, QString *text,
                         QVector<CellSpan> *spans, TextPosition *lineEnd)
{
    int column = 0;
    while (column < columns && column < row.cells.size()) {
        const Cell &cell = row.cells.at(column);
        if (cell.width <= 0) {
            ++column;
            continue;
        }
        if (cell.attrs.hidden) {
            spans->append(CellSpan{text->size(), globalRow, column});
            text->append(QLatin1Char(' '));
            column += qMax(1, cell.width);
            if (lineEnd)
                *lineEnd = TextPosition{globalRow, column};
            continue;
        }
        if (!cell.glyph.isEmpty())
            spans->append(CellSpan{text->size(), globalRow, column});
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
        QRegularExpression::PatternOptions options =
            caseSensitive ? QRegularExpression::NoPatternOption
                          : QRegularExpression::CaseInsensitiveOption;
        expression.setPatternOptions(options);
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
        if (alternate)
            return emulator.screenRow(row);
        if (row < history)
            return emulator.historyRow(row);
        return emulator.screenRow(row - history);
    };

    int row = 0;
    while (row < totalRows && matches.size() < kMaxTerminalMatches) {
        int groupEnd = row;
        while (groupEnd + 1 < totalRows && rowAt(groupEnd).wrapped)
            ++groupEnd;

        QString text;
        QVector<CellSpan> spans;
        TextPosition lineEnd{groupEnd, 0};
        for (int current = row; current <= groupEnd; ++current) {
            appendSearchableRow(rowAt(current), current, emulator.cols(), &text,
                                &spans, &lineEnd);
        }

        const qsizetype originalSize = text.size();
        qsizetype length = originalSize;
        while (length > 0 && text.at(length - 1) == QLatin1Char(' '))
            --length;
        if (length == 0) {
            row = groupEnd + 1;
            continue;
        }
        auto positionForOffset = [&](qsizetype offset) -> TextPosition {
            if (offset >= length) {
                TextPosition boundary = lineEnd;
                if (length < originalSize) {
                    auto it = std::upper_bound(
                        spans.cbegin(), spans.cend(), length,
                        [](qsizetype value, const CellSpan &span) {
                            return value < span.textOffset;
                        });
                    if (it != spans.cbegin()) {
                        --it;
                        boundary = TextPosition{it->row, it->column};
                    }
                }
                return boundary;
            }
            if (spans.isEmpty())
                return lineEnd;
            auto it = std::upper_bound(
                spans.cbegin(), spans.cend(), offset,
                [](qsizetype value, const CellSpan &span) {
                    return value < span.textOffset;
                });
            if (it == spans.cbegin())
                return TextPosition{spans.first().row, spans.first().column};
            --it;
            return TextPosition{it->row, it->column};
        };
        text.truncate(static_cast<int>(length));

        auto appendMatch = [&](qsizetype index, qsizetype end) {
            if (matches.size() >= kMaxTerminalMatches)
                return false;
            const TextPosition startPosition = positionForOffset(index);
            const TextPosition endPosition = positionForOffset(end);
            TerminalSearchMatch match;
            match.row = startPosition.row;
            match.startColumn = startPosition.column;
            match.endRow = endPosition.row;
            match.endColumn = endPosition.column;
            matches.append(match);
            return matches.size() < kMaxTerminalMatches;
        };
        if (useRegularExpression) {
            QRegularExpressionMatchIterator iterator = expression.globalMatch(text);
            while (iterator.hasNext()) {
                const QRegularExpressionMatch match = iterator.next();
                if (match.capturedLength() > 0
                    && !appendMatch(match.capturedStart(), match.capturedEnd())) {
                    break;
                }
            }
        } else {
            qsizetype from = 0;
            for (;;) {
                const qsizetype index = text.indexOf(needle, from, sensitivity);
                if (index < 0)
                    break;
                const qsizetype end = index + needle.size();
                if (!appendMatch(index, end))
                    break;
                from = end;
            }
        }
        row = groupEnd + 1;
    }
    return matches;
}

} // namespace zerminal
