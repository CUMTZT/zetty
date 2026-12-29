#include "core/TerminalInputEncoder.h"

#include <QChar>
#include <QKeyEvent>
#include <QVector>

namespace zerminal {

namespace {

struct EncodedKittyKey {
    bool handled = false;
    QByteArray bytes;
};

struct FunctionalKeyInfo {
    enum Kind {
        None,
        CursorLetter,
        Tilde,
        F3,
        Pua,
    };
    Kind kind = None;
    int code = 0;
    char finalChar = 0;
    bool appCursorAffected = false;
    bool forceSs3 = false;
};

FunctionalKeyInfo functionalKeyInfo(int key)
{
    FunctionalKeyInfo info;
    switch (key) {
    case Qt::Key_Left:
        info.kind = FunctionalKeyInfo::CursorLetter;
        info.finalChar = 'D';
        info.appCursorAffected = true;
        break;
    case Qt::Key_Right:
        info.kind = FunctionalKeyInfo::CursorLetter;
        info.finalChar = 'C';
        info.appCursorAffected = true;
        break;
    case Qt::Key_Up:
        info.kind = FunctionalKeyInfo::CursorLetter;
        info.finalChar = 'A';
        info.appCursorAffected = true;
        break;
    case Qt::Key_Down:
        info.kind = FunctionalKeyInfo::CursorLetter;
        info.finalChar = 'B';
        info.appCursorAffected = true;
        break;
    case Qt::Key_Home:
        info.kind = FunctionalKeyInfo::CursorLetter;
        info.finalChar = 'H';
        info.appCursorAffected = true;
        break;
    case Qt::Key_End:
        info.kind = FunctionalKeyInfo::CursorLetter;
        info.finalChar = 'F';
        info.appCursorAffected = true;
        break;
    case Qt::Key_F1:
        info.kind = FunctionalKeyInfo::CursorLetter;
        info.finalChar = 'P';
        info.forceSs3 = true;
        break;
    case Qt::Key_F2:
        info.kind = FunctionalKeyInfo::CursorLetter;
        info.finalChar = 'Q';
        info.forceSs3 = true;
        break;
    case Qt::Key_F3:
        info.kind = FunctionalKeyInfo::F3;
        info.code = 13;
        break;
    case Qt::Key_F4:
        info.kind = FunctionalKeyInfo::CursorLetter;
        info.finalChar = 'S';
        info.forceSs3 = true;
        break;
    case Qt::Key_Insert:
        info.kind = FunctionalKeyInfo::Tilde;
        info.code = 2;
        break;
    case Qt::Key_Delete:
        info.kind = FunctionalKeyInfo::Tilde;
        info.code = 3;
        break;
    case Qt::Key_PageUp:
        info.kind = FunctionalKeyInfo::Tilde;
        info.code = 5;
        break;
    case Qt::Key_PageDown:
        info.kind = FunctionalKeyInfo::Tilde;
        info.code = 6;
        break;
    case Qt::Key_F5:
        info.kind = FunctionalKeyInfo::Tilde;
        info.code = 15;
        break;
    case Qt::Key_F6:
        info.kind = FunctionalKeyInfo::Tilde;
        info.code = 17;
        break;
    case Qt::Key_F7:
        info.kind = FunctionalKeyInfo::Tilde;
        info.code = 18;
        break;
    case Qt::Key_F8:
        info.kind = FunctionalKeyInfo::Tilde;
        info.code = 19;
        break;
    case Qt::Key_F9:
        info.kind = FunctionalKeyInfo::Tilde;
        info.code = 20;
        break;
    case Qt::Key_F10:
        info.kind = FunctionalKeyInfo::Tilde;
        info.code = 21;
        break;
    case Qt::Key_F11:
        info.kind = FunctionalKeyInfo::Tilde;
        info.code = 23;
        break;
    case Qt::Key_F12:
        info.kind = FunctionalKeyInfo::Tilde;
        info.code = 24;
        break;
    case Qt::Key_CapsLock:
        info.kind = FunctionalKeyInfo::Pua;
        info.code = 57358;
        break;
    case Qt::Key_ScrollLock:
        info.kind = FunctionalKeyInfo::Pua;
        info.code = 57359;
        break;
    case Qt::Key_NumLock:
        info.kind = FunctionalKeyInfo::Pua;
        info.code = 57360;
        break;
    case Qt::Key_Print:
        info.kind = FunctionalKeyInfo::Pua;
        info.code = 57361;
        break;
    case Qt::Key_Pause:
        info.kind = FunctionalKeyInfo::Pua;
        info.code = 57362;
        break;
    case Qt::Key_Menu:
        info.kind = FunctionalKeyInfo::Pua;
        info.code = 57363;
        break;
    default:
        if (key >= Qt::Key_F13 && key <= Qt::Key_F35) {
            info.kind = FunctionalKeyInfo::Pua;
            info.code = 57376 + (key - Qt::Key_F13);
        }
        break;
    }
    return info;
}

int baseTextKeyCode(int key, const QVector<uint> &textCodepoints)
{
    if (key >= Qt::Key_A && key <= Qt::Key_Z)
        return 'a' + (key - Qt::Key_A);
    if (key >= Qt::Key_0 && key <= Qt::Key_9)
        return '0' + (key - Qt::Key_0);
    if (key == Qt::Key_Space)
        return 32;
    if (key >= 0x20 && key <= 0x7e)
        return key;
    if (!textCodepoints.isEmpty())
        return static_cast<int>(textCodepoints.first());
    return -1;
}

int shiftedTextKeyCode(int key, int baseCode,
                       const QVector<uint> &textCodepoints, bool shift)
{
    if (!shift)
        return 0;
    if (key >= Qt::Key_A && key <= Qt::Key_Z)
        return 'A' + (key - Qt::Key_A);
    if (!textCodepoints.isEmpty()) {
        const int shifted = static_cast<int>(textCodepoints.first());
        if (shifted != baseCode)
            return shifted;
    }
    return 0;
}

EncodedKittyKey encodeKittyKey(int key, Qt::KeyboardModifiers modifiers,
                               const QString &text, bool appCursor, int flags,
                               bool isRelease, bool isAutoRepeat,
                               bool groupSwitch)
{
    const bool ctrl = terminalControlDown(modifiers);
    const bool alt = terminalAltDown(modifiers);
    const bool shiftKey = modifiers.testFlag(Qt::ShiftModifier);
    const bool shiftFlag = shiftKey || key == Qt::Key_Backtab;
    const bool kittyDisambiguate =
        (flags & TerminalInputEncoder::KittyDisambiguate) != 0;
    const bool kittyEvents =
        (flags & TerminalInputEncoder::KittyReportEventTypes) != 0;
    const bool kittyAlternate =
        (flags & TerminalInputEncoder::KittyReportAlternateKeys) != 0;
    const bool kittyAll =
        (flags & TerminalInputEncoder::KittyReportAllKeys) != 0;
    const bool kittyText =
        (flags & TerminalInputEncoder::KittyReportAssociatedText) != 0;

    QVector<uint> textCodepoints;
    bool printableText = false;
    if (!text.isEmpty()) {
        textCodepoints = text.toUcs4();
        printableText = !textCodepoints.isEmpty();
        for (uint cp : textCodepoints) {
            if (cp < 0x20 || cp == 0x7f || (cp >= 0x80 && cp <= 0x9f)) {
                printableText = false;
                break;
            }
        }
    }

    if (groupSwitch && !text.isEmpty()) {
        if (isRelease)
            return {true, QByteArray()};
        return {true, text.toUtf8()};
    }
    if (isRelease && !kittyEvents)
        return {true, QByteArray()};

    int modBits = 0;
    if (shiftFlag)
        modBits |= 1;
    if (alt)
        modBits |= 2;
    if (ctrl)
        modBits |= 4;

    auto eventTypeFor = [&](bool allowRelease) -> int {
        if (isRelease)
            return (kittyEvents && allowRelease) ? 3 : 0;
        return (isAutoRepeat && kittyEvents) ? 2 : 1;
    };

    auto makeCsiU = [&](int keyCode, int shiftedKey, int eventType,
                        bool includeText, int mods) -> QByteArray {
        QByteArray out = "\x1b[";
        out.append(QByteArray::number(keyCode));
        if (kittyAlternate && shiftFlag && shiftedKey > 0
            && shiftedKey != keyCode) {
            out.append(':');
            out.append(QByteArray::number(shiftedKey));
        }
        const int modifierParam = mods + 1;
        if (modifierParam != 1 || eventType != 1 || includeText) {
            out.append(';');
            out.append(QByteArray::number(modifierParam));
            if (eventType != 1) {
                out.append(':');
                out.append(QByteArray::number(eventType));
            }
            if (includeText) {
                out.append(';');
                for (int i = 0; i < textCodepoints.size(); ++i) {
                    if (i > 0)
                        out.append(':');
                    out.append(QByteArray::number(textCodepoints.at(i)));
                }
            }
        }
        out.append('u');
        return out;
    };

    if (key == Qt::Key_Escape) {
        if (kittyDisambiguate || kittyAll) {
            const int eventType = eventTypeFor(true);
            if (eventType == 0)
                return {true, QByteArray()};
            return {true, makeCsiU(27, 0, eventType, false, modBits)};
        }
        if (isRelease)
            return {true, QByteArray()};
        return {false, QByteArray()};
    }

    const bool isReturn = key == Qt::Key_Return || key == Qt::Key_Enter;
    const bool isTab = key == Qt::Key_Tab || key == Qt::Key_Backtab;
    const bool isBackspace = key == Qt::Key_Backspace;
    if (isReturn || isTab || isBackspace) {
        const int keyCode = isTab ? 9 : (isReturn ? 13 : 127);
        if (kittyAll) {
            const int eventType = eventTypeFor(true);
            if (eventType == 0)
                return {true, QByteArray()};
            return {true, makeCsiU(keyCode, 0, eventType, false, modBits)};
        }
        if (kittyDisambiguate) {
            if (ctrl || alt) {
                const int eventType = eventTypeFor(true);
                if (eventType == 0)
                    return {true, QByteArray()};
                return {true, makeCsiU(keyCode, 0, eventType, false, modBits)};
            }
            if (isRelease)
                return {true, QByteArray()};
            return {false, QByteArray()};
        }
        if (isRelease)
            return {true, QByteArray()};
        return {false, QByteArray()};
    }

    if (key == Qt::Key_Shift || key == Qt::Key_Control || key == Qt::Key_Meta
        || key == Qt::Key_Alt || key == Qt::Key_AltGr) {
        if (!kittyAll)
            return {true, QByteArray()};
        int keyCode = 57441;
        if (key == Qt::Key_Control)
            keyCode = 57442;
        else if (key == Qt::Key_Alt)
            keyCode = 57443;
        else if (key == Qt::Key_Meta)
            keyCode = 57444;
        else if (key == Qt::Key_AltGr)
            keyCode = 57453;
        const int eventType = eventTypeFor(true);
        if (eventType == 0)
            return {true, QByteArray()};
        int mods = modBits;
        if (!isRelease) {
            if (key == Qt::Key_Shift)
                mods |= 1;
            else if (key == Qt::Key_Control)
                mods |= 4;
            else if (key == Qt::Key_Alt || key == Qt::Key_AltGr)
                mods |= 2;
        }
        return {true, makeCsiU(keyCode, 0, eventType, false, mods)};
    }

    const FunctionalKeyInfo functional = functionalKeyInfo(key);
    if (functional.kind != FunctionalKeyInfo::None) {
        const int eventType = eventTypeFor(true);
        if (eventType == 0)
            return {true, QByteArray()};
        const bool withParams = modBits != 0 || eventType != 1 || kittyAll;
        if (functional.kind == FunctionalKeyInfo::CursorLetter) {
            if (!withParams) {
                const bool ss3 = functional.appCursorAffected
                    ? appCursor
                    : functional.forceSs3;
                QByteArray out = ss3 ? QByteArrayLiteral("\x1bO")
                                     : QByteArrayLiteral("\x1b[");
                out.append(functional.finalChar);
                return {true, out};
            }
            QByteArray out = "\x1b[1;";
            out.append(QByteArray::number(modBits + 1));
            if (eventType != 1) {
                out.append(':');
                out.append(QByteArray::number(eventType));
            }
            out.append(functional.finalChar);
            return {true, out};
        }
        if (functional.kind == FunctionalKeyInfo::F3) {
            if (!withParams)
                return {true, QByteArrayLiteral("\x1bOR")};
            QByteArray out = "\x1b[13;";
            out.append(QByteArray::number(modBits + 1));
            if (eventType != 1) {
                out.append(':');
                out.append(QByteArray::number(eventType));
            }
            out.append('~');
            return {true, out};
        }
        if (functional.kind == FunctionalKeyInfo::Tilde) {
            QByteArray out = "\x1b[";
            out.append(QByteArray::number(functional.code));
            if (withParams) {
                out.append(';');
                out.append(QByteArray::number(modBits + 1));
                if (eventType != 1) {
                    out.append(':');
                    out.append(QByteArray::number(eventType));
                }
            }
            out.append('~');
            return {true, out};
        }
        return {true, makeCsiU(functional.code, 0, eventType, false, modBits)};
    }

    const bool asciiKey = key >= 0x20 && key <= 0x7e;
    if (asciiKey || printableText) {
        const int baseCode = baseTextKeyCode(key, textCodepoints);
        if (baseCode < 0) {
            if (isRelease)
                return {true, QByteArray()};
            return {false, QByteArray()};
        }
        const bool forceCsi = kittyAll || (kittyDisambiguate && (ctrl || alt));
        if (!forceCsi) {
            if (isRelease)
                return {true, QByteArray()};
            return {false, QByteArray()};
        }
        const int eventType = eventTypeFor(true);
        if (eventType == 0)
            return {true, QByteArray()};
        const int shifted = asciiKey
            ? shiftedTextKeyCode(key, baseCode, textCodepoints, shiftKey)
            : 0;
        const bool includeText =
            kittyText && printableText && !textCodepoints.isEmpty();
        return {true, makeCsiU(baseCode, shifted, eventType, includeText,
                               modBits)};
    }

    if (isRelease)
        return {true, QByteArray()};
    return {false, QByteArray()};
}

} // namespace

int TerminalInputEncoder::xtermModifierParam(Qt::KeyboardModifiers modifiers)
{
    int param = 1;
    if (modifiers & Qt::ShiftModifier)
        param += 1;
    if (terminalAltDown(modifiers))
        param += 2;
    if (terminalControlDown(modifiers))
        param += 4;
    return param;
}

QByteArray TerminalInputEncoder::encodeKey(const QKeyEvent *event,
                                           bool applicationCursorKeys,
                                           int kittyKeyboardFlags,
                                           bool isRelease,
                                           bool isAutoRepeat)
{
    if (!event)
        return QByteArray();
    const int key = event->key();
    const Qt::KeyboardModifiers modifiers = event->modifiers();
    const bool ctrl = terminalControlDown(modifiers);
    const bool alt = terminalAltDown(modifiers);
    const bool shift = modifiers.testFlag(Qt::ShiftModifier);
    const bool command = terminalCommandDown(modifiers);
    const bool groupSwitch = modifiers.testFlag(Qt::GroupSwitchModifier);
    const QString text = event->text();
    if (command)
        return QByteArray();

    QVector<uint> textCodepoints;
    bool printableText = false;
    if (!text.isEmpty()) {
        textCodepoints = text.toUcs4();
        printableText = !textCodepoints.isEmpty();
        for (uint cp : textCodepoints) {
            if (cp < 0x20 || cp == 0x7f || (cp >= 0x80 && cp <= 0x9f)) {
                printableText = false;
                break;
            }
        }
    }

    if (kittyKeyboardFlags != 0) {
        const EncodedKittyKey kitty = encodeKittyKey(
            key, modifiers, text, applicationCursorKeys, kittyKeyboardFlags & 0x1f,
            isRelease, isAutoRepeat, groupSwitch);
        if (kitty.handled)
            return kitty.bytes;
    }

    const bool appCursor = applicationCursorKeys;
    const int param = xtermModifierParam(modifiers);

    auto csiFinal = [&](char final) -> QByteArray {
        return QByteArray("\x1b[") + QByteArray(1, final);
    };
    auto cursorKey = [&](char finalChar) -> QByteArray {
        if (param == 1) {
            if (appCursor)
                return QByteArray("\x1bO") + QByteArray(1, finalChar);
            return QByteArray("\x1b[") + QByteArray(1, finalChar);
        }
        return QByteArray("\x1b[1;") + QByteArray::number(param) + QByteArray(1, finalChar);
    };
    auto tildeKey = [&](int code) -> QByteArray {
        if (param == 1)
            return QByteArray("\x1b[") + QByteArray::number(code) + "~";
        return QByteArray("\x1b[") + QByteArray::number(code) + ";" + QByteArray::number(param)
            + "~";
    };
    auto withAlt = [&](const QByteArray &sequence) -> QByteArray {
        if (alt && !ctrl)
            return QByteArray("\x1b") + sequence;
        return sequence;
    };

    if (groupSwitch && !text.isEmpty())
        return text.toUtf8();
    if (ctrl && alt && !text.isEmpty() && text.at(0).unicode() > 0x7f)
        return text.toUtf8();

    switch (key) {
    case Qt::Key_Return:
    case Qt::Key_Enter:
        return withAlt(QByteArrayLiteral("\r"));
    case Qt::Key_Tab:
        if (shift)
            return QByteArrayLiteral("\x1b[Z");
        return withAlt(QByteArrayLiteral("\t"));
    case Qt::Key_Backtab:
        return QByteArrayLiteral("\x1b[Z");
    case Qt::Key_Backspace:
        if (ctrl)
            return alt ? QByteArrayLiteral("\x1b\x08") : QByteArrayLiteral("\x08");
        return alt ? QByteArrayLiteral("\x1b\x7f") : QByteArrayLiteral("\x7f");
    case Qt::Key_Escape:
        return QByteArrayLiteral("\x1b");
    case Qt::Key_Up:
        return cursorKey('A');
    case Qt::Key_Down:
        return cursorKey('B');
    case Qt::Key_Right:
        return cursorKey('C');
    case Qt::Key_Left:
        return cursorKey('D');
    case Qt::Key_Home:
        if (param == 1) {
            if (appCursor)
                return QByteArrayLiteral("\x1bOH");
            return csiFinal('H');
        }
        return QByteArray("\x1b[1;") + QByteArray::number(param) + "H";
    case Qt::Key_End:
        if (param == 1) {
            if (appCursor)
                return QByteArrayLiteral("\x1bOF");
            return csiFinal('F');
        }
        return QByteArray("\x1b[1;") + QByteArray::number(param) + "F";
    case Qt::Key_Insert:
        return tildeKey(2);
    case Qt::Key_Delete:
        return tildeKey(3);
    case Qt::Key_PageUp:
        return tildeKey(5);
    case Qt::Key_PageDown:
        return tildeKey(6);
    case Qt::Key_F1:
        return param == 1 ? QByteArrayLiteral("\x1bOP")
                          : QByteArray("\x1b[1;") + QByteArray::number(param) + "P";
    case Qt::Key_F2:
        return param == 1 ? QByteArrayLiteral("\x1bOQ")
                          : QByteArray("\x1b[1;") + QByteArray::number(param) + "Q";
    case Qt::Key_F3:
        return param == 1 ? QByteArrayLiteral("\x1bOR")
                          : QByteArray("\x1b[1;") + QByteArray::number(param) + "R";
    case Qt::Key_F4:
        return param == 1 ? QByteArrayLiteral("\x1bOS")
                          : QByteArray("\x1b[1;") + QByteArray::number(param) + "S";
    case Qt::Key_F5:
        return tildeKey(15);
    case Qt::Key_F6:
        return tildeKey(17);
    case Qt::Key_F7:
        return tildeKey(18);
    case Qt::Key_F8:
        return tildeKey(19);
    case Qt::Key_F9:
        return tildeKey(20);
    case Qt::Key_F10:
        return tildeKey(21);
    case Qt::Key_F11:
        return tildeKey(23);
    case Qt::Key_F12:
        return tildeKey(24);
    default:
        break;
    }

    if (ctrl && key >= Qt::Key_A && key <= Qt::Key_Z) {
        QByteArray out(1, static_cast<char>(key - Qt::Key_A + 1));
        if (alt)
            out.prepend('\x1b');
        return out;
    }
    if (ctrl) {
        int code = -1;
        switch (key) {
        case Qt::Key_Space:
        case Qt::Key_At:
            code = 0x00;
            break;
        case Qt::Key_BracketLeft:
            code = 0x1b;
            break;
        case Qt::Key_Backslash:
            code = 0x1c;
            break;
        case Qt::Key_BracketRight:
            code = 0x1d;
            break;
        case Qt::Key_AsciiCircum:
            code = 0x1e;
            break;
        case Qt::Key_Underscore:
        case Qt::Key_Slash:
            code = 0x1f;
            break;
        case Qt::Key_Question:
            code = 0x7f;
            break;
        default:
            break;
        }
        if (code >= 0) {
            QByteArray out(1, static_cast<char>(code));
            if (alt)
                out.prepend('\x1b');
            return out;
        }
    }

    if (text.isEmpty())
        return QByteArray();
    const QChar first = text.at(0);
    if (first.unicode() < 0x20 || first.unicode() == 0x7f)
        return QByteArray();
    if (ctrl)
        return QByteArray();
    if (alt)
        return QByteArray("\x1b") + text.toUtf8();
    return text.toUtf8();
}

QByteArray TerminalInputEncoder::encodeMouse(int button, int col, int row,
                                             bool press, bool motion,
                                             Qt::KeyboardModifiers modifiers,
                                             bool sgrMouseMode, int cols, int rows)
{
    if (cols <= 0 || rows <= 0)
        return QByteArray();
    int modBits = 0;
    if (modifiers.testFlag(Qt::ShiftModifier))
        modBits |= 4;
    if (terminalAltDown(modifiers))
        modBits |= 8;
    if (terminalControlDown(modifiers))
        modBits |= 16;
    col = qBound(0, col, cols - 1);
    row = qBound(0, row, rows - 1);
    if (sgrMouseMode) {
        QByteArray out = "\x1b[<";
        out.append(QByteArray::number(button + modBits));
        out.append(';');
        out.append(QByteArray::number(col + 1));
        out.append(';');
        out.append(QByteArray::number(row + 1));
        out.append((press || motion) ? 'M' : 'm');
        return out;
    }
    int encodedButton = button;
    if (!press && !motion)
        encodedButton = 3;
    const int cb = 32 + encodedButton + modBits;
    const int cx = 32 + col + 1;
    const int cy = 32 + row + 1;
    if (cb > 255 || cx > 255 || cy > 255)
        return QByteArray();
    QByteArray out;
    out.reserve(6);
    out.append("\x1b[M");
    out.append(static_cast<char>(cb));
    out.append(static_cast<char>(cx));
    out.append(static_cast<char>(cy));
    return out;
}

} // namespace zerminal
