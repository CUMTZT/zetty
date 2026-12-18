#pragma once

#include <QUrl>

namespace zerminal {

class TerminalEmulator;

/// Returns the http/https/ftp URL covering the given global terminal cell.
/// Soft-wrapped rows are joined into one logical line, and trailing sentence
/// punctuation is excluded unless it belongs to a balanced URL.
QUrl terminalUrlAt(const TerminalEmulator &emulator, int row, int column);

} // namespace zerminal
