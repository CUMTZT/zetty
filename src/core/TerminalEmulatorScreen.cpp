#include "core/TerminalEmulator.h"

#include <utility>

namespace zerminal {

void TerminalEmulator::saveCursor()
{
    savedCursor_.x = cx_;
    savedCursor_.y = cy_;
    savedCursor_.wrapPending = wrapPending_;
    savedCursor_.attrs = attrs_;
    savedCursor_.fg = fg_;
    savedCursor_.bg = bg_;
    savedCursor_.originMode = originMode_;
    savedCursor_.autoWrap = autoWrap_;
    savedCursor_.g0 = g0_;
    savedCursor_.g1 = g1_;
    savedCursor_.activeCharset = activeCharset_;
}

void TerminalEmulator::restoreCursor()
{
    cx_ = qBound(0, savedCursor_.x, cols_ - 1);
    cy_ = qBound(0, savedCursor_.y, rows_ - 1);
    wrapPending_ = savedCursor_.wrapPending;
    attrs_ = savedCursor_.attrs;
    fg_ = savedCursor_.fg;
    bg_ = savedCursor_.bg;
    originMode_ = savedCursor_.originMode;
    autoWrap_ = savedCursor_.autoWrap;
    g0_ = savedCursor_.g0;
    g1_ = savedCursor_.g1;
    activeCharset_ = savedCursor_.activeCharset;
}

void TerminalEmulator::enterAlternateScreen()
{
    if (altActive_)
        return;
    altReturnState_.x = cx_;
    altReturnState_.y = cy_;
    altReturnState_.wrapPending = wrapPending_;
    altReturnState_.attrs = attrs_;
    altReturnState_.fg = fg_;
    altReturnState_.bg = bg_;
    altReturnState_.originMode = originMode_;
    altReturnState_.autoWrap = autoWrap_;
    altReturnState_.g0 = g0_;
    altReturnState_.g1 = g1_;
    altReturnState_.activeCharset = activeCharset_;

    altActive_ = true;
    activeHyperlinkId_ = 0;
    altLines_.clear();
    altLines_.resize(rows_);
    scrollTop_ = 0;
    scrollBottom_ = rows_ - 1;
    cx_ = 0;
    cy_ = 0;
    wrapPending_ = false;
    ensureLineSize(altLines_);
    markFullDirty();
}

void TerminalEmulator::leaveAlternateScreen()
{
    if (!altActive_)
        return;
    altActive_ = false;
    activeHyperlinkId_ = 0;
    attrs_ = altReturnState_.attrs;
    fg_ = altReturnState_.fg;
    bg_ = altReturnState_.bg;
    originMode_ = altReturnState_.originMode;
    autoWrap_ = altReturnState_.autoWrap;
    g0_ = altReturnState_.g0;
    g1_ = altReturnState_.g1;
    activeCharset_ = altReturnState_.activeCharset;
    cx_ = qBound(0, altReturnState_.x, cols_ - 1);
    cy_ = qBound(0, altReturnState_.y, rows_ - 1);
    wrapPending_ = altReturnState_.wrapPending;
    scrollTop_ = 0;
    scrollBottom_ = rows_ - 1;
    markFullDirty();
}

void TerminalEmulator::setAlternateScreen(bool enable)
{
    if (enable)
        enterAlternateScreen();
    else
        leaveAlternateScreen();
}

void TerminalEmulator::setScrollRegion(int top, int bottom)
{
    top = qBound(1, top, rows_);
    bottom = qBound(1, bottom, rows_);
    if (top >= bottom) {
        scrollTop_ = 0;
        scrollBottom_ = rows_ - 1;
    } else {
        scrollTop_ = top - 1;
        scrollBottom_ = bottom - 1;
    }
    setCursorPosition(0, 0);
}

void TerminalEmulator::setCursorPosition(int col, int row)
{
    const int top = originMode_ ? scrollTop_ : 0;
    const int bottom = originMode_ ? scrollBottom_ : rows_ - 1;
    cx_ = qBound(0, col, cols_ - 1);
    cy_ = top + qBound(0, row, bottom - top);
    wrapPending_ = false;
}

void TerminalEmulator::cursorUp(int n)
{
    wrapPending_ = false;
    int minY = 0;
    if (cy_ >= scrollTop_ && cy_ <= scrollBottom_)
        minY = scrollTop_;
    cy_ -= qMin(n, cy_ - minY);
}

void TerminalEmulator::cursorDown(int n)
{
    wrapPending_ = false;
    int maxY = rows_ - 1;
    if (cy_ >= scrollTop_ && cy_ <= scrollBottom_)
        maxY = scrollBottom_;
    cy_ += qMin(n, maxY - cy_);
}

void TerminalEmulator::cursorForward(int n)
{
    wrapPending_ = false;
    cx_ += qMin(n, cols_ - 1 - cx_);
}

void TerminalEmulator::cursorBackward(int n)
{
    wrapPending_ = false;
    cx_ -= qMin(n, cx_);
}

void TerminalEmulator::setCursorX(int x)
{
    cx_ = qBound(0, x, cols_ - 1);
    wrapPending_ = false;
}

void TerminalEmulator::setCursorY(int y)
{
    cy_ = qBound(0, y, rows_ - 1);
    wrapPending_ = false;
}

void TerminalEmulator::eraseCells(int rowIndex, int from, int toInclusive)
{
    RowList &lines = activeLines();
    if (rowIndex < 0 || rowIndex >= static_cast<int>(lines.size()))
        return;
    if (static_cast<int>(lines.size()) != rows_)
        ensureLineSize(lines);
    Row &row = lines[rowIndex];
    if (row.cells.size() != cols_)
        resizeRow(row, cols_);
    from = qMax(0, from);
    toInclusive = qMin(cols_ - 1, toInclusive);
    if (from > toInclusive)
        return;
    markRowDirty(rowIndex);
    for (int i = from; i <= toInclusive; ++i)
        row.cells[i] = makeBlank();
    sanitizeRow(row);
}

void TerminalEmulator::eraseDisplay(int mode)
{
    switch (mode) {
    case 0:
        eraseCells(cy_, cx_, cols_ - 1);
        for (int y = cy_ + 1; y < rows_; ++y)
            eraseCells(y, 0, cols_ - 1);
        break;
    case 1:
        for (int y = 0; y < cy_; ++y)
            eraseCells(y, 0, cols_ - 1);
        eraseCells(cy_, 0, cx_);
        break;
    case 2:
        for (int y = 0; y < rows_; ++y)
            eraseCells(y, 0, cols_ - 1);
        break;
    case 3:
        historyTrimmed_ += static_cast<int>(history_.size());
        history_.clear();
        markFullDirty();
        break;
    default:
        break;
    }
}

void TerminalEmulator::eraseLine(int mode)
{
    switch (mode) {
    case 0:
        eraseCells(cy_, cx_, cols_ - 1);
        break;
    case 1:
        eraseCells(cy_, 0, cx_);
        break;
    case 2:
        eraseCells(cy_, 0, cols_ - 1);
        break;
    default:
        break;
    }
}

void TerminalEmulator::insertLines(int count)
{
    if (cy_ < scrollTop_ || cy_ > scrollBottom_)
        return;
    count = qBound(0, count, scrollBottom_ - cy_ + 1);
    if (count <= 0)
        return;
    markRowsDirty(cy_, scrollBottom_);
    RowList &lines = activeLines();
    for (int i = 0; i < count; ++i) {
        Row removed = std::move(lines[scrollBottom_]);
        lines.erase(lines.begin() + scrollBottom_);
        resetRow(removed);
        lines.insert(lines.begin() + cy_, std::move(removed));
    }
}

void TerminalEmulator::deleteLines(int count)
{
    if (cy_ < scrollTop_ || cy_ > scrollBottom_)
        return;
    count = qBound(0, count, scrollBottom_ - cy_ + 1);
    if (count <= 0)
        return;
    markRowsDirty(cy_, scrollBottom_);
    RowList &lines = activeLines();
    for (int i = 0; i < count; ++i) {
        Row removed = std::move(lines[cy_]);
        lines.erase(lines.begin() + cy_);
        resetRow(removed);
        lines.insert(lines.begin() + scrollBottom_, std::move(removed));
    }
}

void TerminalEmulator::insertChars(int count)
{
    if (count <= 0)
        return;
    RowList &lines = activeLines();
    if (static_cast<int>(lines.size()) != rows_)
        ensureLineSize(lines);
    Row &row = lines[cy_];
    if (row.cells.size() != cols_)
        resizeRow(row, cols_);
    count = qMin(count, cols_ - cx_);
    if (count <= 0)
        return;
    markRowDirty(cy_);
    for (int i = cols_ - 1; i >= cx_ + count; --i)
        row.cells[i] = row.cells[i - count];
    for (int i = cx_; i < cx_ + count; ++i)
        row.cells[i] = makeBlank();
    sanitizeRow(row);
}

void TerminalEmulator::deleteChars(int count)
{
    if (count <= 0)
        return;
    RowList &lines = activeLines();
    if (static_cast<int>(lines.size()) != rows_)
        ensureLineSize(lines);
    Row &row = lines[cy_];
    if (row.cells.size() != cols_)
        resizeRow(row, cols_);
    count = qMin(count, cols_ - cx_);
    if (count <= 0)
        return;
    markRowDirty(cy_);
    for (int i = cx_; i < cols_ - count; ++i)
        row.cells[i] = row.cells[i + count];
    for (int i = qMax(cx_, cols_ - count); i < cols_; ++i)
        row.cells[i] = makeBlank();
    sanitizeRow(row);
}

void TerminalEmulator::eraseChars(int count)
{
    if (count <= 0)
        return;
    eraseCells(cy_, cx_, cx_ + qMin(count, cols_ - cx_) - 1);
}

void TerminalEmulator::setAnsiMode(int mode, bool enable)
{
    switch (mode) {
    case 4:
        insertMode_ = enable;
        break;
    case 20:
        newlineMode_ = enable;
        break;
    default:
        break;
    }
}

void TerminalEmulator::setDecMode(int mode, bool enable)
{
    switch (mode) {
    case 1:
        appCursorKeys_ = enable;
        break;
    case 6:
        originMode_ = enable;
        setCursorPosition(0, 0);
        break;
    case 7:
        autoWrap_ = enable;
        if (!enable)
            wrapPending_ = false;
        break;
    case 12:
        appCursorBlinkSet_ = true;
        appCursorBlink_ = enable;
        break;
    case 25:
        cursorVisible_ = enable;
        break;
    case 47:
    case 1047:
    case 1049:
        setAlternateScreen(enable);
        break;
    case 1048:
        if (enable)
            saveCursor();
        else
            restoreCursor();
        break;
    case 9:
    case 1000:
        if (enable)
            mouseTrackingMode_ = 1000;
        else if (mouseTrackingMode_ == 1000)
            mouseTrackingMode_ = 0;
        break;
    case 1002:
        if (enable)
            mouseTrackingMode_ = 1002;
        else if (mouseTrackingMode_ == 1002)
            mouseTrackingMode_ = 0;
        break;
    case 1003:
        if (enable)
            mouseTrackingMode_ = 1003;
        else if (mouseTrackingMode_ == 1003)
            mouseTrackingMode_ = 0;
        break;
    case 1004:
        focusEvents_ = enable;
        break;
    case 1006:
        sgrMouse_ = enable;
        break;
    case 2004:
        bracketedPaste_ = enable;
        break;
    case 2026:
        synchronizedOutput_ = enable;
        break;
    case 1034:
    case 1036:
    case 1039:
        // Meta-key hints are accepted silently.
        break;
    default:
        break;
    }
}

void TerminalEmulator::setModeList(bool decPrivate, bool enable, const QString &params)
{
    if (params.isEmpty()) {
        if (!decPrivate)
            setAnsiMode(0, enable);
        return;
    }
    int start = 0;
    const int size = params.size();
    for (int i = 0; i <= size; ++i) {
        if (i != size && params.at(i) != QLatin1Char(';'))
            continue;
        int mode = 0;
        bool anyDigit = false;
        bool valid = true;
        for (int j = start; j < i; ++j) {
            const QChar ch = params.at(j);
            if (ch < QLatin1Char('0') || ch > QLatin1Char('9')) {
                valid = false;
                break;
            }
            anyDigit = true;
            mode = qMin(1000000, mode * 10 + (ch.unicode() - '0'));
        }
        start = i + 1;
        if (!valid || !anyDigit || mode <= 0)
            continue;
        if (decPrivate)
            setDecMode(mode, enable);
        else
            setAnsiMode(mode, enable);
    }
}

void TerminalEmulator::handleCursorStyle(int value)
{
    switch (value) {
    case 1:
        appCursorShapeSet_ = true;
        appCursorShape_ = CursorStyle::Block;
        appCursorBlinkSet_ = true;
        appCursorBlink_ = true;
        break;
    case 2:
        appCursorShapeSet_ = true;
        appCursorShape_ = CursorStyle::Block;
        appCursorBlinkSet_ = true;
        appCursorBlink_ = false;
        break;
    case 3:
        appCursorShapeSet_ = true;
        appCursorShape_ = CursorStyle::Underline;
        appCursorBlinkSet_ = true;
        appCursorBlink_ = true;
        break;
    case 4:
        appCursorShapeSet_ = true;
        appCursorShape_ = CursorStyle::Underline;
        appCursorBlinkSet_ = true;
        appCursorBlink_ = false;
        break;
    case 5:
        appCursorShapeSet_ = true;
        appCursorShape_ = CursorStyle::Bar;
        appCursorBlinkSet_ = true;
        appCursorBlink_ = true;
        break;
    case 6:
        appCursorShapeSet_ = true;
        appCursorShape_ = CursorStyle::Bar;
        appCursorBlinkSet_ = true;
        appCursorBlink_ = false;
        break;
    case 0:
    default:
        appCursorShapeSet_ = false;
        appCursorShape_ = CursorStyle::Block;
        appCursorBlinkSet_ = false;
        appCursorBlink_ = true;
        break;
    }
}

void TerminalEmulator::handleSgr(const QString &params)
{
    auto resetSgr = [this]() {
        attrs_ = CellAttributes();
        fg_ = TermColor();
        bg_ = TermColor();
    };
    if (params.isEmpty()) {
        resetSgr();
        return;
    }

    QStringList tokens = params.split(QLatin1Char(';'));
    for (int i = 0; i < tokens.size(); ++i) {
        const QString token = tokens.at(i);
        if (token.contains(QLatin1Char(':'))) {
            const QStringList sub = token.split(QLatin1Char(':'));
            const int code = sub.value(0).toInt();
            if (code == 4) {
                attrs_.underline = sub.size() > 1 ? (sub.value(1).toInt() != 0) : true;
            } else if (code == 38 || code == 48 || code == 58) {
                const int mode = sub.value(1).toInt();
                if (code == 58)
                    continue;
                TermColor color;
                if (mode == 5 && sub.size() >= 3) {
                    bool ok = false;
                    const int idx = sub.at(2).toInt(&ok);
                    if (ok)
                        color = TermColor::indexed(qBound(0, idx, 255));
                } else if (mode == 2 && sub.size() >= 5) {
                    bool ok = false;
                    const int r = sub.at(sub.size() - 3).toInt(&ok);
                    const int g = sub.at(sub.size() - 2).toInt(&ok);
                    const int b = sub.at(sub.size() - 1).toInt(&ok);
                    if (ok)
                        color = TermColor::rgb(r, g, b);
                }
                if (mode == 5 || mode == 2) {
                    if (code == 38)
                        fg_ = color;
                    else
                        bg_ = color;
                }
            }
            continue;
        }

        if (token.isEmpty()) {
            resetSgr();
            continue;
        }
        bool ok = false;
        const int code = token.toInt(&ok);
        if (!ok)
            continue;

        if (code == 38 || code == 48) {
            const int mode = tokens.value(i + 1).toInt();
            if (mode == 5) {
                const int idx = tokens.value(i + 2).toInt();
                if (code == 38)
                    fg_ = TermColor::indexed(qBound(0, idx, 255));
                else
                    bg_ = TermColor::indexed(qBound(0, idx, 255));
                i += 2;
            } else if (mode == 2) {
                const int r = tokens.value(i + 2).toInt();
                const int g = tokens.value(i + 3).toInt();
                const int b = tokens.value(i + 4).toInt();
                if (code == 38)
                    fg_ = TermColor::rgb(r, g, b);
                else
                    bg_ = TermColor::rgb(r, g, b);
                i += 4;
            } else {
                i += 1;
            }
            continue;
        }
        if (code == 58) {
            // Underline color (skip its arguments).
            if (tokens.value(i + 1).toInt() == 5)
                i += 2;
            else if (tokens.value(i + 1).toInt() == 2)
                i += 4;
            else
                i += 1;
            continue;
        }

        switch (code) {
        case 0:
            resetSgr();
            break;
        case 1: attrs_.bold = true; break;
        case 2: attrs_.dim = true; break;
        case 3: attrs_.italic = true; break;
        case 4: attrs_.underline = true; break;
        case 5:
        case 6: attrs_.blink = true; break;
        case 7: attrs_.reverse = true; break;
        case 8: attrs_.hidden = true; break;
        case 9: attrs_.strikethrough = true; break;
        case 21: attrs_.underline = true; break;
        case 22:
            attrs_.bold = false;
            attrs_.dim = false;
            break;
        case 23: attrs_.italic = false; break;
        case 24: attrs_.underline = false; break;
        case 25: attrs_.blink = false; break;
        case 27: attrs_.reverse = false; break;
        case 28: attrs_.hidden = false; break;
        case 29: attrs_.strikethrough = false; break;
        case 39: fg_ = TermColor(); break;
        case 49: bg_ = TermColor(); break;
        case 59: break;
        default:
            if (code >= 30 && code <= 37)
                fg_ = TermColor::indexed(code - 30);
            else if (code >= 40 && code <= 47)
                bg_ = TermColor::indexed(code - 40);
            else if (code >= 90 && code <= 97)
                fg_ = TermColor::indexed(code - 90 + 8);
            else if (code >= 100 && code <= 107)
                bg_ = TermColor::indexed(code - 100 + 8);
            break;
        }
    }
}

bool TerminalEmulator::handleKittyKeyboardCsi(QChar prefix, int cp)
{
    if (cp != 'u' || !csiIntermediate_.isEmpty())
        return false;
    constexpr int kSupportedFlags = 0x1f;
    constexpr int kMaxStackDepth = 64;
    KeyboardProtocolState &state = altActive_ ? kittyAlt_ : kittyMain_;
    if (prefix == QLatin1Char('>')) {
        const int flags = csiInt(0, 0) & kSupportedFlags;
        if (state.stack.size() >= kMaxStackDepth)
            state.stack.removeFirst();
        state.stack.append(state.flags);
        state.flags = flags;
        return true;
    }
    if (prefix == QLatin1Char('<')) {
        int count = csiArgCount() > 0 ? csiInt(0, 1) : 1;
        if (count <= 0)
            count = 1;
        const int initialSize = state.stack.size();
        count = qMin(count, kMaxStackDepth + 1);
        int restored = initialSize > 0 ? state.stack.constLast() : 0;
        int remaining = count;
        while (remaining-- > 0 && !state.stack.isEmpty())
            restored = state.stack.takeLast();
        if (count > initialSize)
            restored = 0;
        state.flags = restored;
        return true;
    }
    if (prefix == QLatin1Char('=')) {
        const int flags = csiInt(0, 0) & kSupportedFlags;
        const int mode = csiArgCount() > 1 ? csiInt(1, 1) : 1;
        if (mode == 1)
            state.flags = flags;
        else if (mode == 2)
            state.flags |= flags;
        else if (mode == 3)
            state.flags &= ~flags;
        state.flags &= kSupportedFlags;
        return true;
    }
    if (prefix == QLatin1Char('?')) {
        if (csiArgCount() == 0)
            reply(QByteArray("\x1b[?") + QByteArray::number(state.flags) + 'u');
        return true;
    }
    return false;
}

void TerminalEmulator::dispatchCsi(uint cp)
{
    const QChar prefix = csiPrefix_;
    const bool noPrefix = prefix.isNull();
    const bool noIntermediate = csiIntermediate_.isEmpty();
    const int argCount = csiArgCount();

    if (handleKittyKeyboardCsi(prefix, cp))
        return;
    if (cp == 'm' && noPrefix && noIntermediate) {
        handleSgr(csiParams_);
        return;
    }
    if (cp == 'q' && noPrefix && csiIntermediate_ == QLatin1String(" ")) {
        handleCursorStyle(csiInt(0, 0));
        return;
    }
    if (cp == 'h' || cp == 'l') {
        if (csiIntermediate_.isEmpty()) {
            if (noPrefix)
                setModeList(false, cp == 'h', csiParams_);
            else if (prefix == QLatin1Char('?'))
                setModeList(true, cp == 'h', csiParams_);
        }
        return;
    }
    if (cp == 'p' && noPrefix && csiIntermediate_ == QLatin1String("!") && argCount == 0) {
        softReset();
        return;
    }
    if (cp == 'c') {
        if (noIntermediate) {
            if (noPrefix)
                reply(QByteArrayLiteral("\x1b[?62;22c"));
            else if (prefix == QLatin1Char('>'))
                reply(QByteArrayLiteral("\x1b[>0;276;0c"));
        }
        return;
    }
    if (cp == 'n' && noIntermediate) {
        const int ps = csiInt(0, 0);
        if (prefix == QLatin1Char('?')) {
            if (ps == 6)
                replyCursorPosition(true);
        } else if (noPrefix) {
            if (ps == 5)
                reply(QByteArrayLiteral("\x1b[0n"));
            else if (ps == 6)
                replyCursorPosition(false);
        }
        return;
    }
    if (!noPrefix)
        return;

    if (cp == 'r' && noIntermediate) {
        const int top = argCount > 0 ? qMax(1, csiInt(0, 1)) : 1;
        const int bottom = argCount > 1 ? qMax(1, csiInt(1, rows_)) : rows_;
        setScrollRegion(top, bottom);
        return;
    }
    if (cp == 's' && noIntermediate && argCount == 0) {
        saveCursor();
        return;
    }
    if (cp == 'u' && noIntermediate) {
        restoreCursor();
        return;
    }
    if (cp == 't' && noIntermediate) {
        const int ps = csiInt(0, 0);
        if (ps == 18) {
            const QByteArray out = "\x1b[8;" + QByteArray::number(rows_) + ";"
                + QByteArray::number(cols_) + "t";
            reply(out);
        }
        return;
    }

    switch (cp) {
    case 'A':
        cursorUp(csiInt1(0));
        break;
    case 'B':
        cursorDown(csiInt1(0));
        break;
    case 'C':
        cursorForward(csiInt1(0));
        break;
    case 'D':
        cursorBackward(csiInt1(0));
        break;
    case 'E':
        cursorDown(csiInt1(0));
        cx_ = 0;
        break;
    case 'F':
        cursorUp(csiInt1(0));
        cx_ = 0;
        break;
    case 'G':
    case '`':
        setCursorX(csiInt1(0) - 1);
        break;
    case 'a':
        cursorForward(csiInt1(0));
        break;
    case 'H':
    case 'f':
        // CUP is row;column while setCursorPosition takes column;row.
        setCursorPosition(csiInt1(1) - 1, csiInt1(0) - 1);
        break;
    case 'I': {
        const int n = qMin(csiInt1(0), cols_);
        for (int i = 0; i < n; ++i)
            horizontalTab();
        break;
    }
    case 'Z': {
        const int n = qMin(csiInt1(0), cols_);
        wrapPending_ = false;
        for (int k = 0; k < n; ++k) {
            int prev = 0;
            for (int i = cx_ - 1; i >= 0; --i) {
                if (i < tabStops_.size() && tabStops_.at(i)) {
                    prev = i;
                    break;
                }
            }
            cx_ = prev;
        }
        break;
    }
    case 'J':
        eraseDisplay(csiInt(0, 0));
        break;
    case 'K':
        eraseLine(csiInt(0, 0));
        break;
    case 'L':
        insertLines(csiInt1(0));
        break;
    case 'M':
        deleteLines(csiInt1(0));
        break;
    case 'P':
        deleteChars(csiInt1(0));
        break;
    case 'X':
        eraseChars(csiInt1(0));
        break;
    case '@':
        insertChars(csiInt1(0));
        break;
    case 'S':
        scrollUp(csiInt1(0));
        break;
    case 'T':
        scrollDown(csiInt1(0));
        break;
    case 'b':
        if (!lastGlyph_.isEmpty()) {
            // Bound a single REP sequence like CSI I/Z and scroll operations,
            // otherwise a remote application can request ~2^31 writes on the
            // GUI thread with one short escape sequence.
            const int maxRepeat = qBound(1, cols_ * rows_, 65535);
            const int n = qMin(csiInt1(0), maxRepeat);
            const QString glyph = lastGlyph_;
            const int width = lastWidth_;
            const uint cpValue = glyph.at(0).unicode();
            for (int i = 0; i < n; ++i) {
                if (width == 2 || glyph.size() > 1) {
                    writeGlyph(glyph, width, false);
                } else {
                    printGlyph(glyph, cpValue);
                }
            }
        }
        break;
    case 'd':
        setCursorPosition(cx_, csiInt1(0) - 1);
        break;
    case 'e':
        cursorDown(csiInt1(0));
        break;
    case 'g': {
        const int mode = csiInt(0, 0);
        if (mode == 0) {
            if (cx_ >= 0 && cx_ < tabStops_.size())
                tabStops_[cx_] = false;
        } else if (mode == 3) {
            tabStops_.fill(false, cols_);
        }
        break;
    }
    default:
        break;
    }
}

} // namespace zerminal
