#include "core/TerminalEmulator.h"
#include "core/TerminalGlyphCache.h"

#include <QUrl>

namespace zerminal {

void TerminalEmulator::executeControl(QChar ch)
{
    switch (ch.unicode()) {
    case 0x07:
        emit bell();
        break;
    case 0x08:
        backspace();
        break;
    case 0x09:
        horizontalTab();
        break;
    case 0x0a:
    case 0x0b:
    case 0x0c:
        if (newlineMode_)
            cx_ = 0;
        wrapPending_ = false;
        lineFeed();
        break;
    case 0x0d:
        carriageReturn();
        break;
    case 0x0e:
        activeCharset_ = 1;
        break;
    case 0x0f:
        activeCharset_ = 0;
        break;
    default:
        break;
    }
}

void TerminalEmulator::executeC1(uint cp)
{
    switch (cp) {
    case 0x84: // IND
        wrapPending_ = false;
        lineFeed();
        break;
    case 0x85: // NEL
        carriageReturn();
        lineFeed();
        break;
    case 0x8d: // RI
        wrapPending_ = false;
        reverseIndex();
        break;
    case 0x8e:
        activeCharset_ = 1;
        break;
    case 0x8f:
        activeCharset_ = 0;
        break;
    case 0x90: // DCS
    case 0x98: // SOS
    case 0x9e: // PM
    case 0x9f: // APC
        state_ = ParseState::IgnoreString;
        break;
    case 0x9b: // CSI
        csiParams_.clear();
        csiIntermediate_.clear();
        csiPrefix_ = QChar();
        state_ = ParseState::CsiEntry;
        break;
    case 0x9c: // ST
        state_ = ParseState::Ground;
        break;
    case 0x9d: // OSC
        oscPayload_.clear();
        oscOverflow_ = false;
        state_ = ParseState::OscString;
        break;
    default:
        break;
    }
}

void TerminalEmulator::processText(const QString &text)
{
    int i = 0;
    while (i < text.size()) {
        const QChar unit = text.at(i);
        const uint cp = unit.unicode();
        if (state_ == ParseState::Ground && cp >= 0x20 && cp < 0x7f) {
            const int charset = activeCharset_ == 0 ? g0_ : g1_;
            if (charset != CharsetDecSpecial) {
                int end = i + 1;
                while (end < text.size()) {
                    const ushort next = text.at(end).unicode();
                    if (next < 0x20 || next >= 0x7f)
                        break;
                    ++end;
                }
                for (; i < end; ++i)
                    printAscii(text.at(i).unicode());
                continue;
            }
        }
        if (state_ == ParseState::Ground && !unit.isSurrogate()
            && cp >= 0x20 && cp != 0x7f && !(cp >= 0x80 && cp <= 0x9f)) {
            const int charset = activeCharset_ == 0 ? g0_ : g1_;
            if (!(charset == CharsetDecSpecial && cp >= 0x60 && cp <= 0x7e)) {
                const ushort glyphUnit = static_cast<ushort>(cp);
                printGlyph(terminal_glyphs::internCodepointGlyph(cp, &glyphUnit, 1),
                           cp);
                ++i;
                continue;
            }
        }
        QString raw(unit);
        if (unit.isHighSurrogate() && i + 1 < text.size()
            && text.at(i + 1).isLowSurrogate()) {
            const uint combined = QChar::surrogateToUcs4(unit, text.at(i + 1));
            raw = terminal_glyphs::internGlyph(text.mid(i, 2));
            ++i;
            handleCodePoint(combined, raw);
        } else {
            handleCodePoint(cp, raw);
        }
        ++i;
    }
}

void TerminalEmulator::handleCodePoint(uint cp, const QString &raw)
{
    switch (state_) {
    case ParseState::Ground:
        handleGround(cp, raw);
        break;
    case ParseState::Escape:
        handleEscape(cp);
        break;
    case ParseState::EscapeIntermediate:
        handleEscapeIntermediate(cp);
        break;
    case ParseState::Charset:
        handleCharset(cp);
        break;
    case ParseState::CsiEntry:
        handleCsiEntry(cp);
        break;
    case ParseState::CsiParam:
        handleCsiParam(cp);
        break;
    case ParseState::CsiIntermediate:
        handleCsiIntermediate(cp);
        break;
    case ParseState::CsiIgnore:
        handleCsiIgnore(cp);
        break;
    case ParseState::OscString:
        handleOscString(cp, raw);
        break;
    case ParseState::OscEsc:
        handleOscEsc(cp);
        break;
    case ParseState::IgnoreString:
        if (cp == 0x1b) {
            state_ = ParseState::IgnoreStringEsc;
        } else if (cp == 0x9c) {
            state_ = ParseState::Ground;
        }
        break;
    case ParseState::IgnoreStringEsc:
        if (cp == '\\') {
            state_ = ParseState::Ground;
        } else if (cp != 0x1b) {
            state_ = ParseState::IgnoreString;
        }
        break;
    }
}

void TerminalEmulator::handleGround(uint cp, const QString &raw)
{
    if (cp == 0x1b) {
        escIntermediate_.clear();
        state_ = ParseState::Escape;
        return;
    }
    if (cp < 0x20) {
        executeControl(QChar(static_cast<ushort>(cp)));
        return;
    }
    if (cp == 0x7f)
        return;
    if (cp >= 0x80 && cp <= 0x9f) {
        executeC1(cp);
        return;
    }
    printGlyph(raw, cp);
}

void TerminalEmulator::handleEscape(uint cp)
{
    if (cp == 0x1b) {
        escIntermediate_.clear();
        state_ = ParseState::Escape;
        return;
    }
    if (cp < 0x20) {
        executeControl(QChar(static_cast<ushort>(cp)));
        return;
    }
    if (cp == 0x7f)
        return;

    if (cp == '(' || cp == ')' || cp == '*' || cp == '+') {
        charsetSlotChar_ = QChar(static_cast<ushort>(cp));
        state_ = ParseState::Charset;
        return;
    }
    if (cp == '[') {
        csiParams_.clear();
        csiIntermediate_.clear();
        csiPrefix_ = QChar();
        state_ = ParseState::CsiEntry;
        return;
    }
    if (cp == ']') {
        oscPayload_.clear();
        oscOverflow_ = false;
        state_ = ParseState::OscString;
        return;
    }
    if (cp == 'P' || cp == 'X' || cp == '^' || cp == '_') {
        state_ = ParseState::IgnoreString;
        return;
    }
    if (cp >= 0x20 && cp <= 0x2f) {
        escIntermediate_.append(QChar(static_cast<ushort>(cp)));
        state_ = ParseState::EscapeIntermediate;
        return;
    }
    if (cp >= 0x30 && cp <= 0x7e) {
        dispatchEscape(cp);
        state_ = ParseState::Ground;
        return;
    }
    if (cp > 0x7e) {
        // Malformed escape; drop it and return to ground.
        state_ = ParseState::Ground;
    }
}

void TerminalEmulator::handleEscapeIntermediate(uint cp)
{
    if (cp == 0x1b) {
        escIntermediate_.clear();
        state_ = ParseState::Escape;
        return;
    }
    if (cp < 0x20) {
        executeControl(QChar(static_cast<ushort>(cp)));
        return;
    }
    if (cp >= 0x20 && cp <= 0x2f) {
        if (escIntermediate_.size() < 4)
            escIntermediate_.append(QChar(static_cast<ushort>(cp)));
        return;
    }
    if (cp >= 0x30 && cp <= 0x7e) {
        dispatchEscape(cp);
        state_ = ParseState::Ground;
        return;
    }
    if (cp != 0x7f)
        state_ = ParseState::Ground;
}

void TerminalEmulator::handleCharset(uint cp)
{
    if (cp == 0x1b) {
        escIntermediate_.clear();
        state_ = ParseState::Escape;
        return;
    }
    if (cp == '(' || cp == ')') {
        charsetSlotChar_ = QChar(static_cast<ushort>(cp));
        return;
    }
    const int charset = (cp == '0') ? CharsetDecSpecial : CharsetAscii;
    if (charsetSlotChar_ == QLatin1Char('('))
        g0_ = charset;
    else if (charsetSlotChar_ == QLatin1Char(')'))
        g1_ = charset;
    state_ = ParseState::Ground;
}

void TerminalEmulator::handleCsiEntry(uint cp)
{
    if (cp == 0x1b) {
        escIntermediate_.clear();
        state_ = ParseState::Escape;
        return;
    }
    if (cp < 0x20) {
        executeControl(QChar(static_cast<ushort>(cp)));
        return;
    }
    if (cp == 0x7f)
        return;
    if (cp >= 0x3c && cp <= 0x3f) {
        csiPrefix_ = QChar(static_cast<ushort>(cp));
        state_ = ParseState::CsiParam;
        return;
    }
    if ((cp >= '0' && cp <= '9') || cp == ';' || cp == ':') {
        csiParams_.append(QChar(static_cast<ushort>(cp)));
        state_ = ParseState::CsiParam;
        return;
    }
    if (cp >= 0x20 && cp <= 0x2f) {
        csiIntermediate_.append(QChar(static_cast<ushort>(cp)));
        state_ = ParseState::CsiIntermediate;
        return;
    }
    if (cp >= 0x40 && cp <= 0x7e) {
        dispatchCsi(cp);
        state_ = ParseState::Ground;
        return;
    }
    // Non-ASCII inside CSI is invalid.
    if (cp > 0x7e)
        state_ = ParseState::CsiIgnore;
}

void TerminalEmulator::handleCsiParam(uint cp)
{
    if (cp == 0x1b) {
        escIntermediate_.clear();
        state_ = ParseState::Escape;
        return;
    }
    if (cp < 0x20) {
        executeControl(QChar(static_cast<ushort>(cp)));
        return;
    }
    if (cp == 0x7f)
        return;
    if ((cp >= '0' && cp <= '9') || cp == ';' || cp == ':') {
        if (csiParams_.size() < 1024)
            csiParams_.append(QChar(static_cast<ushort>(cp)));
        else
            state_ = ParseState::CsiIgnore;
        return;
    }
    if (cp >= 0x3c && cp <= 0x3f) {
        state_ = ParseState::CsiIgnore;
        return;
    }
    if (cp >= 0x20 && cp <= 0x2f) {
        csiIntermediate_.append(QChar(static_cast<ushort>(cp)));
        state_ = ParseState::CsiIntermediate;
        return;
    }
    if (cp >= 0x40 && cp <= 0x7e) {
        dispatchCsi(cp);
        state_ = ParseState::Ground;
        return;
    }
    if (cp > 0x7e)
        state_ = ParseState::CsiIgnore;
}

void TerminalEmulator::handleCsiIntermediate(uint cp)
{
    if (cp == 0x1b) {
        escIntermediate_.clear();
        state_ = ParseState::Escape;
        return;
    }
    if (cp < 0x20) {
        executeControl(QChar(static_cast<ushort>(cp)));
        return;
    }
    if (cp == 0x7f)
        return;
    if (cp >= 0x20 && cp <= 0x2f) {
        if (csiIntermediate_.size() < 16)
            csiIntermediate_.append(QChar(static_cast<ushort>(cp)));
        else
            state_ = ParseState::CsiIgnore;
        return;
    }
    if (cp >= 0x30 && cp <= 0x3f) {
        state_ = ParseState::CsiIgnore;
        return;
    }
    if (cp >= 0x40 && cp <= 0x7e) {
        dispatchCsi(cp);
        state_ = ParseState::Ground;
        return;
    }
    if (cp > 0x7e)
        state_ = ParseState::CsiIgnore;
}

void TerminalEmulator::handleCsiIgnore(uint cp)
{
    if (cp == 0x1b) {
        escIntermediate_.clear();
        state_ = ParseState::Escape;
        return;
    }
    if (cp < 0x20) {
        executeControl(QChar(static_cast<ushort>(cp)));
        return;
    }
    if (cp >= 0x40 && cp <= 0x7e)
        state_ = ParseState::Ground;
}

void TerminalEmulator::handleOscString(uint cp, const QString &raw)
{
    if (cp == 0x07) {
        dispatchOsc();
        state_ = ParseState::Ground;
        return;
    }
    if (cp == 0x1b) {
        state_ = ParseState::OscEsc;
        return;
    }
    if (cp == 0x9c) {
        dispatchOsc();
        state_ = ParseState::Ground;
        return;
    }
    if (cp < 0x20 || cp == 0x7f || (cp >= 0x80 && cp <= 0x9f))
        return;
    if (oscPayload_.size() < 4096)
        oscPayload_.append(raw);
    else
        oscOverflow_ = true;
}

void TerminalEmulator::handleOscEsc(uint cp)
{
    if (cp == '\\') {
        dispatchOsc();
        state_ = ParseState::Ground;
        return;
    }
    // Cancel the unfinished OSC and let the new escape sequence start.
    oscPayload_.clear();
    oscOverflow_ = false;
    escIntermediate_.clear();
    if (cp == 0x1b) {
        state_ = ParseState::Escape;
    } else {
        state_ = ParseState::Escape;
        handleEscape(cp);
    }
}

void TerminalEmulator::dispatchOsc()
{
    if (oscOverflow_ || oscPayload_.isEmpty())
        return;
    const int sep = oscPayload_.indexOf(QLatin1Char(';'));
    const QString number = sep >= 0 ? oscPayload_.left(sep) : oscPayload_;
    const QString payload = sep >= 0 ? oscPayload_.mid(sep + 1) : QString();
    bool ok = false;
    const int code = number.toInt(&ok);
    if (!ok)
        return;
    if (code == 0 || code == 2)
        setTitle(payload);
    else if (code == 7) {
        QString directory;
        if (payload.startsWith(QLatin1String("file://"))) {
            // OSC 7: file://<host>/<path>. The host part is informational;
            // terminal integrations commonly emit file://localhost/path.
            const QString rest = payload.mid(7);
            const int slash = rest.indexOf(QLatin1Char('/'));
            if (slash >= 0) {
                const QString path = rest.mid(slash);
                directory = QUrl::fromPercentEncoding(path.toUtf8());
            }
        } else if (payload.startsWith(QLatin1Char('/'))) {
            directory = payload;
        }
        if (!directory.isEmpty())
            setCurrentDirectory(directory);
    } else if (code == 1337) {
        // Tabby/iTerm2-style shell integration reports the shell's working
        // directory as OSC 1337;CurrentDir=<path>.
        static const QString prefix = QStringLiteral("CurrentDir=");
        if (payload.startsWith(prefix)) {
            const QString directory = payload.mid(prefix.size()).trimmed();
            if (!directory.isEmpty())
                setCurrentDirectory(directory);
        }
    }
}

void TerminalEmulator::setTitle(const QString &title)
{
    QString cleaned;
    cleaned.reserve(qMin(title.size(),
                         static_cast<decltype(title.size())>(512)));
    for (const QChar ch : title) {
        if (ch.unicode() >= 0x20 && ch.unicode() != 0x7f)
            cleaned.append(ch);
        if (cleaned.size() >= 512)
            break;
    }
    if (cleaned == title_)
        return;
    title_ = cleaned;
    emit titleChanged(title_);
}

void TerminalEmulator::setCurrentDirectory(const QString &directory)
{
    if (directory == cwd_)
        return;
    cwd_ = directory;
    emit currentDirectoryChanged(cwd_);
}

void TerminalEmulator::dispatchEscape(uint cp)
{
    if (!escIntermediate_.isEmpty()) {
        if (escIntermediate_ == QLatin1String("#") && cp == '8') {
            // DECALN: fill the screen with 'E'.
            RowList &lines = activeLines();
            ensureLineSize(lines);
            markFullDirty();
            for (Row &row : lines) {
                row.wrapped = false;
                for (CompactCell &cell : row.cells) {
                    cell.setRawCodepoint('E');
                    cell.setForeground(fg_);
                    cell.setBackground(bg_);
                    cell.setAttributes(attrs_);
                    cell.setWidth(1);
                }
            }
            cx_ = 0;
            cy_ = 0;
            wrapPending_ = false;
            scrollTop_ = 0;
            scrollBottom_ = rows_ - 1;
        }
        // ESC % G / ESC % @ (UTF-8 selection) and similar sequences are accepted silently.
        escIntermediate_.clear();
        return;
    }

    switch (cp) {
    case '7':
        saveCursor();
        break;
    case '8':
        restoreCursor();
        break;
    case 'D':
        wrapPending_ = false;
        lineFeed();
        break;
    case 'E':
        carriageReturn();
        lineFeed();
        break;
    case 'H':
        if (cx_ >= 0 && cx_ < tabStops_.size())
            tabStops_[cx_] = true;
        break;
    case 'M':
        wrapPending_ = false;
        reverseIndex();
        break;
    case '=':
        appKeypad_ = true;
        break;
    case '>':
        appKeypad_ = false;
        break;
    case 'Z':
        reply(QByteArrayLiteral("\x1b[?62;22c"));
        break;
    case 'c':
        resetState(true);
        setTitle(QString());
        setCurrentDirectory(QString());
        break;
    default:
        break;
    }
}

int TerminalEmulator::csiArgCount() const
{
    if (csiParams_.isEmpty())
        return 0;
    int count = 1;
    for (const QChar ch : csiParams_) {
        if (ch == QLatin1Char(';'))
            ++count;
    }
    return count;
}

bool TerminalEmulator::csiPlainRange(int index, int *begin, int *end) const
{
    if (index < 0 || csiParams_.isEmpty())
        return false;
    int current = 0;
    int start = 0;
    const int size = csiParams_.size();
    for (int i = 0; i <= size; ++i) {
        if (i != size && csiParams_.at(i) != QLatin1Char(';'))
            continue;
        if (current == index) {
            int stop = i;
            for (int j = start; j < i; ++j) {
                if (csiParams_.at(j) == QLatin1Char(':')) {
                    stop = j;
                    break;
                }
            }
            if (begin)
                *begin = start;
            if (end)
                *end = stop;
            return true;
        }
        ++current;
        start = i + 1;
    }
    return false;
}

int TerminalEmulator::csiInt(int index, int fallback) const
{
    int begin = 0;
    int end = 0;
    if (!csiPlainRange(index, &begin, &end) || begin >= end)
        return fallback;
    int value = 0;
    for (int i = begin; i < end; ++i) {
        const QChar ch = csiParams_.at(i);
        if (ch < QLatin1Char('0') || ch > QLatin1Char('9'))
            return fallback;
        value = qMin(1000000, value * 10 + (ch.unicode() - '0'));
    }
    return value;
}

int TerminalEmulator::csiInt1(int index) const
{
    const int value = csiInt(index, 1);
    return value > 0 ? value : 1;
}

void TerminalEmulator::reply(const QByteArray &bytes)
{
    emit replyGenerated(bytes);
}

void TerminalEmulator::replyCursorPosition(bool decPrivate)
{
    const int row = cy_ - (originMode_ ? scrollTop_ : 0) + 1;
    const int col = cx_ + 1;
    QByteArray out = "\x1b[";
    if (decPrivate)
        out.append('?');
    out.append(QByteArray::number(row));
    out.append(';');
    out.append(QByteArray::number(col));
    out.append('R');
    reply(out);
}

} // namespace zerminal
