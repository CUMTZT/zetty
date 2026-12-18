#include "core/TerminalLink.h"

#include "core/TerminalEmulator.h"

#include <QRegularExpression>

namespace zerminal {

namespace {

int trimUrlEnd(const QString &text, int start, int end)
{
    while (end > start) {
        const QChar ch = text.at(end - 1);
        if (ch == QLatin1Char('.') || ch == QLatin1Char(',')
            || ch == QLatin1Char(';') || ch == QLatin1Char(':')
            || ch == QLatin1Char('!') || ch == QLatin1Char('?')) {
            --end;
            continue;
        }
        if (ch == QLatin1Char(')') || ch == QLatin1Char(']')
            || ch == QLatin1Char('}')) {
            const QChar opening = ch == QLatin1Char(')') ? QLatin1Char('(')
                                  : ch == QLatin1Char(']') ? QLatin1Char('[')
                                                           : QLatin1Char('{');
            const QString candidate = text.mid(start, end - start);
            if (candidate.count(ch) > candidate.count(opening)) {
                --end;
                continue;
            }
        }
        break;
    }
    return end;
}

} // namespace

QUrl terminalUrlAt(const TerminalEmulator &emulator, int row, int column)
{
    if (row < 0 || column < 0 || column >= emulator.cols())
        return {};
    const bool alternate = emulator.isAlternateScreen();
    const int history = emulator.historySize();
    const int rows = emulator.rows();
    const int totalRows = alternate ? rows : history + rows;
    if (row >= totalRows)
        return {};

    auto rowAt = [&](int index) -> const Row & {
        if (alternate)
            return emulator.screenRow(index);
        if (index < history)
            return emulator.historyRow(index);
        return emulator.screenRow(index - history);
    };

    int startRow = row;
    while (startRow > 0 && rowAt(startRow - 1).wrapped)
        --startRow;
    int endRow = startRow;
    while (endRow + 1 < totalRows && rowAt(endRow).wrapped)
        ++endRow;

    const int columns = emulator.cols();
    QString text;
    int clickIndex = -1;
    for (int currentRow = startRow; currentRow <= endRow; ++currentRow) {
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
            text.append(cell.attrs.hidden ? QStringLiteral(" ") : cell.glyph);
            currentColumn += width;
        }
    }

    int length = text.size();
    while (length > 0 && text.at(length - 1) == QLatin1Char(' '))
        --length;
    if (clickIndex < 0 || clickIndex >= length)
        return {};
    text.truncate(length);

    static const QRegularExpression expression(
        QStringLiteral("\\b(?:https?|ftp)://[^\\s<>\"'`]+"),
        QRegularExpression::CaseInsensitiveOption);
    QRegularExpressionMatchIterator iterator = expression.globalMatch(text);
    while (iterator.hasNext()) {
        const QRegularExpressionMatch match = iterator.next();
        const int start = match.capturedStart();
        const int end = trimUrlEnd(text, start, match.capturedEnd());
        if (clickIndex < start || clickIndex >= end)
            continue;
        const QUrl url(text.mid(start, end - start), QUrl::TolerantMode);
        if (url.isValid() && !url.scheme().isEmpty())
            return url;
        return {};
    }
    return {};
}

} // namespace zerminal
