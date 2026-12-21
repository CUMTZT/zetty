#include "core/TerminalLink.h"

#include "core/TerminalEmulator.h"

#include <QRegularExpression>
#include <QVector>

namespace zerminal {

namespace {

struct TextPosition {
    int row = 0;
    int column = 0;
};

int trimUrlEnd(const QString &text, int start, int end)
{
    int roundOpen = 0;
    int roundClose = 0;
    int squareOpen = 0;
    int squareClose = 0;
    int curlyOpen = 0;
    int curlyClose = 0;
    for (int i = start; i < end; ++i) {
        const QChar c = text.at(i);
        if (c == QLatin1Char('('))
            ++roundOpen;
        else if (c == QLatin1Char(')'))
            ++roundClose;
        else if (c == QLatin1Char('['))
            ++squareOpen;
        else if (c == QLatin1Char(']'))
            ++squareClose;
        else if (c == QLatin1Char('{'))
            ++curlyOpen;
        else if (c == QLatin1Char('}'))
            ++curlyClose;
    }
    while (end > start) {
        const QChar ch = text.at(end - 1);
        if (ch == QLatin1Char('.') || ch == QLatin1Char(',')
            || ch == QLatin1Char(';') || ch == QLatin1Char(':')
            || ch == QLatin1Char('!') || ch == QLatin1Char('?')) {
            --end;
            continue;
        }
        if (ch == QLatin1Char(')') && roundClose > roundOpen) {
            --roundClose;
            --end;
            continue;
        }
        if (ch == QLatin1Char(']') && squareClose > squareOpen) {
            --squareClose;
            --end;
            continue;
        }
        if (ch == QLatin1Char('}') && curlyClose > curlyOpen) {
            --curlyClose;
            --end;
            continue;
        }
        break;
    }
    return end;
}

} // namespace

TerminalLinkMatch terminalLinkAt(const TerminalEmulator &emulator, int row,
                                 int column)
{
    TerminalLinkMatch result;
    if (row < 0 || column < 0 || column >= emulator.cols())
        return result;
    const bool alternate = emulator.isAlternateScreen();
    const int history = emulator.historySize();
    const int rows = emulator.rows();
    const int totalRows = alternate ? rows : history + rows;
    if (row >= totalRows)
        return result;

    auto rowAt = [&](int index) -> const Row & {
        if (alternate)
            return emulator.screenRow(index);
        if (index < history)
            return emulator.historyRow(index);
        return emulator.screenRow(index - history);
    };

    constexpr int kMaxLinkContextRows = 20;
    constexpr int kMaxLinkTextChars = 8192;
    int startRow = row;
    while (startRow > 0 && row - startRow < kMaxLinkContextRows
           && rowAt(startRow - 1).wrapped) {
        --startRow;
    }
    int endRow = row;
    while (endRow + 1 < totalRows && endRow - row < kMaxLinkContextRows
           && rowAt(endRow).wrapped) {
        ++endRow;
    }

    const int columns = emulator.cols();
    QString text;
    QVector<TextPosition> positions;
    TextPosition lineEnd;
    int clickIndex = -1;
    bool truncated = false;
    for (int currentRow = startRow; currentRow <= endRow && !truncated; ++currentRow) {
        const Row &line = rowAt(currentRow);
        int currentColumn = 0;
        while (currentColumn < columns && currentColumn < line.cells.size()) {
            const Cell &cell = line.cells.at(currentColumn);
            if (cell.width <= 0) {
                ++currentColumn;
                continue;
            }
            const int width = qMax(1, cell.width);
            if (currentRow == row && column >= currentColumn
                && column < currentColumn + width) {
                clickIndex = text.size();
            }
            const QString glyph = cell.attrs.hidden ? QStringLiteral(" ") : cell.glyph;
            if (text.size() + glyph.size() > kMaxLinkTextChars) {
                truncated = true;
                break;
            }
            if (cell.attrs.hidden) {
                text.append(QLatin1Char(' '));
                positions.append(TextPosition{currentRow, currentColumn});
            } else {
                for (int i = 0; i < cell.glyph.size(); ++i)
                    positions.append(TextPosition{currentRow, currentColumn});
                text.append(cell.glyph);
            }
            currentColumn += width;
            lineEnd = TextPosition{currentRow, currentColumn};
        }
    }

    int length = text.size();
    while (length > 0 && text.at(length - 1) == QLatin1Char(' '))
        --length;
    if (clickIndex < 0 || clickIndex >= length)
        return result;
    TextPosition endBoundary = lineEnd;
    if (length < text.size())
        endBoundary = positions.at(length);
    text.truncate(length);
    positions.resize(length);
    positions.append(endBoundary);

    static const QRegularExpression expression(
        QStringLiteral("\\b(?:(?:https?|ftp)://|www\\.)[^\\s<>\"'`]+"),
        QRegularExpression::CaseInsensitiveOption);
    QRegularExpressionMatchIterator iterator = expression.globalMatch(text);
    while (iterator.hasNext()) {
        const QRegularExpressionMatch match = iterator.next();
        const int start = match.capturedStart();
        const int rawEnd = match.capturedEnd();
        if (truncated && rawEnd >= text.size())
            continue;
        const int end = trimUrlEnd(text, start, rawEnd);
        if (clickIndex < start || clickIndex >= end)
            continue;
        QString value = text.mid(start, end - start);
        if (value.startsWith(QStringLiteral("www."), Qt::CaseInsensitive))
            value.prepend(QStringLiteral("http://"));
        const QUrl url(value, QUrl::TolerantMode);
        if (!url.isValid() || url.scheme().isEmpty())
            return result;
        const TextPosition startPosition = positions.at(start);
        const TextPosition endPosition = positions.at(end);
        result.url = url;
        result.startRow = startPosition.row;
        result.startColumn = startPosition.column;
        result.endRow = endPosition.row;
        result.endColumn = endPosition.column;
        return result;
    }
    return result;
}

} // namespace zerminal
