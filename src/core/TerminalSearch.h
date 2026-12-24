#pragma once

#include "core/TerminalEmulator.h"

#include <QString>
#include <QVector>

#include <atomic>

namespace zerminal {

struct TerminalSearchMatch {
    /// Global row index: history rows followed by screen rows, or screen rows
    /// only while the alternate screen is active.  This matches the indexing
    /// used by TerminalView for scrolling and selection.
    int row = 0;
    int startColumn = 0;
    int endRow = 0;
    int endColumn = 0;
};

/// Immutable value snapshot of the terminal text grid.  Row cell vectors are
/// implicitly shared and detach on emulator writes, so the snapshot is safe to
/// scan on a worker thread while the emulator keeps processing output.
struct TerminalSearchBuffer {
    int columns = 0;
    QVector<Row> rows;
    QVector<QString> pooledGlyphs;
};

TerminalSearchBuffer snapshotTerminalSearchBuffer(const TerminalEmulator &emulator);

/// Find case-sensitive or case-insensitive literal matches in terminal
/// history/screen text. Soft-wrapped rows are joined into one logical line;
/// trailing blanks at the end of a logical line are ignored.
QVector<TerminalSearchMatch> findTerminalMatches(const TerminalEmulator &emulator,
                                                 const QString &needle,
                                                 bool caseSensitive = false,
                                                 bool useRegularExpression = false,
                                                 QString *error = nullptr);

QVector<TerminalSearchMatch> findTerminalMatches(const TerminalSearchBuffer &buffer,
                                                 const QString &needle,
                                                 bool caseSensitive = false,
                                                 bool useRegularExpression = false,
                                                 QString *error = nullptr,
                                                 const std::atomic<bool> *cancel = nullptr);

} // namespace zerminal
