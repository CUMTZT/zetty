#pragma once

#include "core/TerminalCellTypes.h"

#include <QString>
#include <QStringList>
#include <QVector>

namespace zerminal {

struct StickyCommandEntry {
    int globalRow = 0;
    QString text;
    QVector<Cell> cells;
};

/// Bounded list of submitted command lines anchored in primary-screen global
/// row coordinates so a terminal view can pin the most recent command that has
/// scrolled above the top of the viewport.
class TerminalCommandHistory {
public:
    static constexpr int kMaxEntries = 64;
    static constexpr int kMaxCommandLength = 512;

    static bool isSensitivePrompt(const QString &line)
    {
        const QString lower = line.toLower();
        static const QStringList kMarkers = {
            QStringLiteral("password:"),
            QStringLiteral("password for"),
            QStringLiteral("passphrase"),
            QStringLiteral("passcode"),
            QStringLiteral("verification code"),
            QStringLiteral("one-time password"),
            QStringLiteral("otp:"),
            QStringLiteral("pin:"),
            QStringLiteral("密码:"),
            QStringLiteral("密码："),
            QStringLiteral("口令:"),
            QStringLiteral("口令："),
            QStringLiteral("验证码:"),
            QStringLiteral("验证码："),
        };
        for (const QString &marker : kMarkers) {
            if (lower.contains(marker))
                return true;
        }
        return false;
    }

    static bool isBarePrompt(const QString &trimmed)
    {
        if (trimmed.isEmpty())
            return true;
        const QChar last = trimmed.at(trimmed.size() - 1);
        return last == QLatin1Char('$') || last == QLatin1Char('#')
            || last == QLatin1Char('%') || last == QChar(0x276f) // ❯
            || last == QChar(0x279c);                            // ➜
    }

    static QString normalizeCommandLine(const QString &raw)
    {
        QString text = raw;
        text.replace(QLatin1Char('\r'), QLatin1Char(' '));
        text.replace(QLatin1Char('\n'), QLatin1Char(' '));
        text.replace(QLatin1Char('\t'), QLatin1Char(' '));
        text = text.simplified();
        if (text.size() > kMaxCommandLength)
            text = text.left(kMaxCommandLength);
        return text;
    }

    /// Best-effort extraction of the executable command portion after a shell
    /// prompt delimiter (e.g. `user@host:path$ cmd` -> `cmd`). Falls back to
    /// the full line when no recognizable prompt delimiter is present.
    static QString extractCommandText(const QString &line)
    {
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty())
            return QString();
        const QStringList delimiters = {
            QStringLiteral("$ "),
            QStringLiteral("# "),
            QStringLiteral("% "),
            QStringLiteral("\u276f "), // ❯
            QStringLiteral("\u279c "), // ➜
        };
        int bestPos = -1;
        int bestLen = 0;
        for (const QString &delim : delimiters) {
            const int pos = trimmed.indexOf(delim);
            if (pos >= 0 && (bestPos < 0 || pos < bestPos)) {
                bestPos = pos;
                bestLen = delim.size();
            }
        }
        if (bestPos >= 0) {
            const QString tail = trimmed.mid(bestPos + bestLen).trimmed();
            if (!tail.isEmpty())
                return tail;
        }
        return trimmed;
    }

    void record(int globalRow, const QString &rawLine,
                const QVector<Cell> &cells = {})
    {
        if (globalRow < 0)
            return;
        const QString normalized = normalizeCommandLine(rawLine);
        if (normalized.isEmpty() || isSensitivePrompt(normalized)
            || isBarePrompt(normalized)) {
            return;
        }
        while (!entries_.isEmpty() && entries_.last().globalRow > globalRow)
            entries_.removeLast();
        if (!entries_.isEmpty() && entries_.last().globalRow == globalRow) {
            entries_.last().text = normalized;
            entries_.last().cells = cells;
            return;
        }
        entries_.append(StickyCommandEntry{globalRow, normalized, cells});
        while (entries_.size() > kMaxEntries)
            entries_.removeFirst();
    }

    void trimFront(int rows)
    {
        if (rows <= 0 || entries_.isEmpty())
            return;
        int keepFrom = 0;
        for (int i = 0; i < entries_.size(); ++i) {
            entries_[i].globalRow -= rows;
            if (entries_[i].globalRow < 0)
                keepFrom = i + 1;
        }
        if (keepFrom > 0)
            entries_.erase(entries_.begin(), entries_.begin() + keepFrom);
    }

    void clear() { entries_.clear(); }
    bool isEmpty() const { return entries_.isEmpty(); }
    int size() const { return entries_.size(); }
    const QVector<StickyCommandEntry> &entries() const { return entries_; }

    /// Returns the most recent command strictly above firstVisibleGlobalRow.
    const StickyCommandEntry *activeForTopRow(int firstVisibleGlobalRow) const
    {
        for (int i = entries_.size() - 1; i >= 0; --i) {
            if (entries_.at(i).globalRow < firstVisibleGlobalRow)
                return &entries_.at(i);
        }
        return nullptr;
    }

private:
    QVector<StickyCommandEntry> entries_;
};

} // namespace zerminal
