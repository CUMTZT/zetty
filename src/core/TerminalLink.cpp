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

    QVector<TerminalLinkMatch> explicitLinks;
    for (int currentRow = result.startRow; currentRow <= result.endRow; ++currentRow) {
        const Row &line = rowAt(currentRow);
        int column = 0;
        while (column < columns) {
            const CompactCell cell = column < line.cells.size()
                ? line.cells.at(column)
                : CompactCell::blank();
            const quint32 linkId = cell.hyperlinkId();
            const QString uri = linkId ? emulator.hyperlinkUri(linkId) : QString();
            if (uri.isEmpty()) {
                ++column;
                continue;
            }
            const int startColumn = column;
            while (column < columns && column < line.cells.size()
                   && line.cells.at(column).hyperlinkId() == linkId) {
                ++column;
            }
            if (column <= startColumn) {
                ++column;
                continue;
            }
            const QUrl url(uri, QUrl::TolerantMode);
            if (!url.isValid() || url.isEmpty())
                continue;
            TerminalLinkMatch link;
            link.url = url;
            link.startRow = currentRow;
            link.startColumn = startColumn;
            link.endRow = currentRow;
            link.endColumn = column;
            link.hyperlinkId = linkId;
            if (!explicitLinks.isEmpty()) {
                TerminalLinkMatch &previous = explicitLinks.last();
                const bool fullWidthWrap = previous.endColumn >= columns;
                const bool wideGlyphWrap = previous.endColumn == columns - 1
                    && !line.cells.isEmpty() && line.cells.constFirst().width() == 2;
                if (previous.hyperlinkId == link.hyperlinkId
                    && previous.url == link.url
                    && previous.endRow == currentRow - 1
                    && rowAt(currentRow - 1).wrapped
                    && startColumn == 0
                    && (fullWidthWrap || wideGlyphWrap)) {
                    previous.endRow = currentRow;
                    previous.endColumn = column;
                    continue;
                }
            }
            explicitLinks.append(link);
        }
    }
    const auto positionLess = [](int rowA, int columnA, int rowB, int columnB) {
        return rowA < rowB || (rowA == rowB && columnA < columnB);
    };
    const auto overlapsExplicit = [&](const TerminalTextPosition &startPosition,
                                      const TerminalTextPosition &endPosition) {
        for (const TerminalLinkMatch &link : explicitLinks) {
            if (positionLess(startPosition.row, startPosition.column,
                             link.endRow, link.endColumn)
                && positionLess(link.startRow, link.startColumn,
                                endPosition.row, endPosition.column)) {
                return true;
            }
        }
        return false;
    };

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
        if (overlapsExplicit(startPosition, endPosition))
            continue;
        TerminalLinkMatch link;
        link.url = url;
        link.startRow = startPosition.row;
        link.startColumn = startPosition.column;
        link.endRow = endPosition.row;
        link.endColumn = endPosition.column;
        result.links.append(link);
    }
    result.links += explicitLinks;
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
