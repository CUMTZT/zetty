#include "core/TerminalEmulator.h"
#include "core/TerminalGlyphCache.h"
#include "core/TerminalLink.h"

#include <QSet>
#include <QUrl>

namespace zerminal {

namespace {

constexpr int kMaxOscPayloadChars = 128 * 1024;
constexpr int kMaxOscTitleChars = 4096;
constexpr int kMaxOscDirectoryChars = 4096;
constexpr int kMaxHyperlinkParamsChars = 1024;
constexpr int kMaxHyperlinkIdChars = 256;
constexpr int kMaxHyperlinkUriChars = 2048;
constexpr int kMaxHyperlinkEntries = 4096;

QString parseHyperlinkIdParam(const QString &params)
{
    if (params.isEmpty() || params.size() > kMaxHyperlinkParamsChars)
        return QString();
    int start = 0;
    while (start <= params.size()) {
        int end = params.indexOf(QLatin1Char(':'), start);
        if (end < 0)
            end = params.size();
        const QString token = params.mid(start, end - start);
        const int equals = token.indexOf(QLatin1Char('='));
        if (equals > 0 && token.left(equals) == QLatin1String("id")) {
            const QString value = token.mid(equals + 1);
            if (value.size() > kMaxHyperlinkIdChars)
                return QString();
            for (const QChar ch : value) {
                if (ch.unicode() < 0x20 || ch.unicode() == 0x7f)
                    return QString();
            }
            return value;
        }
        if (end >= params.size())
            break;
        start = end + 1;
    }
    return QString();
}

} // namespace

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
    if (oscPayload_.size() < kMaxOscPayloadChars)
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
    if (code == 0 || code == 2) {
        if (payload.size() <= kMaxOscTitleChars)
            setTitle(payload);
    } else if (code == 7) {
        if (payload.size() > kMaxOscDirectoryChars)
            return;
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
        if (payload.size() > kMaxOscDirectoryChars)
            return;
        // Tabby/iTerm2-style shell integration reports the shell's working
        // directory as OSC 1337;CurrentDir=<path>.
        static const QString prefix = QStringLiteral("CurrentDir=");
        if (payload.startsWith(prefix)) {
            const QString directory = payload.mid(prefix.size()).trimmed();
            if (!directory.isEmpty())
                setCurrentDirectory(directory);
        }
    } else if (code == 8) {
        const int paramsEnd = payload.indexOf(QLatin1Char(';'));
        if (paramsEnd < 0) {
            activeHyperlinkId_ = 0;
            return;
        }
        const QString params = payload.left(paramsEnd);
        const QString uri = payload.mid(paramsEnd + 1).trimmed();
        if (params.size() > kMaxHyperlinkParamsChars
            || uri.size() > kMaxHyperlinkUriChars || uri.isEmpty()) {
            activeHyperlinkId_ = 0;
            return;
        }
        const QString linkId = parseHyperlinkIdParam(params);
        // Allow pruning to reclaim the previous active entry when nothing on
        // screen or in scrollback references it.
        activeHyperlinkId_ = 0;
        activeHyperlinkId_ = internHyperlinkUri(uri, linkId);
    } else if (code == 52) {
        const int selectionEnd = payload.indexOf(QLatin1Char(';'));
        const QString selection = (selectionEnd >= 0 ? payload.left(selectionEnd)
                                                     : QString())
                                      .trimmed();
        const QString encodedText =
            selectionEnd >= 0 ? payload.mid(selectionEnd + 1) : QString();
        // Only clipboard-like selection names are accepted; reject unknown
        // selectors and never answer clipboard read queries.
        if (selection.size() > 16)
            return;
        for (const QChar ch : selection) {
            const bool allowed = ch == QLatin1Char('c') || ch == QLatin1Char('p')
                || ch == QLatin1Char('s')
                || (ch >= QLatin1Char('0') && ch <= QLatin1Char('7'));
            if (!allowed)
                return;
        }
        if (encodedText == QLatin1String("?") || encodedText.contains(QLatin1Char('?')))
            return;
        constexpr int kMaxOsc52EncodedBytes = 96 * 1024;
        constexpr int kMaxOsc52DecodedBytes = 64 * 1024;
        if (encodedText.size() > kMaxOsc52EncodedBytes)
            return;
        const int paddingStart = encodedText.indexOf(QLatin1Char('='));
        const QString body = paddingStart >= 0 ? encodedText.left(paddingStart)
                                               : encodedText;
        const int padding = paddingStart >= 0
            ? encodedText.size() - paddingStart
            : 0;
        if (padding > 2)
            return;
        for (int i = paddingStart >= 0 ? paddingStart : encodedText.size();
             i < encodedText.size(); ++i) {
            if (encodedText.at(i) != QLatin1Char('='))
                return;
        }
        for (const QChar ch : body) {
            const bool alphaNum = (ch >= QLatin1Char('A') && ch <= QLatin1Char('Z'))
                || (ch >= QLatin1Char('a') && ch <= QLatin1Char('z'))
                || (ch >= QLatin1Char('0') && ch <= QLatin1Char('9'))
                || ch == QLatin1Char('+') || ch == QLatin1Char('/');
            if (!alphaNum)
                return;
        }
        const int remainder = body.size() % 4;
        if (remainder == 1)
            return;
        if (padding > 0 && (remainder == 0 || 4 - remainder != padding))
            return;
        QByteArray encoded = body.toLatin1();
        if (remainder > 0 && padding == 0)
            encoded.append(QByteArray(4 - remainder, '='));
        else if (padding > 0)
            encoded.append(QByteArray(padding, '='));
        const QByteArray decoded = QByteArray::fromBase64(encoded);
        if (decoded.size() > kMaxOsc52DecodedBytes)
            return;
        emit clipboardWriteRequested(QString::fromUtf8(decoded));
    }
}

quint32 TerminalEmulator::internHyperlinkUri(const QString &uri,
                                              const QString &linkId)
{
    const QString trimmed = uri.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > kMaxHyperlinkUriChars)
        return 0;
    for (const QChar ch : trimmed) {
        if (ch.unicode() < 0x20 || ch.unicode() == 0x7f)
            return 0;
    }
    const QUrl url(trimmed, QUrl::TolerantMode);
    if (!isAllowedTerminalLinkScheme(url))
        return 0;
    if (linkId.size() > kMaxHyperlinkIdChars)
        return 0;
    for (const QChar ch : linkId) {
        if (ch.unicode() < 0x20 || ch.unicode() == 0x7f)
            return 0;
    }

    const QString key = linkId + QChar(0x1f) + trimmed;
    const auto existing = hyperlinkIds_.constFind(key);
    if (existing != hyperlinkIds_.constEnd()) {
        const quint32 existingId = existing.value();
        if (existingId > 0
            && existingId <= static_cast<quint32>(hyperlinks_.size())
            && hyperlinks_.at(static_cast<int>(existingId - 1)).uri == trimmed) {
            hyperlinks_[static_cast<int>(existingId - 1)].lastUsed =
                ++hyperlinkClock_;
            return existingId;
        }
        hyperlinkIds_.remove(key);
    }

    if (hyperlinks_.size() >= kMaxHyperlinkEntries)
        pruneHyperlinks(true);
    int slot = -1;
    for (int i = 0; i < hyperlinks_.size(); ++i) {
        if (hyperlinks_.at(i).uri.isEmpty()) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        if (hyperlinks_.size() >= kMaxHyperlinkEntries)
            return 0;
        slot = hyperlinks_.size();
        hyperlinks_.append(HyperlinkEntry());
    }
    const quint32 id = static_cast<quint32>(slot + 1);
    HyperlinkEntry &entry = hyperlinks_[slot];
    entry.key = key;
    entry.uri = trimmed;
    entry.lastUsed = ++hyperlinkClock_;
    hyperlinkIds_.insert(key, id);
    return id;
}

void TerminalEmulator::pruneHyperlinks(bool ensureCapacity)
{
    QSet<quint32> used;
    const auto scan = [&used](const RowList &lines) {
        for (const Row &row : lines) {
            for (const CompactCell &cell : row.cells) {
                const quint32 id = cell.hyperlinkId();
                if (id != 0)
                    used.insert(id);
            }
        }
    };
    scan(primaryLines_);
    scan(altLines_);
    scan(history_);
    if (activeHyperlinkId_ != 0)
        used.insert(activeHyperlinkId_);

    QHash<QString, quint32> rebuilt;
    for (int i = 0; i < hyperlinks_.size(); ++i) {
        HyperlinkEntry &entry = hyperlinks_[i];
        if (entry.uri.isEmpty())
            continue;
        const quint32 id = static_cast<quint32>(i + 1);
        if (!used.contains(id)) {
            entry = HyperlinkEntry();
            continue;
        }
        if (!entry.key.isEmpty())
            rebuilt.insert(entry.key, id);
    }
    hyperlinkIds_ = rebuilt;
    while (!hyperlinks_.isEmpty() && hyperlinks_.last().uri.isEmpty())
        hyperlinks_.removeLast();

    bool hasFreeSlot = false;
    for (const HyperlinkEntry &entry : hyperlinks_) {
        if (entry.uri.isEmpty()) {
            hasFreeSlot = true;
            break;
        }
    }
    if (ensureCapacity && !hasFreeSlot
        && hyperlinks_.size() >= kMaxHyperlinkEntries) {
        int victim = -1;
        quint64 oldest = 0;
        for (int i = 0; i < hyperlinks_.size(); ++i) {
            const HyperlinkEntry &entry = hyperlinks_.at(i);
            if (entry.uri.isEmpty())
                continue;
            if (victim < 0 || entry.lastUsed < oldest) {
                victim = i;
                oldest = entry.lastUsed;
            }
        }
        if (victim >= 0) {
            const quint32 victimId = static_cast<quint32>(victim + 1);
            const QString victimKey = hyperlinks_.at(victim).key;
            scrubHyperlinkId(victimId);
            if (activeHyperlinkId_ == victimId)
                activeHyperlinkId_ = 0;
            if (!victimKey.isEmpty())
                hyperlinkIds_.remove(victimKey);
            hyperlinks_[victim] = HyperlinkEntry();
            while (!hyperlinks_.isEmpty() && hyperlinks_.last().uri.isEmpty())
                hyperlinks_.removeLast();
        }
    }
}

void TerminalEmulator::scrubHyperlinkId(quint32 id)
{
    bool changed = false;
    const auto scrub = [&](RowList &lines) {
        for (Row &row : lines) {
            for (CompactCell &cell : row.cells) {
                if (cell.hyperlinkId() == id) {
                    cell.clearHyperlink();
                    changed = true;
                }
            }
        }
    };
    scrub(primaryLines_);
    scrub(altLines_);
    scrub(history_);
    if (changed)
        markFullDirty();
}

QString TerminalEmulator::hyperlinkUri(quint32 id) const
{
    if (id == 0 || id > static_cast<quint32>(hyperlinks_.size()))
        return QString();
    return hyperlinks_.at(static_cast<int>(id - 1)).uri;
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
                    cell.setHyperlinkId(0);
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
