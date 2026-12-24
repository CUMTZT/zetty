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

TerminalLinkLine terminalLinksInLine(const TerminalEmulator &emulator, int row,
                                     int maxContextRows)
{
    TerminalLinkLine result;
    const bool alternate = emulator.isAlternateScreen();
    const int history = emulator.historySize();
    const int totalRows = alternate ? emulator.rows() : history + emulator.rows();
    if (row < 0 || row >= totalRows || emulator.cols() <= 0)
        return result;

    auto rowAt = [&](int index) -> const Row & {
        if (alternate)
            return emulator.screenRow(index);
        if (index < history)
            return emulator.historyRow(index);
        return emulator.screenRow(index - history);
    };

    constexpr int kMaxLinkTextChars = 8192;
    const int boundedContext = qMax(0, maxContextRows);
    const TerminalLogicalRange range = terminalLogicalLineRange(
        row, totalRows, rowAt, boundedContext, boundedContext);
    result.startRow = range.startRow;
    result.endRow = range.endRow;
    result.contextTruncated =
        (range.startRow > 0 && rowAt(range.startRow - 1).wrapped)
        || (range.endRow + 1 < totalRows && rowAt(range.endRow).wrapped);

    const int columns = emulator.cols();
    QString text;
    QVector<TerminalTextPosition> positions;
    TerminalTextPosition lineEnd;
    bool truncated = false;
    for (int currentRow = result.startRow;
         currentRow <= result.endRow && !truncated; ++currentRow) {
        TerminalTextRowOptions options;
        options.columns = columns;
        options.row = currentRow;
        options.hiddenAsSpace = true;
        options.maxChars = kMaxLinkTextChars;
        options.initialLineEnd = lineEnd;
        options.pooledGlyphs = &emulator.glyphPool().pooledGlyphs();
        const TerminalTextRowResult extracted = appendTerminalRowText(
            rowAt(currentRow), &text, nullptr, &positions, options);
        lineEnd = extracted.lineEnd;
        if (extracted.truncated)
            truncated = true;
    }

    int length = static_cast<int>(text.size());
    while (length > 0 && text.at(length - 1) == QLatin1Char(' '))
        --length;
    if (length <= 0)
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
        if (end <= start)
            continue;
        QString value = text.mid(start, end - start);
        if (value.startsWith(QStringLiteral("www."), Qt::CaseInsensitive))
            value.prepend(QStringLiteral("http://"));
        const QUrl url(value, QUrl::TolerantMode);
        if (!url.isValid() || url.scheme().isEmpty())
            continue;
        const TerminalTextPosition startPosition = positions.at(start);
        const TerminalTextPosition endPosition = positions.at(end);
        TerminalLinkMatch link;
        link.url = url;
        link.startRow = startPosition.row;
        link.startColumn = startPosition.column;
        link.endRow = endPosition.row;
        link.endColumn = endPosition.column;
        result.links.append(link);
    }
    return result;
}

TerminalLinkMatch terminalLinkAt(const TerminalEmulator &emulator, int row,
                                 int column)
{
    if (row < 0 || column < 0 || column >= emulator.cols())
        return TerminalLinkMatch();
    const TerminalLinkLine line = terminalLinksInLine(emulator, row);
    for (const TerminalLinkMatch &link : line.links) {
        if (terminalLinkContains(link, row, column))
            return link;
    }
    return TerminalLinkMatch();
}

} // namespace zerminal
