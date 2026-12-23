#include "core/TerminalSearch.h"

#include "core/TerminalEmulator.h"
#include "core/TerminalTextExtractor.h"

#include <QRegularExpression>
#include <QtGlobal>

#include <algorithm>

namespace zerminal {

namespace {

constexpr int kMaxTerminalMatches = 10000;

template <typename RowAt>
QVector<TerminalSearchMatch> searchTerminalRows(
    int columns, int totalRows, RowAt rowAt, const QString &needle,
    bool caseSensitive, bool useRegularExpression, QString *error,
    const std::atomic<bool> *cancel)
{
    QVector<TerminalSearchMatch> matches;
    if (error)
        error->clear();
    if (needle.isEmpty())
        return matches;
    auto isCancelled = [cancel]() {
        return cancel && cancel->load(std::memory_order_relaxed);
    };
    if (isCancelled())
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

    QString text;
    QVector<TerminalTextCellSpan> spans;
    int row = 0;
    while (row < totalRows && matches.size() < kMaxTerminalMatches) {
        if (isCancelled())
            return matches;
        const TerminalLogicalRange range =
            terminalLogicalLineRange(row, totalRows, rowAt, 0, totalRows);
        const int groupEnd = range.endRow;

        text.clear();
        spans.clear();
        TerminalTextPosition lineEnd{groupEnd, 0};
        for (int current = row; current <= groupEnd; ++current) {
            if (isCancelled())
                return matches;
            TerminalTextRowOptions options;
            options.columns = columns;
            options.row = current;
            options.hiddenAsSpace = true;
            options.initialLineEnd = lineEnd;
            const TerminalTextRowResult extracted = appendTerminalRowText(
                rowAt(current), &text, &spans, nullptr, options);
            lineEnd = extracted.lineEnd;
        }

        const qsizetype originalSize = text.size();
        qsizetype length = originalSize;
        while (length > 0 && text.at(length - 1) == QLatin1Char(' '))
            --length;
        if (length == 0) {
            row = groupEnd + 1;
            continue;
        }
        auto positionForOffset = [&](qsizetype offset) -> TerminalTextPosition {
            if (offset >= length) {
                TerminalTextPosition boundary = lineEnd;
                if (length < originalSize) {
                    auto it = std::upper_bound(
                        spans.cbegin(), spans.cend(), length,
                        [](qsizetype value, const TerminalTextCellSpan &span) {
                            return value < span.textOffset;
                        });
                    if (it != spans.cbegin()) {
                        --it;
                        boundary = TerminalTextPosition{it->row, it->column};
                    }
                }
                return boundary;
            }
            if (spans.isEmpty())
                return lineEnd;
            auto it = std::upper_bound(
                spans.cbegin(), spans.cend(), offset,
                [](qsizetype value, const TerminalTextCellSpan &span) {
                    return value < span.textOffset;
                });
            if (it == spans.cbegin()) {
                return TerminalTextPosition{spans.first().row, spans.first().column};
            }
            --it;
            return TerminalTextPosition{it->row, it->column};
        };
        text.truncate(static_cast<int>(length));

        auto appendMatch = [&](qsizetype index, qsizetype end) {
            if (matches.size() >= kMaxTerminalMatches)
                return false;
            const TerminalTextPosition startPosition = positionForOffset(index);
            const TerminalTextPosition endPosition = positionForOffset(end);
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
                if (isCancelled())
                    return matches;
                const QRegularExpressionMatch match = iterator.next();
                if (match.capturedLength() > 0
                    && !appendMatch(match.capturedStart(), match.capturedEnd())) {
                    break;
                }
            }
        } else {
            qsizetype from = 0;
            for (;;) {
                if (isCancelled())
                    return matches;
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

} // namespace

TerminalSearchBuffer snapshotTerminalSearchBuffer(const TerminalEmulator &emulator)
{
    TerminalSearchBuffer buffer;
    buffer.columns = emulator.cols();
    const bool alternate = emulator.isAlternateScreen();
    if (alternate) {
        const int rows = emulator.rows();
        buffer.rows.reserve(rows);
        for (int row = 0; row < rows; ++row)
            buffer.rows.append(emulator.screenRow(row));
    } else {
        const int history = emulator.historySize();
        const int rows = emulator.rows();
        buffer.rows.reserve(history + rows);
        for (int row = 0; row < history; ++row)
            buffer.rows.append(emulator.historyRow(row));
        for (int row = 0; row < rows; ++row)
            buffer.rows.append(emulator.screenRow(row));
    }
    return buffer;
}

QVector<TerminalSearchMatch> findTerminalMatches(const TerminalEmulator &emulator,
                                                 const QString &needle,
                                                 bool caseSensitive,
                                                 bool useRegularExpression,
                                                 QString *error)
{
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
    return searchTerminalRows(emulator.cols(), totalRows, rowAt, needle,
                              caseSensitive, useRegularExpression, error, nullptr);
}

QVector<TerminalSearchMatch> findTerminalMatches(const TerminalSearchBuffer &buffer,
                                                 const QString &needle,
                                                 bool caseSensitive,
                                                 bool useRegularExpression,
                                                 QString *error,
                                                 const std::atomic<bool> *cancel)
{
    auto rowAt = [&](int row) -> const Row & {
        return buffer.rows.at(row);
    };
    return searchTerminalRows(buffer.columns, static_cast<int>(buffer.rows.size()),
                              rowAt, needle, caseSensitive, useRegularExpression,
                              error, cancel);
}

} // namespace zerminal
