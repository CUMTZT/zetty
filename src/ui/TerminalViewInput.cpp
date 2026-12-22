#include "ui/TerminalView.h"
#include "ui/TerminalViewInternal.h"
#include "core/QtCompat.h"

#include "core/BuiltinSshBackend.h"
#include "core/PromptDirectoryParser.h"
#include "core/PtyProcess.h"
#include "core/TerminalEmulator.h"
#include "core/TerminalLink.h"
#include "ui/IconPainter.h"
#include "ui/LocalFileDrop.h"
#include "ui/ShortcutUtils.h"
#include "ui/TerminalFont.h"
#include "ui/Theme.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFocusEvent>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QKeySequence>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QResizeEvent>
#include <QScrollBar>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace zerminal {

using namespace terminal_view;

void TerminalView::sendPasted(const QString &text)
{
    if (text.isEmpty() || !isSessionActive())
        return;
    // CRLF normalization can shrink the string by at most half, so anything
    // above 2x the byte budget is guaranteed to be rejected; avoid copying huge
    // clipboard contents before checking.
    if (static_cast<qint64>(text.size()) > kMaxPasteBytes * 2) {
        emit inputRejected(
            QStringLiteral("粘贴内容超过 4 MiB，已取消本次粘贴。请分块粘贴，或改用文件传输。"));
        return;
    }
    QString normalized = text;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\r"));
    normalized.replace(QLatin1Char('\n'), QLatin1Char('\r'));
    const bool bracketed = emulator_->bracketedPasteMode();
    const qint64 wrapperBytes = bracketed ? 12 : 0;
    if (utf8EncodedSizeExceeds(normalized, kMaxPasteBytes - wrapperBytes)) {
        emit inputRejected(
            QStringLiteral("粘贴内容超过 4 MiB，已取消本次粘贴。请分块粘贴，或改用文件传输。"));
        return;
    }
    QByteArray bytes;
    if (bracketed) {
        bytes.append("\x1b[200~");
        bytes.append(normalized.toUtf8());
        bytes.append("\x1b[201~");
    } else {
        bytes = normalized.toUtf8();
    }
    if (bytes.size() > kMaxPasteBytes) {
        emit inputRejected(
            QStringLiteral("粘贴内容超过 4 MiB，已取消本次粘贴。请分块粘贴，或改用文件传输。"));
        return;
    }
    if (pendingInputBytes() + bytes.size() > kMaxQueuedInputBytes) {
        emit inputRejected(
            QStringLiteral("终端当前输入积压较多，已取消本次粘贴。请稍后重试。"));
        return;
    }
    scrollToBottom();
    clearSelection();
    resetCursorBlink();
    writeRaw(bytes);
}

void TerminalView::pasteClipboard()
{
    if (!isSessionActive())
        return;
    QClipboard *clipboard = QApplication::clipboard();
    if (!clipboard)
        return;
    const QString text = clipboard->text(QClipboard::Clipboard);
    if (!text.isEmpty())
        sendPasted(text);
}

bool TerminalView::canChangeRemoteDirectoryInPlace() const
{
    return isSessionActive() && state_ != State::Starting && !isAlternateScreen()
        && (pty_ || builtin_);
}

bool TerminalView::changeRemoteDirectory(const QString &remoteDirectory)
{
    if (!isValidSessionRemoteDirectory(remoteDirectory)
        || !canChangeRemoteDirectoryInPlace()) {
        return false;
    }
    QByteArray bytes = remoteCdCommand(remoteDirectory).toUtf8();
    bytes.replace('\n', '\r');
    scrollToBottom();
    clearSelection();
    resetCursorBlink();
    writeRaw(bytes);
    return true;
}

QString TerminalView::promptDirectory() const
{
    return emulator_ ? PromptDirectoryParser::parse(*emulator_) : QString();
}

void TerminalView::focusTerminal()
{
    setFocus(Qt::OtherFocusReason);
}

void TerminalView::writeRaw(const QByteArray &data, bool terminalReply)
{
    if (data.isEmpty() || (!pty_ && !builtin_))
        return;
    if (!terminalReply && !sendingInitialInput_ && !initialInput_.isEmpty()) {
        if (initialInputTimer_)
            initialInputTimer_->stop();
        initialInput_.clear();
    }
    const qint64 queued = pendingInputBytes();
    if (terminalReply) {
        if (queued + data.size() > kMaxQueuedInputBytes + kMaxTerminalReplyBytes)
            return;
    } else if (queued + data.size() > kMaxQueuedInputBytes) {
        notifyInputQueueFull();
        return;
    }
    if (pendingInputOffset_ > 0
        && (pendingInputOffset_ >= 256 * 1024
            || pendingInputOffset_ * 2 >= pendingInput_.size())) {
        pendingInput_.remove(0, pendingInputOffset_);
        pendingInputOffset_ = 0;
    }
    pendingInput_.append(data);
    flushPendingInput();
}

void TerminalView::consumePendingInput(int bytes)
{
    if (bytes <= 0)
        return;
    const int remaining =
        qMax(0, pendingInput_.size() - pendingInputOffset_);
    pendingInputOffset_ += qMin(bytes, remaining);
    if (pendingInputOffset_ >= pendingInput_.size()) {
        pendingInput_.clear();
        pendingInputOffset_ = 0;
    } else if (pendingInputOffset_ >= 256 * 1024
               && pendingInputOffset_ * 2 >= pendingInput_.size()) {
        pendingInput_.remove(0, pendingInputOffset_);
        pendingInputOffset_ = 0;
    }
}

void TerminalView::flushPendingInput()
{
    ITerminalTransport *transport = activeTransport();
    if (flushingInput_ || pendingInputBytes() <= 0 || !transport)
        return;
    flushingInput_ = true;
    if (!transport->isAsyncWriteManaged()) {
        while (pendingInputBytes() > 0) {
            const qint64 capacity = transport->writeCapacity();
            if (capacity <= 0)
                break;
            const qint64 size = qMin<qint64>(
                kInputChunkBytes, qMin<qint64>(capacity, pendingInputBytes()));
            if (size <= 0)
                break;
            const QByteArray chunk =
                pendingInput_.mid(pendingInputOffset_, static_cast<int>(size));
            if (!transport->sendInput(chunk))
                break;
            consumePendingInput(chunk.size());
        }
    } else if (inFlightInputBytes_ == 0) {
        const qint64 capacity = transport->writeCapacity() - builtinInputPending_;
        if (capacity > 0) {
            const qint64 size = qMin<qint64>(
                kInputChunkBytes, qMin<qint64>(capacity, pendingInputBytes()));
            if (size > 0) {
                const QByteArray chunk =
                    pendingInput_.mid(pendingInputOffset_, static_cast<int>(size));
                inFlightInputBytes_ = size;
                transport->sendInput(chunk);
            }
        }
    }
    flushingInput_ = false;
}

void TerminalView::clearPendingInput()
{
    pendingInput_.clear();
    pendingInputOffset_ = 0;
    inFlightInputBytes_ = 0;
    builtinInputPending_ = 0;
    flushingInput_ = false;
}

void TerminalView::notifyInputQueueFull()
{
    if (inputRejectCooldown_.isValid() && inputRejectCooldown_.elapsed() < 2000)
        return;
    inputRejectCooldown_.restart();
    emit inputRejected(
        QStringLiteral("终端输入积压过多，新增输入未发送。请等待当前输入处理后再试。"));
}

void TerminalView::onBuiltinInputBufferChanged(qint64 pendingBytes, qint64 acceptedBytes)
{
    builtinInputPending_ = qMax<qint64>(0, pendingBytes);
    if (acceptedBytes > 0 && inFlightInputBytes_ > 0) {
        const qint64 consume = qMin(acceptedBytes, inFlightInputBytes_);
        const qint64 removable = qMin<qint64>(consume, pendingInputBytes());
        if (removable > 0)
            consumePendingInput(static_cast<int>(removable));
        inFlightInputBytes_ -= consume;
        if (inFlightInputBytes_ < 0)
            inFlightInputBytes_ = 0;
    }
    flushPendingInput();
}

void TerminalView::onBuiltinInputRejected()
{
    inFlightInputBytes_ = 0;
    flushPendingInput();
}

int TerminalView::xtermModifierParam(Qt::KeyboardModifiers modifiers) const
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

QByteArray TerminalView::encodeKey(QKeyEvent *event) const
{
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
    const bool appCursor = emulator_->applicationCursorKeys();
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

bool TerminalView::handleClipboardShortcut(QKeyEvent *event)
{
    const Qt::KeyboardModifiers modifiers = event->modifiers();
    const QKeySequence eventSequence(int(modifiers) | event->key());
    QKeySequence copySequence(effectiveShortcutKeys(QStringLiteral("copy"), shortcuts_.value(QStringLiteral("copy"))).value(0));
    QKeySequence pasteSequence(effectiveShortcutKeys(QStringLiteral("paste"), shortcuts_.value(QStringLiteral("paste"))).value(0));
    if (!copySequence.isEmpty() && eventSequence == copySequence) {
        if (hasSelection_)
            copySelection();
        event->accept();
        return true;
    }
    if (!pasteSequence.isEmpty() && eventSequence == pasteSequence) {
        pasteClipboard();
        event->accept();
        return true;
    }
    const bool ctrl = modifiers.testFlag(Qt::ControlModifier);
    const bool shift = modifiers.testFlag(Qt::ShiftModifier);
    if (ctrl && event->key() == Qt::Key_Insert) {
        if (hasSelection_)
            copySelection();
        event->accept();
        return true;
    }
    if (shift && event->key() == Qt::Key_Insert) {
        pasteClipboard();
        event->accept();
        return true;
    }
    return false;
}

void TerminalView::setShortcutConfig(const QMap<QString, ShortcutState> &shortcuts)
{
    shortcuts_ = shortcuts;
}

void TerminalView::handleKeyPress(QKeyEvent *event)
{
    if (!isSessionActive()) {
        event->ignore();
        return;
    }
    const QByteArray encoded = encodeKey(event);
    if (encoded.isEmpty()) {
        event->ignore();
        return;
    }
    scrollToBottom();
    clearSelection();
    resetCursorBlink();
    writeRaw(encoded);
    event->accept();
}

void TerminalView::keyPressEvent(QKeyEvent *event)
{
    if (handleClipboardShortcut(event))
        return;
    handleKeyPress(event);
}

bool TerminalView::focusNextPrevChild(bool next)
{
    Q_UNUSED(next);
    return false;
}

void TerminalView::focusInEvent(QFocusEvent *event)
{
    QWidget::focusInEvent(event);
    resetCursorBlink();
    if (emulator_->focusEventsMode() && isSessionActive())
        writeRaw(QByteArrayLiteral("\x1b[I"));
    emit focusGainedTerminal();
    update();
}

void TerminalView::focusOutEvent(QFocusEvent *event)
{
    QWidget::focusOutEvent(event);
    if (emulator_->focusEventsMode() && isSessionActive())
        writeRaw(QByteArrayLiteral("\x1b[O"));
    updateBlinkState();
    update();
}

bool TerminalView::looksLikeAppMouse(Qt::KeyboardModifiers modifiers) const
{
    return emulator_->mouseTrackingMode() != 0
        && !modifiers.testFlag(Qt::ShiftModifier) && scrollOffset_ == 0
        && isSessionActive();
}

void TerminalView::mousePressEvent(QMouseEvent *event)
{
    setFocus(Qt::MouseFocusReason);
    pressedLink_ = TerminalLinkMatch();
    if (event->button() == Qt::RightButton) {
        event->ignore();
        return;
    }
    const QPointF pos = mouseLocalPosition(event);
    const QPoint cell = cellAt(pos);
    const bool shift = event->modifiers().testFlag(Qt::ShiftModifier);
    if (event->button() == Qt::LeftButton && !shift
        && pos.x() >= kPadLeft && pos.y() >= kPadTop
        && pos.x() < kPadLeft + cols_ * cellWidth_
        && pos.y() < kPadTop + rows_ * cellHeight_) {
        pressedLink_ =
            terminalLinkAt(*emulator_, globalRowForViewportRow(cell.y()), cell.x());
    }
    const bool linkPress = !pressedLink_.url.isEmpty();
    if (looksLikeAppMouse(event->modifiers()) && !linkPress
        && (event->button() == Qt::LeftButton || event->button() == Qt::MiddleButton)) {
        lastMouseCell_ = cell;
        updateAppMouse(pos, event->buttons(), event->button(), true, false, event->modifiers());
        event->accept();
        return;
    }
    if (event->button() == Qt::MiddleButton) {
        QClipboard *clipboard = QApplication::clipboard();
        if (clipboard && isSessionActive()) {
            const QString selection = clipboard->text(QClipboard::Selection);
            if (!selection.isEmpty())
                sendPasted(selection);
        }
        event->accept();
        return;
    }
    if (event->button() != Qt::LeftButton) {
        event->ignore();
        return;
    }

    const int selectionRow = globalRowForViewportRow(cell.y());
    if (terminalSettings_.copyOnSelect && hasSelection_ && !shift && !linkPress
        && selectionContains(selectionRow, cell.x())) {
        copySelection();
        clearSelection();
        update();
        event->accept();
        return;
    }
    if (shift && hasSelection_) {
        selectionHead_ = QPoint(cell.x(), selectionRow);
        selecting_ = true;
        update();
    } else {
        selectionAnchor_ = QPoint(cell.x(), selectionRow);
        selectionHead_ = selectionAnchor_;
        hasSelection_ = false;
        selecting_ = true;
        update();
    }
    event->accept();
}

void TerminalView::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton) {
        event->ignore();
        return;
    }
    const QPointF pos = mouseLocalPosition(event);
    if (looksLikeAppMouse(event->modifiers())) {
        updateAppMouse(pos, event->buttons(), Qt::LeftButton, true, false, event->modifiers());
        event->accept();
        return;
    }
    const QPoint cell = cellAt(pos);
    selectWordAt(cell);
    event->accept();
}

void TerminalView::updateAppMouse(const QPointF &pos, Qt::MouseButtons buttons,
                                  Qt::MouseButton button, bool press, bool release,
                                  Qt::KeyboardModifiers modifiers)
{
    Q_UNUSED(buttons);
    const int mode = emulator_->mouseTrackingMode();
    if (mode == 0 || !isSessionActive())
        return;
    const QPoint cell = cellAt(pos);
    auto buttonIndex = [](Qt::MouseButton b) {
        switch (b) {
        case Qt::LeftButton: return 0;
        case Qt::MiddleButton: return 1;
        case Qt::RightButton: return 2;
        default: return -1;
        }
    };
    if (press) {
        const int idx = buttonIndex(button);
        if (idx < 0)
            return;
        mouseReportButton_ = idx;
        const QByteArray encoded = encodeMouse(idx, cell.x(), cell.y(), true, false, modifiers);
        if (!encoded.isEmpty())
            writeRaw(encoded);
    } else if (release) {
        if (mouseReportButton_ < 0 || buttonIndex(button) != mouseReportButton_)
            return;
        const QByteArray encoded =
            encodeMouse(mouseReportButton_, cell.x(), cell.y(), false, false, modifiers);
        if (!encoded.isEmpty())
            writeRaw(encoded);
        mouseReportButton_ = -1;
    } else {
        if (mouseReportButton_ >= 0 && (mode == 1002 || mode == 1003)) {
            const QByteArray encoded = encodeMouse(mouseReportButton_ + 32, cell.x(), cell.y(),
                                                   true, true, modifiers);
            if (!encoded.isEmpty())
                writeRaw(encoded);
        } else if (mouseReportButton_ < 0 && mode == 1003) {
            const QByteArray encoded = encodeMouse(35, cell.x(), cell.y(), true, true, modifiers);
            if (!encoded.isEmpty())
                writeRaw(encoded);
        }
    }
}

QByteArray TerminalView::encodeMouse(int button, int col, int row, bool press, bool motion,
                                     Qt::KeyboardModifiers modifiers) const
{
    int modBits = 0;
    if (modifiers.testFlag(Qt::ShiftModifier))
        modBits |= 4;
    if (terminalAltDown(modifiers))
        modBits |= 8;
    if (terminalControlDown(modifiers))
        modBits |= 16;
    col = qBound(0, col, cols_ - 1);
    row = qBound(0, row, rows_ - 1);
    if (emulator_->sgrMouseMode()) {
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

void TerminalView::mouseMoveEvent(QMouseEvent *event)
{
    const QPointF pos = mouseLocalPosition(event);
    if (event->buttons() == Qt::NoButton)
        updateHoveredLink(pos);
    else
        clearHoveredLink();
    const int mode = emulator_->mouseTrackingMode();
    if (looksLikeAppMouse(event->modifiers())) {
        const bool buttonHeld = mouseReportButton_ >= 0;
        if ((buttonHeld && (mode == 1002 || mode == 1003)) || (!buttonHeld && mode == 1003)) {
            const QPoint cell = cellAt(pos);
            if (cell != lastMouseCell_) {
                lastMouseCell_ = cell;
                updateAppMouse(pos, event->buttons(), Qt::NoButton, false, false,
                               event->modifiers());
            }
        }
        event->accept();
        return;
    }
    if (selecting_ && event->buttons().testFlag(Qt::LeftButton)) {
        updateSelectionTo(cellAt(pos));
        event->accept();
        return;
    }
    event->ignore();
}

void TerminalView::mouseReleaseEvent(QMouseEvent *event)
{
    const TerminalLinkMatch pressedLink = pressedLink_;
    pressedLink_ = TerminalLinkMatch();
    if (mouseReportButton_ >= 0
        && (event->button() == Qt::LeftButton || event->button() == Qt::MiddleButton)) {
        updateAppMouse(mouseLocalPosition(event), event->buttons(), event->button(), false, true,
                       event->modifiers());
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && selecting_) {
        selecting_ = false;
        if (!hasSelection_) {
            selectionAnchor_ = QPoint();
            selectionHead_ = QPoint();
            if (!pressedLink.url.isEmpty()) {
                update();
                emit urlActivated(pressedLink.url);
                event->accept();
                return;
            }
        }
        update();
        event->accept();
        return;
    }
    event->ignore();
}

void TerminalView::wheelEvent(QWheelEvent *event)
{
    const int delta = event->angleDelta().y();
    if (delta == 0) {
        event->ignore();
        return;
    }
    if (looksLikeAppMouse(event->modifiers()) && !terminalControlDown(event->modifiers())) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        const QPoint cell = cellAt(event->position());
#else
        const QPoint cell = cellAt(event->posF());
#endif
        const int button = delta > 0 ? 64 : 65;
        const QByteArray encoded = encodeMouse(button, cell.x(), cell.y(), true, false,
                                               event->modifiers());
        if (!encoded.isEmpty())
            writeRaw(encoded);
        event->accept();
        return;
    }
    if (emulator_->isAlternateScreen()) {
        event->accept();
        return;
    }
    wheelRemainder_ += delta;
    const int notches = wheelRemainder_ / 120;
    wheelRemainder_ -= notches * 120;
    if (notches == 0) {
        event->accept();
        return;
    }
    setScrollOffset(scrollOffset_ + notches * kLinesPerWheelNotch);
    event->accept();
}

void TerminalView::leaveEvent(QEvent *event)
{
    clearHoveredLink();
    pressedLink_ = TerminalLinkMatch();
    QWidget::leaveEvent(event);
}

void TerminalView::contextMenuEvent(QContextMenuEvent *event)
{
    if (terminalSettings_.rightClickPaste && isSessionActive()
        && event->reason() == QContextMenuEvent::Mouse
        && !event->modifiers().testFlag(Qt::ShiftModifier)) {
        setFocus(Qt::MouseFocusReason);
        pasteClipboard();
        event->accept();
        return;
    }

    const Theme &t = theme();
    QPointer<TerminalView> self(this);
    QMenu menu;
    const QPoint linkCell = cellAt(QPointF(event->pos()));
    const QUrl linkUrl =
        terminalUrlAt(*emulator_, globalRowForViewportRow(linkCell.y()), linkCell.x());
    QAction *openLink = nullptr;
    if (!linkUrl.isEmpty()) {
        openLink = menu.addAction(makeIcon(IconType::Link, t.textSecondary, 16),
                                  QStringLiteral("打开链接"));
        menu.addSeparator();
    }
  QAction *copy = menu.addAction(makeIcon(IconType::Copy, t.textSecondary, 16),
                                    QStringLiteral("复制"));
    copy->setShortcut(QKeySequence(shortcutTexts(QStringLiteral("copy"), shortcuts_).value(0)));
    copy->setEnabled(hasSelection_ && hasNonWhitespaceSelection());
    QAction *paste = menu.addAction(makeIcon(IconType::Paste, t.textSecondary, 16),
                                     QStringLiteral("粘贴"));
    paste->setShortcut(QKeySequence(shortcutTexts(QStringLiteral("paste"), shortcuts_).value(0)));
    const QClipboard *clipboard = QApplication::clipboard();
    const QMimeData *clipboardMime =
        clipboard ? clipboard->mimeData(QClipboard::Clipboard) : nullptr;
    const bool canPaste = isSessionActive() && clipboardMime && clipboardMime->hasText();
    paste->setEnabled(canPaste);
    QAction *find = menu.addAction(makeIcon(IconType::Search, t.textSecondary, 16),
                                   QStringLiteral("查找…"));
    find->setShortcut(QKeySequence(shortcutTexts(QStringLiteral("find"), shortcuts_).value(0)));
    QAction *selectAllAction = menu.addAction(QStringLiteral("全选"));
    selectAllAction->setEnabled(rows_ > 0 && cols_ > 0);
    QAction *clear = menu.addAction(makeIcon(IconType::Trash, t.textSecondary, 16),
                                     QStringLiteral("清空回滚缓冲区"));
    clear->setEnabled(emulator_->historySize() > 0);
    menu.addSeparator();
    QAction *splitRight = menu.addAction(makeIcon(IconType::SplitRight, t.textSecondary, 16),
                                          QStringLiteral("向右分割"));
    splitRight->setShortcut(QKeySequence(shortcutTexts(QStringLiteral("split-right"), shortcuts_).value(0)));
    QAction *splitDown = menu.addAction(makeIcon(IconType::SplitDown, t.textSecondary, 16),
                                         QStringLiteral("向下分割"));
    splitDown->setShortcut(QKeySequence(shortcutTexts(QStringLiteral("split-down"), shortcuts_).value(0)));
    QAction *openSftp = nullptr;
    if (!currentSpec_.isLocal) {
        openSftp = menu.addAction(makeIcon(IconType::FolderOpen, t.textSecondary, 16),
                                  QStringLiteral("在 SFTP 中打开"));
        openSftp->setEnabled(currentSpec_.hasSshSnapshot);
    }
    menu.addSeparator();
    QAction *reconnect = menu.addAction(makeIcon(IconType::Reconnect, t.textSecondary, 16),
                                         QStringLiteral("重新连接"));
    QAction *close = menu.addAction(makeIcon(IconType::Close, t.textSecondary, 16),
                                     QStringLiteral("关闭窗格"));
    close->setShortcut(QKeySequence(shortcutTexts(QStringLiteral("close-pane"), shortcuts_).value(0)));

    QAction *chosen = menu.exec(event->globalPos());
    if (!self || !chosen)
        return;
    if (chosen == openLink)
        emit urlActivated(linkUrl);
    else if (chosen == copy)
        copySelection();
    else if (chosen == paste)
        pasteClipboard();
    else if (chosen == find)
        emit searchRequested();
    else if (chosen == selectAllAction)
        selectAll();
    else if (chosen == clear)
        clearScrollback();
    else if (chosen == splitRight)
        emit splitRequested(Qt::Horizontal);
    else if (chosen == splitDown)
        emit splitRequested(Qt::Vertical);
    else if (openSftp && chosen == openSftp)
        emit sftpRequested();
    else if (chosen == reconnect)
        emit reconnectRequested();
    else if (chosen == close)
        emit closePaneRequested();
}

void TerminalView::dragEnterEvent(QDragEnterEvent *event)
{
    const QStringList files = localFilesFromDrop(event->mimeData());
    if (currentSpec_.isLocal || !currentSpec_.hasSshSnapshot || files.isEmpty()
        || !acceptLocalFileCopy(event)) {
        event->ignore();
    }
}

void TerminalView::dragMoveEvent(QDragMoveEvent *event)
{
    const QStringList files = localFilesFromDrop(event->mimeData());
    if (currentSpec_.isLocal || !currentSpec_.hasSshSnapshot || files.isEmpty()
        || !acceptLocalFileCopy(event)) {
        event->ignore();
    }
}

void TerminalView::dropEvent(QDropEvent *event)
{
    const QStringList files = localFilesFromDrop(event->mimeData());
    if (currentSpec_.isLocal || !currentSpec_.hasSshSnapshot || files.isEmpty()) {
        event->ignore();
        return;
    }
    if (!acceptLocalFileCopy(event)) {
        event->ignore();
        return;
    }
    emit localFilesDropped(files);
}

void TerminalView::inputMethodEvent(QInputMethodEvent *event)
{
    if (!event->commitString().isEmpty() && isSessionActive()) {
        const QString commit = event->commitString();
        imePreedit_.clear();
        scrollToBottom();
        clearSelection();
        resetCursorBlink();
        writeRaw(commit.toUtf8());
        event->accept();
        update();
        return;
    }
    imePreedit_ = event->preeditString();
    update();
    event->accept();
}

QVariant TerminalView::inputMethodQuery(Qt::InputMethodQuery query) const
{
    switch (query) {
    case Qt::ImEnabled:
        return true;
    case Qt::ImCursorRectangle: {
        const int x = static_cast<int>(kPadLeft + emulator_->cursorX() * cellWidth_);
        const int y = static_cast<int>(kPadTop + emulator_->cursorY() * cellHeight_);
        return QRectF(x, y, cellWidth_, cellHeight_);
    }
    case Qt::ImFont:
        return baseFont_;
    case Qt::ImCursorPosition:
    case Qt::ImAnchorPosition:
        return 0;
    default:
        return QWidget::inputMethodQuery(query);
    }
}

} // namespace zerminal
