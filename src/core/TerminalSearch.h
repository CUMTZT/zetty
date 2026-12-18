#pragma once

#include <QString>
#include <QVector>

namespace zerminal {

class TerminalEmulator;

struct TerminalSearchMatch {
    /// Global row index: history rows followed by screen rows, or screen rows
    /// only while the alternate screen is active.  This matches the indexing
    /// used by TerminalView for scrolling and selection.
    int row = 0;
    int startColumn = 0;
    int endRow = 0;
    int endColumn = 0;
};

/// Find case-sensitive or case-insensitive literal matches in terminal
/// history/screen text. Soft-wrapped rows are joined into one logical line;
/// trailing blanks at the end of a logical line are ignored.
QVector<TerminalSearchMatch> findTerminalMatches(const TerminalEmulator &emulator,
                                                 const QString &needle,
                                                 bool caseSensitive = false,
                                                 bool useRegularExpression = false,
                                                 QString *error = nullptr);

} // namespace zerminal
