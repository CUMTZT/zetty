#include "ui/TerminalView.h"
#ifdef Q_OS_WIN
#include "core/Wsl.h"
#endif
#include "ui/TerminalViewInternal.h"
#include "core/QtCompat.h"

#include "core/BuiltinSshBackend.h"
#include "core/PromptDirectoryParser.h"
#include "core/TerminalInputEncoder.h"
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
#include <QDir>
#include <QDragEnterEvent>
#include <QFileInfo>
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
#include <QToolTip>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace zetty {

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
            QCoreApplication::translate("zetty", "粘贴内容超过 4 MiB，已取消本次粘贴。请分块粘贴，或改用文件传输。"));
        return;
    }
    QString normalized = text;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\r"));
    normalized.replace(QLatin1Char('\n'), QLatin1Char('\r'));
    const bool bracketed = emulator_->bracketedPasteMode();
    const qint64 wrapperBytes = bracketed ? 12 : 0;
    if (utf8EncodedSizeExceeds(normalized, kMaxPasteBytes - wrapperBytes)) {
        emit inputRejected(
            QCoreApplication::translate("zetty", "粘贴内容超过 4 MiB，已取消本次粘贴。请分块粘贴，或改用文件传输。"));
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
            QCoreApplication::translate("zetty", "粘贴内容超过 4 MiB，已取消本次粘贴。请分块粘贴，或改用文件传输。"));
        return;
    }
    if (pendingInputBytes() + bytes.size() > kMaxQueuedInputBytes) {
        emit inputRejected(
            QCoreApplication::translate("zetty", "终端当前输入积压较多，已取消本次粘贴。请稍后重试。"));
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

QString TerminalView::localWorkingDirectory() const
{
    if (!currentSpec_.isLocal)
        return QString();
#ifdef Q_OS_WIN
    if (!currentSpec_.request.wslDistribution.isEmpty()) {
        const PromptDirectoryParser::PromptLocation prompt =
            emulator_ ? PromptDirectoryParser::parseLocation(*emulator_)
                      : PromptDirectoryParser::PromptLocation();
        QString path = currentDirectory();
        if (!path.startsWith(QLatin1Char('/')))
            path = prompt.directory;
        if (path.isEmpty())
            path = currentSpec_.detail;
        if (path.startsWith(QLatin1Char('~')))
            path = Wsl::resolvePromptPath(prompt.user, path);
        return Wsl::explorerPath(currentSpec_.request.wslDistribution, path);
    }
#endif
    const auto existingDirectory = [](const QString &raw) -> QString {
        QString path = raw.trimmed();
        if (path.isEmpty())
            return QString();
        if (path == QLatin1String("~"))
            path = QDir::homePath();
        else if (path.startsWith(QLatin1String("~/")))
            path = QDir::homePath() + path.mid(1);
        if (!QDir::isAbsolutePath(path))
            return QString();
        path = QDir::cleanPath(path);
        const QFileInfo info(path);
        return info.exists() && info.isDir() ? path : QString();
    };

    if (pty_) {
        const QString processDirectory =
            existingDirectory(pty_->workingDirectory());
        if (!processDirectory.isEmpty())
            return processDirectory;
    }
    const QStringList candidates = {
        currentDirectory(),
        promptDirectory(),
        currentSpec_.workingDirectory,
    };
    for (const QString &candidate : candidates) {
        const QString directory = existingDirectory(candidate);
        if (!directory.isEmpty())
            return directory;
    }
    return QString();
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
    pendingInput_.append(data);
    flushPendingInput();
}

void TerminalView::consumePendingInput(int bytes)
{
    if (bytes <= 0)
        return;
    pendingInput_.consume(bytes);
    if (pendingInput_.isEmpty())
        pendingInput_.shrinkIfEmpty();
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
            const QByteArray chunk = pendingInput_.prefix(static_cast<int>(size));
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
                const QByteArray chunk = pendingInput_.prefix(static_cast<int>(size));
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
        QCoreApplication::translate("zetty", "终端输入积压过多，新增输入未发送。请等待当前输入处理后再试。"));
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

bool TerminalView::handleClipboardShortcut(QKeyEvent *event)
{
    const Qt::KeyboardModifiers modifiers = event->modifiers();
    const QKeySequence eventSequence(int(modifiers) | event->key());
    QKeySequence copySequence(effectiveShortcutKeys(QStringLiteral("copy"), shortcuts_.value(QStringLiteral("copy"))).value(0));
    QKeySequence pasteSequence(effectiveShortcutKeys(QStringLiteral("paste"), shortcuts_.value(QStringLiteral("paste"))).value(0));
    if (!copySequence.isEmpty() && eventSequence == copySequence) {
        if (selection_.isActive())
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
        if (selection_.isActive())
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
    const QByteArray encoded = TerminalInputEncoder::encodeKey(
        event, emulator_->applicationCursorKeys(),
        emulator_->kittyKeyboardFlags(), false, event->isAutoRepeat());
    if (encoded.isEmpty()) {
        event->ignore();
        return;
    }
    if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter)
        && !(event->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
        captureStickyCommand();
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

void TerminalView::keyReleaseEvent(QKeyEvent *event)
{
    if (!emulator_ || !isSessionActive()) {
        event->ignore();
        return;
    }
    const int flags = emulator_->kittyKeyboardFlags();
    if ((flags & TerminalInputEncoder::KittyReportEventTypes) == 0
        || event->isAutoRepeat()) {
        event->ignore();
        return;
    }
    const QByteArray encoded = TerminalInputEncoder::encodeKey(
        event, emulator_->applicationCursorKeys(), flags, true, false);
    if (encoded.isEmpty()) {
        event->ignore();
        return;
    }
    writeRaw(encoded);
    event->accept();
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
    if (event->button() == Qt::LeftButton && activeStickyCommand()
        && stickyHeaderRect().contains(pos)) {
        if (stickyCopyRect().contains(pos))
            copyStickyCommand();
        else
            jumpToStickyCommand();
        event->accept();
        return;
    }
    const QPoint cell = cellAt(pos);
    const bool shift = event->modifiers().testFlag(Qt::ShiftModifier);
    if (event->button() == Qt::LeftButton && !shift
        && pos.x() >= kPadLeft && pos.y() >= kPadTop
        && pos.x() < kPadLeft + cols_ * fonts_.cellWidth()
        && pos.y() < kPadTop + rows_ * fonts_.cellHeight()) {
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
    if (terminalSettings_.copyOnSelect && selection_.isActive() && !shift && !linkPress
        && selectionContains(selectionRow, cell.x())) {
        copySelection();
        clearSelection();
        update();
        event->accept();
        return;
    }
    if (shift && selection_.isActive()) {
        selection_.extendActiveHead(QPoint(cell.x(), selectionRow));
        update();
    } else {
        selection_.beginDrag(QPoint(cell.x(), selectionRow));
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
    if (activeStickyCommand() && stickyHeaderRect().contains(pos)) {
        event->accept();
        return;
    }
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
        const QByteArray encoded = TerminalInputEncoder::encodeMouse(
            idx, cell.x(), cell.y(), true, false, modifiers,
            emulator_->sgrMouseMode(), cols_, rows_);
        if (!encoded.isEmpty())
            writeRaw(encoded);
    } else if (release) {
        if (mouseReportButton_ < 0 || buttonIndex(button) != mouseReportButton_)
            return;
        const QByteArray encoded = TerminalInputEncoder::encodeMouse(
            mouseReportButton_, cell.x(), cell.y(), false, false, modifiers,
            emulator_->sgrMouseMode(), cols_, rows_);
        if (!encoded.isEmpty())
            writeRaw(encoded);
        mouseReportButton_ = -1;
    } else {
        if (mouseReportButton_ >= 0 && (mode == 1002 || mode == 1003)) {
            const QByteArray encoded = TerminalInputEncoder::encodeMouse(
                mouseReportButton_ + 32, cell.x(), cell.y(), true, true, modifiers,
                emulator_->sgrMouseMode(), cols_, rows_);
            if (!encoded.isEmpty())
                writeRaw(encoded);
        } else if (mouseReportButton_ < 0 && mode == 1003) {
            const QByteArray encoded = TerminalInputEncoder::encodeMouse(
                35, cell.x(), cell.y(), true, true, modifiers,
                emulator_->sgrMouseMode(), cols_, rows_);
            if (!encoded.isEmpty())
                writeRaw(encoded);
        }
    }
}

void TerminalView::mouseMoveEvent(QMouseEvent *event)
{
    const QPointF pos = mouseLocalPosition(event);
    const bool stickyVisible = activeStickyCommand() != nullptr;
    const bool overSticky = stickyVisible && stickyHeaderRect().contains(pos);
    const bool overCopy = overSticky && stickyCopyRect().contains(pos);
    if (overSticky != stickyHeaderHovered_ || overCopy != stickyCopyHovered_) {
        stickyHeaderHovered_ = overSticky;
        stickyCopyHovered_ = overCopy;
        if (overSticky) {
            clearHoveredLink();
            setCursor(Qt::PointingHandCursor);
            const QString tip = overCopy
                ? QCoreApplication::translate("zetty", "复制命令")
                : QCoreApplication::translate("zetty", "点击跳转到命令位置");
            QToolTip::showText(mouseGlobalPosition(event), tip, this);
        } else {
            QToolTip::hideText();
            setCursor(Qt::IBeamCursor);
        }
        update(stickyHeaderRect().toAlignedRect());
    }
    if (overSticky) {
        event->accept();
        return;
    }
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
    if (selection_.isDragging() && event->buttons().testFlag(Qt::LeftButton)) {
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
    if (event->button() == Qt::LeftButton && selection_.isDragging()) {
        selection_.finishDrag();
        if (!selection_.isActive()) {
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
        const QByteArray encoded = TerminalInputEncoder::encodeMouse(
            button, cell.x(), cell.y(), true, false, event->modifiers(),
            emulator_->sgrMouseMode(), cols_, rows_);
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
    if (stickyHeaderHovered_ || stickyCopyHovered_) {
        stickyHeaderHovered_ = false;
        stickyCopyHovered_ = false;
        update(stickyHeaderRect().toAlignedRect());
    }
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
                                  QCoreApplication::translate("zetty", "打开链接"));
        menu.addSeparator();
    }
  QAction *copy = menu.addAction(makeIcon(IconType::Copy, t.textSecondary, 16),
                                    QCoreApplication::translate("zetty", "复制"));
    copy->setShortcut(QKeySequence(shortcutTexts(QStringLiteral("copy"), shortcuts_).value(0)));
    copy->setEnabled(selection_.isActive() && hasNonWhitespaceSelection());
    QAction *paste = menu.addAction(makeIcon(IconType::Paste, t.textSecondary, 16),
                                     QCoreApplication::translate("zetty", "粘贴"));
    paste->setShortcut(QKeySequence(shortcutTexts(QStringLiteral("paste"), shortcuts_).value(0)));
    const QClipboard *clipboard = QApplication::clipboard();
    const QMimeData *clipboardMime =
        clipboard ? clipboard->mimeData(QClipboard::Clipboard) : nullptr;
    const bool canPaste = isSessionActive() && clipboardMime && clipboardMime->hasText();
    paste->setEnabled(canPaste);
    QAction *find = menu.addAction(makeIcon(IconType::Search, t.textSecondary, 16),
                                   QCoreApplication::translate("zetty", "查找…"));
    find->setShortcut(QKeySequence(shortcutTexts(QStringLiteral("find"), shortcuts_).value(0)));
    QAction *selectAllAction = menu.addAction(QCoreApplication::translate("zetty", "全选"));
    selectAllAction->setEnabled(rows_ > 0 && cols_ > 0);
    QAction *clear = menu.addAction(makeIcon(IconType::Trash, t.textSecondary, 16),
                                     QCoreApplication::translate("zetty", "清空回滚缓冲区"));
    clear->setEnabled(emulator_->historySize() > 0);
    QAction *stickyToggle = menu.addAction(QCoreApplication::translate("zetty", "命令栏吸顶"));
    stickyToggle->setCheckable(true);
    stickyToggle->setChecked(terminalSettings_.stickyCommandHeader);
    menu.addSeparator();
    QAction *splitRight = menu.addAction(makeIcon(IconType::SplitRight, t.textSecondary, 16),
                                          QCoreApplication::translate("zetty", "向右分割"));
    splitRight->setShortcut(QKeySequence(shortcutTexts(QStringLiteral("split-right"), shortcuts_).value(0)));
    QAction *splitDown = menu.addAction(makeIcon(IconType::SplitDown, t.textSecondary, 16),
                                         QCoreApplication::translate("zetty", "向下分割"));
    splitDown->setShortcut(QKeySequence(shortcutTexts(QStringLiteral("split-down"), shortcuts_).value(0)));
    QAction *openSftp = nullptr;
    QAction *openLocalFolder = nullptr;
    if (currentSpec_.isLocal) {
        openLocalFolder = menu.addAction(makeIcon(IconType::FolderOpen, t.textSecondary, 16),
                                         QCoreApplication::translate("zetty", "在文件管理器中打开"));
        openLocalFolder->setEnabled(isSessionActive()
                                    && !localWorkingDirectory().isEmpty());
    } else {
        openSftp = menu.addAction(makeIcon(IconType::FolderOpen, t.textSecondary, 16),
                                  QCoreApplication::translate("zetty", "在 SFTP 中打开"));
        openSftp->setEnabled(currentSpec_.hasSshSnapshot);
    }
    menu.addSeparator();
    QAction *reconnect = menu.addAction(makeIcon(IconType::Reconnect, t.textSecondary, 16),
                                         QCoreApplication::translate("zetty", "重新连接"));
    QAction *reconnectWithProxy = nullptr;
    QAction *reconnectWithoutProxy = nullptr;
    const bool hasOverride = currentSpec_.request.hasProxyOverride;
    if (currentSpec_.isLocal) {
        reconnectWithProxy = menu.addAction(
            makeIcon(IconType::Shield, t.textSecondary, 16),
            hasOverride ? QCoreApplication::translate("zetty", "更换临时代理并重新打开…")
                        : QCoreApplication::translate("zetty", "通过代理重新打开…"));
        if (hasOverride) {
            reconnectWithoutProxy = menu.addAction(
                QCoreApplication::translate("zetty", "恢复原配置重新打开"));
        }
    } else if (currentSpec_.hasSshSnapshot) {
        reconnectWithProxy = menu.addAction(
            makeIcon(IconType::Shield, t.textSecondary, 16),
            hasOverride ? QCoreApplication::translate("zetty", "更换临时代理并重新连接…")
                        : QCoreApplication::translate("zetty", "通过代理重新连接…"));
        if (hasOverride) {
            reconnectWithoutProxy = menu.addAction(
                QCoreApplication::translate("zetty", "恢复原配置重新连接"));
        }
    }
    QAction *close = menu.addAction(makeIcon(IconType::Close, t.textSecondary, 16),
                                     QCoreApplication::translate("zetty", "关闭窗格"));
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
    else if (chosen == stickyToggle) {
        const bool enabled = stickyToggle->isChecked();
        terminalSettings_.stickyCommandHeader = enabled;
        stickyHeaderHovered_ = false;
        stickyCopyHovered_ = false;
        update();
        emit stickyCommandHeaderToggled(enabled);
    }
    else if (chosen == splitRight)
        emit splitRequested(Qt::Horizontal);
    else if (chosen == splitDown)
        emit splitRequested(Qt::Vertical);
    else if (openSftp && chosen == openSftp)
        emit sftpRequested();
    else if (openLocalFolder && chosen == openLocalFolder)
        emit openLocalDirectoryRequested(localWorkingDirectory());
    else if (chosen == reconnect)
        emit reconnectRequested();
    else if (reconnectWithProxy && chosen == reconnectWithProxy)
        emit reconnectWithProxyRequested();
    else if (reconnectWithoutProxy && chosen == reconnectWithoutProxy)
        emit reconnectWithoutProxyRequested();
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
        const int x = static_cast<int>(kPadLeft + emulator_->cursorX() * fonts_.cellWidth());
        const int y = static_cast<int>(kPadTop + emulator_->cursorY() * fonts_.cellHeight());
        return QRectF(x, y, fonts_.cellWidth(), fonts_.cellHeight());
    }
    case Qt::ImFont:
        return fonts_.baseFont();
    case Qt::ImCursorPosition:
    case Qt::ImAnchorPosition:
        return 0;
    default:
        return QWidget::inputMethodQuery(query);
    }
}

} // namespace zetty
