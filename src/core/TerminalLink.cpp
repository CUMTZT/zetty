#include "core/TerminalLink.h"

#include "core/TerminalEmulator.h"
#include "core/TerminalTextExtractor.h"

#include <QRegularExpression>
#include <QVector>

namespace zerminal {

namespace {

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
    const TerminalLogicalRange range = terminalLogicalLineRange(
        row, totalRows, rowAt, kMaxLinkContextRows, kMaxLinkContextRows);
    const int startRow = range.startRow;
    const int endRow = range.endRow;

    const int columns = emulator.cols();
    QString text;
    QVector<TerminalTextPosition> positions;
    TerminalTextPosition lineEnd;
    int clickIndex = -1;
    bool truncated = false;
    for (int currentRow = startRow; currentRow <= endRow && !truncated; ++currentRow) {
        TerminalTextRowOptions options;
        options.columns = columns;
        options.row = currentRow;
        options.hiddenAsSpace = true;
        options.maxChars = kMaxLinkTextChars;
        options.clickColumn = currentRow == row ? column : -1;
        options.initialLineEnd = lineEnd;
        const TerminalTextRowResult extracted = appendTerminalRowText(
            rowAt(currentRow), &text, nullptr, &positions, options);
        lineEnd = extracted.lineEnd;
        if (extracted.clickIndex >= 0)
            clickIndex = extracted.clickIndex;
        if (extracted.truncated)
            truncated = true;
    }

    int length = text.size();
    while (length > 0 && text.at(length - 1) == QLatin1Char(' '))
        --length;
    if (clickIndex < 0 || clickIndex >= length)
        return result;
    TerminalTextPosition endBoundary = lineEnd;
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
        const TerminalTextPosition startPosition = positions.at(start);
        const TerminalTextPosition endPosition = positions.at(end);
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
