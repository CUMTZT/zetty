#pragma once

#include <QString>

namespace zerminal {

class TerminalEmulator;

/// Best-effort shell working directory parser reading the active prompt line
/// when the remote shell has not emitted OSC 7 / OSC 1337.
namespace PromptDirectoryParser {

QString parse(const TerminalEmulator &emulator);
QString extractFromLine(const QString &line, bool allowHeaderOnly);

} // namespace PromptDirectoryParser

} // namespace zerminal
