#pragma once

#include <QUrl>

namespace zerminal {

class TerminalEmulator;

/// A matched URL and its cell range.  startRow/startColumn are inclusive;
/// endRow/endColumn are exclusive.  Rows use the terminal's global row space.
struct TerminalLinkMatch {
    QUrl url;
    int startRow = 0;
    int startColumn = 0;
    int endRow = 0;
    int endColumn = 0;
};

TerminalLinkMatch terminalLinkAt(const TerminalEmulator &emulator, int row,
                                 int column);

/// Returns the http/https/ftp URL covering the given global terminal cell.
/// Soft-wrapped rows are joined into one logical line, trailing sentence
/// punctuation is excluded unless it belongs to a balanced URL, and bare
/// `www.` links are prefixed with http://.
inline QUrl terminalUrlAt(const TerminalEmulator &emulator, int row, int column)
{
    return terminalLinkAt(emulator, row, column).url;
}

} // namespace zerminal
