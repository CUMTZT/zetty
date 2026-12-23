#include "core/TerminalInputEncoder.h"

#include <QChar>
#include <QKeyEvent>

namespace zerminal {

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
                                           bool applicationCursorKeys)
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
