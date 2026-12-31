#include "core/TerminalSearch.h"

#include "core/TerminalEmulator.h"
#include "core/TerminalTextExtractor.h"

#include <QRegularExpression>
#include <QtGlobal>

#include <algorithm>
#include <QCoreApplication>

namespace zetty {

namespace {

constexpr int kMaxTerminalMatches = 10000;
constexpr int kMaxRegexPatternLength = 512;
constexpr qint64 kMaxRegexRepeat = 1000;
constexpr int kMaxConsecutiveOverlappingUnbounded = 3;

bool validateRegexPolicy(const QString &pattern, QString *error)
{
    const int length = static_cast<int>(pattern.size());
    const auto reject = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    if (length > kMaxRegexPatternLength) {
        return reject(QCoreApplication::translate("zetty", "正则表达式过长（上限 %1 个字符）")
                          .arg(kMaxRegexPatternLength));
    }

    struct GroupFrame {
        bool containsQuantifier = false;
        bool containsAlternation = false;
        QString lastQuantifiedToken;
        int repeatQuantifiedRun = 0;
    };
    struct LastAtom {
        bool isGroup = false;
        bool containsQuantifier = false;
        bool containsAlternation = false;
        QString token;
    };

    GroupFrame rootFrame;
    QVector<GroupFrame> stack;
    LastAtom last;
    const auto currentFrame = [&]() -> GroupFrame & {
        return stack.isEmpty() ? rootFrame : stack.last();
    };
    const auto resetOverlapRun = [&]() {
        GroupFrame &frame = currentFrame();
        frame.lastQuantifiedToken.clear();
        frame.repeatQuantifiedRun = 0;
    };
    const auto flushUnquantifiedAtom = [&]() {
        if (last.isGroup || !last.token.isEmpty())
            resetOverlapRun();
    };
    const auto noteQuantifier = [&](bool unbounded, bool possessive) {
        if (!stack.isEmpty())
            stack.last().containsQuantifier = true;
        if (!unbounded || possessive || last.token.isEmpty()) {
            resetOverlapRun();
            return true;
        }
        GroupFrame &frame = currentFrame();
        if (frame.lastQuantifiedToken == last.token) {
            ++frame.repeatQuantifiedRun;
        } else {
            frame.lastQuantifiedToken = last.token;
            frame.repeatQuantifiedRun = 1;
        }
        if (frame.repeatQuantifiedRun >= kMaxConsecutiveOverlappingUnbounded) {
            return reject(
                QCoreApplication::translate("zetty", "正则表达式包含连续重叠的无界量词，已拒绝执行"));
        }
        return true;
    };
    const auto isHighRiskGroup = [](const LastAtom &atom) {
        return atom.isGroup
            && (atom.containsQuantifier || atom.containsAlternation);
    };

    int i = 0;
    while (i < length) {
        const QChar ch = pattern.at(i);
        if (ch == QLatin1Char('\\')) {
            if (i + 1 >= length)
                break;
            const QChar next = pattern.at(i + 1);
            if (next == QLatin1Char('Q')) {
                const int quoteStart = i + 2;
                const int end = pattern.indexOf(QStringLiteral("\\E"), quoteStart);
                if (end < 0) {
                    // An unterminated \Q quotes the remainder as a literal.
                    if (quoteStart < length) {
                        flushUnquantifiedAtom();
                        last = LastAtom();
                    }
                    i = length;
                } else {
                    // Empty \Q\E is a zero-width marker and leaves the previous
                    // atom in place for a following quantifier.
                    if (end > quoteStart) {
                        flushUnquantifiedAtom();
                        last = LastAtom();
                    }
                    i = end + 2;
                }
                continue;
            }
            if (next == QLatin1Char('E')) {
                // Stray \E is a zero-width marker and must not hide the
                // previous atom from quantifier policy checks.
                i += 2;
                continue;
            }
            if (next.isDigit() && next != QLatin1Char('0')) {
                return reject(
                    QCoreApplication::translate("zetty", "正则表达式包含反向引用，已拒绝执行"));
            }
            if (next == QLatin1Char('k') || next == QLatin1Char('g')) {
                return reject(
                    QCoreApplication::translate("zetty", "正则表达式包含反向引用或子程序调用，已拒绝执行"));
            }
            const int atomStart = i;
            if ((next == QLatin1Char('p') || next == QLatin1Char('P')
                 || next == QLatin1Char('N') || next == QLatin1Char('x'))
                && i + 2 < length
                && pattern.at(i + 2) == QLatin1Char('{')) {
                const int end = pattern.indexOf(QLatin1Char('}'), i + 3);
                i = end < 0 ? length : end + 1;
            } else {
                i += 2;
            }
            flushUnquantifiedAtom();
            last = LastAtom();
            last.token = pattern.mid(atomStart, i - atomStart);
            continue;
        }
        if (ch == QLatin1Char('[')) {
            const int atomStart = i;
            int cursor = i + 1;
            if (cursor < length && pattern.at(cursor) == QLatin1Char('^'))
                ++cursor;
            if (cursor < length && pattern.at(cursor) == QLatin1Char(']'))
                ++cursor;
            while (cursor < length) {
                if (pattern.at(cursor) == QLatin1Char('\\')) {
                    cursor += 2;
                    continue;
                }
                if (pattern.at(cursor) == QLatin1Char(']')) {
                    ++cursor;
                    break;
                }
                ++cursor;
            }
            i = qMin(cursor, length);
            flushUnquantifiedAtom();
            last = LastAtom();
            last.token = pattern.mid(atomStart, i - atomStart);
            continue;
        }
        if (ch == QLatin1Char('(')) {
            if (i + 1 < length && pattern.at(i + 1) == QLatin1Char('*')) {
                return reject(
                    QCoreApplication::translate("zetty", "正则表达式包含不支持的控制动词，已拒绝执行"));
            }
            int cursor = i + 1;
            if (cursor < length && pattern.at(cursor) == QLatin1Char('?')) {
                ++cursor;
                if (cursor >= length)
                    break;
                const QChar kind = pattern.at(cursor);
                if (kind == QLatin1Char(':') || kind == QLatin1Char('=')
                    || kind == QLatin1Char('!') || kind == QLatin1Char('>')
                    || kind == QLatin1Char('|')) {
                    ++cursor;
                } else if (kind == QLatin1Char('#')) {
                    // Comments are zero-width; keep the previous atom so a
                    // following quantifier cannot bypass the group risk test.
                    const int end = pattern.indexOf(QLatin1Char(')'), cursor + 1);
                    i = end < 0 ? length : end + 1;
                    continue;
                } else if (kind == QLatin1Char('<')) {
                    if (cursor + 1 < length
                        && (pattern.at(cursor + 1) == QLatin1Char('=')
                            || pattern.at(cursor + 1) == QLatin1Char('!'))) {
                        cursor += 2;
                    } else {
                        const int end = pattern.indexOf(QLatin1Char('>'), cursor + 1);
                        if (end < 0)
                            break;
                        cursor = end + 1;
                    }
                } else if (kind == QLatin1Char('\'')) {
                    const int end =
                        pattern.indexOf(QLatin1Char('\''), cursor + 1);
                    if (end < 0)
                        break;
                    cursor = end + 1;
                } else if (kind == QLatin1Char('P')) {
                    if (cursor + 1 >= length)
                        break;
                    const QChar nextKind = pattern.at(cursor + 1);
                    if (nextKind == QLatin1Char('=') || nextKind == QLatin1Char('>')) {
                        return reject(
                            QCoreApplication::translate("zetty", "正则表达式包含反向引用或子程序调用，已拒绝执行"));
                    }
                    if (nextKind != QLatin1Char('<')) {
                        return reject(
                            QCoreApplication::translate("zetty", "正则表达式包含不支持的扩展分组结构，已拒绝执行"));
                    }
                    const int end = pattern.indexOf(QLatin1Char('>'), cursor + 2);
                    if (end < 0)
                        break;
                    cursor = end + 1;
                } else {
                    const auto isAllowedInlineFlag = [](QChar flag) {
                        switch (flag.unicode()) {
                        case 'i':
                        case 'm':
                        case 's':
                        case 'U':
                        case 'u':
                        case 'J':
                        case 'n':
                            return true;
                        default:
                            return false;
                        }
                    };
                    int flagCursor = cursor;
                    bool sawFlag = false;
                    bool sawDash = false;
                    while (flagCursor < length) {
                        const QChar flag = pattern.at(flagCursor);
                        if (flag == QLatin1Char('-')) {
                            if (sawDash)
                                break;
                            sawDash = true;
                            ++flagCursor;
                            continue;
                        }
                        if (!flag.isLetter())
                            break;
                        if (!isAllowedInlineFlag(flag)) {
                            return reject(
                                QCoreApplication::translate("zetty", "正则表达式包含不支持或高风险的内联标志，已拒绝执行"));
                        }
                        sawFlag = true;
                        ++flagCursor;
                    }
                    if (!sawFlag) {
                        return reject(
                            QCoreApplication::translate("zetty", "正则表达式包含不支持的扩展分组结构，已拒绝执行"));
                    }
                    if (flagCursor >= length)
                        break;
                    if (pattern.at(flagCursor) == QLatin1Char(')')) {
                        i = flagCursor + 1;
                        last = LastAtom();
                        continue;
                    }
                    if (pattern.at(flagCursor) != QLatin1Char(':')) {
                        return reject(
                            QCoreApplication::translate("zetty", "正则表达式包含不支持的扩展分组结构，已拒绝执行"));
                    }
                    cursor = flagCursor + 1;
                }
            }
            flushUnquantifiedAtom();
            stack.append(GroupFrame());
            i = cursor;
            last = LastAtom();
            continue;
        }
        if (ch == QLatin1Char(')')) {
            if (!stack.isEmpty()) {
                const GroupFrame child = stack.takeLast();
                if (!stack.isEmpty()) {
                    stack.last().containsQuantifier |= child.containsQuantifier;
                    stack.last().containsAlternation |= child.containsAlternation;
                }
                last = LastAtom{true, child.containsQuantifier,
                                child.containsAlternation, QString()};
                resetOverlapRun();
            } else {
                flushUnquantifiedAtom();
                last = LastAtom();
            }
            ++i;
            continue;
        }
        if (ch == QLatin1Char('|')) {
            if (!stack.isEmpty())
                stack.last().containsAlternation = true;
            resetOverlapRun();
            last = LastAtom();
            ++i;
            continue;
        }
        if (ch == QLatin1Char('*') || ch == QLatin1Char('+')
            || ch == QLatin1Char('?')) {
            if (isHighRiskGroup(last)) {
                return reject(
                    QCoreApplication::translate("zetty", "正则表达式包含嵌套量词或重复分支，已拒绝执行"));
            }
            const bool unbounded = ch != QLatin1Char('?');
            ++i;
            bool possessive = false;
            if (i < length
                && (pattern.at(i) == QLatin1Char('?')
                    || pattern.at(i) == QLatin1Char('+'))) {
                possessive = pattern.at(i) == QLatin1Char('+');
                ++i;
            }
            if (!noteQuantifier(unbounded, possessive))
                return false;
            last = LastAtom();
            continue;
        }
        if (ch == QLatin1Char('{')) {
            int cursor = i + 1;
            const auto parseRepeat = [&](int *position) {
                qint64 value = 0;
                bool any = false;
                while (*position < length
                       && pattern.at(*position).isDigit()) {
                    any = true;
                    if (value <= kMaxRegexRepeat) {
                        value = value * 10
                            + pattern.at(*position).digitValue();
                    }
                    ++(*position);
                }
                return any ? qMin(value, kMaxRegexRepeat + 1) : qint64(-1);
            };
            const qint64 minimum = parseRepeat(&cursor);
            bool hasMaximum = false;
            qint64 maximum = -1;
            if (minimum >= 0 && cursor < length
                && pattern.at(cursor) == QLatin1Char(',')) {
                ++cursor;
                maximum = parseRepeat(&cursor);
                hasMaximum = maximum >= 0;
            }
            if (minimum >= 0 && cursor < length
                && pattern.at(cursor) == QLatin1Char('}')) {
                if (minimum > kMaxRegexRepeat
                    || (hasMaximum && maximum > kMaxRegexRepeat)) {
                    return reject(QCoreApplication::translate("zetty", "正则表达式重复次数超过上限（%1）")
                                      .arg(kMaxRegexRepeat));
                }
                if (isHighRiskGroup(last)) {
                    return reject(
                        QCoreApplication::translate("zetty", "正则表达式包含嵌套量词或重复分支，已拒绝执行"));
                }
                const bool hasComma = cursor > i + 1
                    && pattern.mid(i + 1, cursor - (i + 1)).contains(QLatin1Char(','));
                const bool unbounded = hasComma && !hasMaximum;
                i = cursor + 1;
                bool possessive = false;
                if (i < length
                    && (pattern.at(i) == QLatin1Char('?')
                        || pattern.at(i) == QLatin1Char('+'))) {
                    possessive = pattern.at(i) == QLatin1Char('+');
                    ++i;
                }
                if (!noteQuantifier(unbounded, possessive))
                    return false;
                last = LastAtom();
                continue;
            }
            flushUnquantifiedAtom();
            last = LastAtom();
            last.token = QString(ch);
            ++i;
            continue;
        }
        flushUnquantifiedAtom();
        last = LastAtom();
        last.token = QString(ch);
        ++i;
    }
    return true;
}

template <typename RowAt>
QVector<TerminalSearchMatch> searchTerminalRows(
    int columns, int totalRows, RowAt rowAt,
    const QVector<QString> *pooledGlyphs, const QString &needle,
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
        if (!validateRegexPolicy(needle, error))
            return matches;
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
            options.pooledGlyphs = pooledGlyphs;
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
    buffer.pooledGlyphs = emulator.glyphPool().pooledGlyphs();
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
    return searchTerminalRows(emulator.cols(), totalRows, rowAt,
                              &emulator.glyphPool().pooledGlyphs(), needle,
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
                              rowAt, &buffer.pooledGlyphs, needle, caseSensitive,
                              useRegularExpression, error, cancel);
}

} // namespace zetty
