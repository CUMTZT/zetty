#pragma once

#include <QByteArray>
#include <QString>
#include <Qt>

class QKeyEvent;

namespace zerminal {

inline bool terminalControlDown(Qt::KeyboardModifiers modifiers)
{
#ifdef Q_OS_MACOS
    // Qt maps the physical Control key to MetaModifier and the Command key
    // to ControlModifier on macOS.  Terminal input follows the physical key.
    return modifiers.testFlag(Qt::MetaModifier);
#else
    return modifiers.testFlag(Qt::ControlModifier);
#endif
}

inline bool terminalAltDown(Qt::KeyboardModifiers modifiers)
{
#ifdef Q_OS_MACOS
    return modifiers.testFlag(Qt::AltModifier);
#else
    return modifiers.testFlag(Qt::AltModifier) || modifiers.testFlag(Qt::MetaModifier);
#endif
}

inline bool terminalCommandDown(Qt::KeyboardModifiers modifiers)
{
#ifdef Q_OS_MACOS
    return modifiers.testFlag(Qt::ControlModifier);
#else
    Q_UNUSED(modifiers);
    return false;
#endif
}

/// Encodes terminal keyboard and mouse events into xterm-compatible byte
/// sequences.  It is independent of widgets and transports so it can be shared
/// and tested directly.
class TerminalInputEncoder {
public:
    enum KittyKeyboardFlag {
        KittyDisambiguate = 1,
        KittyReportEventTypes = 2,
        KittyReportAlternateKeys = 4,
        KittyReportAllKeys = 8,
        KittyReportAssociatedText = 16,
    };

    static int xtermModifierParam(Qt::KeyboardModifiers modifiers);
    static QByteArray encodeKey(const QKeyEvent *event,
                                bool applicationCursorKeys,
                                int kittyKeyboardFlags = 0,
                                bool isRelease = false,
                                bool isAutoRepeat = false);
    static QByteArray encodeMouse(int button, int col, int row, bool press,
                                  bool motion, Qt::KeyboardModifiers modifiers,
                                  bool sgrMouseMode, int cols, int rows);
};

} // namespace zerminal
