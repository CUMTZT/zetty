#include "core/TerminalEmulator.h"

#include <QUrl>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace zerminal {

namespace {

struct Range {
    uint first;
    uint last;
};

bool inRanges(uint cp, const Range *ranges, size_t count)
{
    size_t low = 0;
    size_t high = count;
    while (low < high) {
        const size_t mid = low + (high - low) / 2;
        if (cp < ranges[mid].first)
            high = mid;
        else if (cp > ranges[mid].last)
            low = mid + 1;
        else
            return true;
    }
    return false;
}

const Range kWideRanges[] = {
    {0x1100, 0x115F}, {0x231A, 0x231B}, {0x2329, 0x232A}, {0x23E9, 0x23EC},
    {0x23F0, 0x23F0}, {0x23F3, 0x23F3}, {0x25FD, 0x25FE}, {0x2614, 0x2615},
    {0x2648, 0x2653}, {0x267F, 0x267F}, {0x2693, 0x2693}, {0x26A1, 0x26A1},
    {0x26AA, 0x26AB}, {0x26BD, 0x26BE}, {0x26C4, 0x26C5}, {0x26CE, 0x26CE},
    {0x26D4, 0x26D4}, {0x26EA, 0x26EA}, {0x26F2, 0x26F3}, {0x26F5, 0x26F5},
    {0x26FA, 0x26FA}, {0x26FD, 0x26FD}, {0x2705, 0x2705}, {0x270A, 0x270B},
    {0x2728, 0x2728}, {0x274C, 0x274C}, {0x274E, 0x274E}, {0x2753, 0x2755},
    {0x2757, 0x2757}, {0x2795, 0x2797}, {0x27B0, 0x27B0}, {0x27BF, 0x27BF},
    {0x2B1B, 0x2B1C}, {0x2B50, 0x2B50}, {0x2B55, 0x2B55}, {0x2E80, 0x303E},
    {0x3041, 0x33FF}, {0x3400, 0x4DBF}, {0x4E00, 0x9FFF}, {0xA000, 0xA4CF},
    {0xA960, 0xA97F}, {0xAC00, 0xD7A3}, {0xF900, 0xFAFF}, {0xFE10, 0xFE19},
    {0xFE30, 0xFE6F}, {0xFF00, 0xFF60}, {0xFFE0, 0xFFE6}, {0x16FE0, 0x16FE4},
    {0x17000, 0x187F7}, {0x18800, 0x18CD5}, {0x1B000, 0x1B2FB},
    {0x1F004, 0x1F004}, {0x1F0CF, 0x1F0CF}, {0x1F18E, 0x1F18E},
    {0x1F191, 0x1F19A}, {0x1F200, 0x1F251}, {0x1F300, 0x1F64F},
    {0x1F680, 0x1F6FF}, {0x1F7E0, 0x1F7EB}, {0x1F900, 0x1F9FF},
    {0x1FA70, 0x1FAFF}, {0x20000, 0x3FFFD},
};

const Range kZeroWidthRanges[] = {
    {0x1160, 0x11FF},   // Hangul Jamo medial vowels and final consonants
    {0x180B, 0x180E},
    {0x200B, 0x200F},
    {0x202A, 0x202E},
    {0x2060, 0x2064},
    {0x2066, 0x206F},
    {0xFE00, 0xFE0F},   // variation selectors
    {0xFEFF, 0xFEFF},
    {0xE0000, 0xE0FFF}, // tags, variation selectors supplement
};

QString decSpecialGlyph(uint cp)
{
    static const char16_t table[] = {
        0x25C6, 0x2592, 0x2409, 0x240C, 0x240D, 0x240A, 0x00B0, 0x00B1,
        0x2424, 0x240B, 0x2518, 0x2510, 0x250C, 0x2514, 0x253C, 0x23BA,
        0x23BB, 0x2500, 0x23BC, 0x23BD, 0x251C, 0x2524, 0x2534, 0x252C,
        0x2502, 0x2264, 0x2265, 0x03C0, 0x2260, 0x00A3, 0x00B7,
    };
    if (cp < 0x60 || cp > 0x7e)
        return QString();
    return QString(QChar(static_cast<ushort>(table[cp - 0x60])));
}

const std::array<QString, 256> &latin1Glyphs()
{
    static const std::array<QString, 256> glyphs = [] {
        std::array<QString, 256> table;
        for (int i = 0x20; i < 0x7f; ++i)
            table[static_cast<size_t>(i)] = QString(QChar(i));
        for (int i = 0xa0; i < 0x100; ++i)
            table[static_cast<size_t>(i)] = QString(QChar(i));
        return table;
    }();
    return glyphs;
}

struct GlyphCacheEntry {
    uint codepoint = 0xffffffffu;
    QString glyph;
};

std::array<GlyphCacheEntry, 512> &glyphCache()
{
    thread_local std::array<GlyphCacheEntry, 512> cache;
    return cache;
}

QString internCodepointGlyph(uint cp, const ushort *units, int unitCount)
{
    if ((cp >= 0x20 && cp < 0x7f) || (cp >= 0xa0 && cp < 0x100))
        return latin1Glyphs()[cp];
    std::array<GlyphCacheEntry, 512> &cache = glyphCache();
    GlyphCacheEntry &entry = cache[static_cast<size_t>(cp % cache.size())];
    if (entry.codepoint != cp) {
        entry.codepoint = cp;
        entry.glyph = QString::fromUtf16(units, unitCount);
    }
    return entry.glyph;
}

QString internGlyph(const QString &glyph)
{
    if (glyph.isEmpty())
        return QString();
    if (glyph.size() == 1) {
        const ushort unit = glyph.at(0).unicode();
        return internCodepointGlyph(unit, &unit, 1);
    }
    if (glyph.size() == 2 && glyph.at(0).isHighSurrogate()
        && glyph.at(1).isLowSurrogate()) {
        const ushort units[2] = {
            glyph.at(0).unicode(), glyph.at(1).unicode(),
        };
        const uint cp = QChar::surrogateToUcs4(glyph.at(0), glyph.at(1));
        return internCodepointGlyph(cp, units, 2);
    }
    return glyph;
}

} // namespace

int TerminalEmulator::codepointWidth(uint cp)
{
    if (cp == 0)
        return 0;
    if (cp < 0x20 || (cp >= 0x7f && cp < 0xa0))
        return 0;
    if (cp < 0x7f)
        return 1;
    if (inRanges(cp, kZeroWidthRanges, sizeof(kZeroWidthRanges) / sizeof(kZeroWidthRanges[0])))
        return 0;
    if (cp > 0x7f) {
        const QChar::Category category = QChar::category(cp);
        if (category == QChar::Mark_NonSpacing || category == QChar::Mark_Enclosing
            || category == QChar::Mark_SpacingCombining) {
            return 0;
        }
    }
    if (inRanges(cp, kWideRanges, sizeof(kWideRanges) / sizeof(kWideRanges[0])))
        return 2;
    return 1;
}

Cell TerminalEmulator::blankCell()
{
    Cell cell;
    cell.glyph = QStringLiteral(" ");
    cell.width = 1;
    return cell;
}

TerminalEmulator::TerminalEmulator(QObject *parent)
    : QObject(parent)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    decoder_ = std::make_unique<QStringDecoder>(QStringDecoder::Utf8);
#else
    utf8Codec_ = QTextCodec::codecForName("UTF-8");
    decoder_.reset(utf8Codec_->makeDecoder());
#endif
    resetState(true);
}

TerminalEmulator::~TerminalEmulator() = default;

void TerminalEmulator::resetState(bool clearHistory)
{
    altActive_ = false;
    scrollTop_ = 0;
    scrollBottom_ = rows_ - 1;
    cx_ = 0;
    cy_ = 0;
    wrapPending_ = false;
    autoWrap_ = true;
    originMode_ = false;
    insertMode_ = false;
    newlineMode_ = false;
    synchronizedOutput_ = false;
    cursorVisible_ = true;
    appCursorKeys_ = false;
    appKeypad_ = false;
    bracketedPaste_ = false;
    focusEvents_ = false;
    mouseTrackingMode_ = 0;
    sgrMouse_ = false;
    appCursorShapeSet_ = false;
    appCursorShape_ = CursorStyle::Block;
    appCursorBlinkSet_ = false;
    appCursorBlink_ = true;
    attrs_ = CellAttributes();
    fg_ = TermColor();
    bg_ = TermColor();
    g0_ = CharsetAscii;
    g1_ = CharsetAscii;
    activeCharset_ = 0;
    charsetSlot_ = 0;
    savedCursor_ = SavedState();
    altReturnState_ = SavedState();
    lastGlyph_.clear();
    lastWidth_ = 0;

    tabStops_.fill(false, cols_);
    for (int i = 0; i < cols_; i += tabWidth_)
        tabStops_[i] = true;

    primaryLines_.clear();
    altLines_.clear();
    primaryLines_.resize(rows_);
    altLines_.resize(rows_);
    ensureLineSize(primaryLines_);
    ensureLineSize(altLines_);
    if (clearHistory) {
        historyTrimmed_ += static_cast<int>(history_.size());
        history_.clear();
        ++contentReset_;
    }

    state_ = ParseState::Ground;
    csiParams_.clear();
    csiIntermediate_.clear();
    csiPrefix_ = QChar();
    escIntermediate_.clear();
    oscPayload_.clear();
    oscOverflow_ = false;
    markFullDirty();
}

TerminalEmulator::ContentDelta TerminalEmulator::takeContentDelta()
{
    ContentDelta delta;
    delta.full = dirtyFull_;
    delta.firstRow = dirtyFirstRow_;
    delta.lastRow = dirtyLastRow_;
    dirtyFull_ = false;
    dirtyFirstRow_ = -1;
    dirtyLastRow_ = -1;
    return delta;
}

void TerminalEmulator::markRowDirty(int row)
{
    if (dirtyFull_ || row < 0 || row >= rows_)
        return;
    if (dirtyFirstRow_ < 0) {
        dirtyFirstRow_ = row;
        dirtyLastRow_ = row;
        return;
    }
    if (row < dirtyFirstRow_)
        dirtyFirstRow_ = row;
    if (row > dirtyLastRow_)
        dirtyLastRow_ = row;
}

void TerminalEmulator::markRowsDirty(int firstRow, int lastRow)
{
    if (dirtyFull_)
        return;
    firstRow = qMax(0, firstRow);
    lastRow = qMin(rows_ - 1, lastRow);
    if (firstRow > lastRow)
        return;
    if (dirtyFirstRow_ < 0) {
        dirtyFirstRow_ = firstRow;
        dirtyLastRow_ = lastRow;
        return;
    }
    dirtyFirstRow_ = qMin(dirtyFirstRow_, firstRow);
    dirtyLastRow_ = qMax(dirtyLastRow_, lastRow);
}

void TerminalEmulator::markFullDirty()
{
    dirtyFull_ = true;
    dirtyFirstRow_ = -1;
    dirtyLastRow_ = -1;
}

void TerminalEmulator::reset()
{
    resetState(true);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    decoder_ = std::make_unique<QStringDecoder>(QStringDecoder::Utf8);
#else
    decoder_.reset(utf8Codec_->makeDecoder());
#endif
    setTitle(QString());
    setCurrentDirectory(QString());
    emit contentChanged();
}

void TerminalEmulator::softReset()
{
    insertMode_ = false;
    originMode_ = false;
    autoWrap_ = true;
    newlineMode_ = false;
    synchronizedOutput_ = false;
    cursorVisible_ = true;
    appCursorKeys_ = false;
    appKeypad_ = false;
    bracketedPaste_ = false;
    focusEvents_ = false;
    mouseTrackingMode_ = 0;
    sgrMouse_ = false;
    appCursorShapeSet_ = false;
    appCursorShape_ = CursorStyle::Block;
    appCursorBlinkSet_ = false;
    appCursorBlink_ = true;
    attrs_ = CellAttributes();
    fg_ = TermColor();
    bg_ = TermColor();
    g0_ = CharsetAscii;
    g1_ = CharsetAscii;
    activeCharset_ = 0;
    savedCursor_ = SavedState();
    scrollTop_ = 0;
    scrollBottom_ = rows_ - 1;
    cx_ = 0;
    cy_ = 0;
    wrapPending_ = false;
    tabStops_.fill(false, cols_);
    for (int i = 0; i < cols_; i += tabWidth_)
        tabStops_[i] = true;
    wrapPending_ = false;
    emit contentChanged();
}

void TerminalEmulator::clearAll()
{
    resetState(true);
    emit contentChanged();
}

void TerminalEmulator::clearScrollback()
{
    historyTrimmed_ += static_cast<int>(history_.size());
    history_.clear();
    markFullDirty();
    emit contentChanged();
}

void TerminalEmulator::setScrollbackLimit(int lines)
{
    scrollbackLimit_ = qMax(0, lines);
    bool trimmed = false;
    while (static_cast<int>(history_.size()) > scrollbackLimit_) {
        history_.pop_front();
        ++historyTrimmed_;
        trimmed = true;
    }
    if (trimmed)
        markFullDirty();
    emit contentChanged();
}

void TerminalEmulator::feed(const QByteArray &bytes)
{
    if (bytes.isEmpty() || !decoder_)
        return;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const QString text = (*decoder_)(bytes);
#else
    const QString text = decoder_->toUnicode(bytes);
#endif
    if (!text.isEmpty())
        processText(text);
    emit contentChanged();
}

void TerminalEmulator::resize(int cols, int rows)
{
    cols = qMax(1, cols);
    rows = qMax(1, rows);
    if (cols == cols_ && rows == rows_)
        return;

    const bool widthChanged = cols != cols_;
    cols_ = cols;
    rows_ = rows;

    auto fitLines = [this](RowList &lines) {
        if (static_cast<int>(lines.size()) > rows_)
            lines.resize(rows_);
        while (static_cast<int>(lines.size()) < rows_)
            lines.push_back(makeBlankRow());
        for (Row &row : lines) {
            resizeRow(row, cols_);
            sanitizeRow(row);
        }
    };
    fitLines(primaryLines_);
    fitLines(altLines_);
    // A horizontal divider only changes the number of visible rows.
    if (widthChanged) {
        for (Row &row : history_) {
            resizeRow(row, cols_);
            sanitizeRow(row);
        }
    }

    tabStops_.resize(cols_);
    for (int i = 0; i < cols_; ++i) {
        if (i % tabWidth_ == 0)
            tabStops_[i] = true;
    }

    scrollTop_ = 0;
    scrollBottom_ = rows_ - 1;
    cx_ = qBound(0, cx_, cols_ - 1);
    cy_ = qBound(0, cy_, rows_ - 1);
    wrapPending_ = false;

    if (scrollbackLimit_ == 0) {
        historyTrimmed_ += static_cast<int>(history_.size());
        history_.clear();
    } else {
        while (static_cast<int>(history_.size()) > scrollbackLimit_) {
            history_.pop_front();
            ++historyTrimmed_;
        }
    }
    markFullDirty();
}

const Row &TerminalEmulator::screenRow(int index) const
{
    return activeLines().at(index);
}

Cell TerminalEmulator::makeBlank() const
{
    Cell cell;
    cell.glyph = QStringLiteral(" ");
    cell.bg = bg_;
    cell.width = 1;
    return cell;
}

Cell TerminalEmulator::makeContinuation() const
{
    Cell cell;
    cell.glyph.clear();
    cell.fg = fg_;
    cell.bg = bg_;
    cell.attrs = attrs_;
    cell.width = 0;
    return cell;
}

Row TerminalEmulator::makeBlankRow() const
{
    Row row;
    row.cells = QVector<Cell>(cols_);
    row.wrapped = false;
    return row;
}

void TerminalEmulator::resetRow(Row &row) const
{
    row.wrapped = false;
    if (row.cells.size() != cols_)
        row.cells.resize(cols_);
    const Cell blank = blankCell();
    for (Cell &cell : row.cells)
        cell = blank;
}

void TerminalEmulator::ensureLineSize(RowList &lines)
{
    if (static_cast<int>(lines.size()) > rows_)
        lines.resize(rows_);
    while (static_cast<int>(lines.size()) < rows_)
        lines.push_back(makeBlankRow());
    for (Row &row : lines) {
        if (row.cells.size() != cols_)
            resizeRow(row, cols_);
    }
}

void TerminalEmulator::resizeRow(Row &row, int cols)
{
    if (row.cells.size() == cols)
        return;
    if (row.cells.size() > cols) {
        row.cells.resize(cols);
    } else {
        const int missing = cols - row.cells.size();
        for (int i = 0; i < missing; ++i)
            row.cells.append(blankCell());
    }
}

void TerminalEmulator::sanitizeRow(Row &row) const
{
    const int n = qMin(cols_, row.cells.size());
    int i = 0;
    while (i < n) {
        Cell &cell = row.cells[i];
        if (cell.width == 2) {
            if (i + 1 < n && row.cells[i + 1].width == 0) {
                i += 2;
                continue;
            }
            cell = blankCell();
            ++i;
        } else if (cell.width == 0) {
            cell = blankCell();
            ++i;
        } else {
            if (cell.width != 1)
                cell.width = 1;
            ++i;
        }
    }
}

void TerminalEmulator::clearWideAt(Row &row, int col)
{
    if (col < 0 || col >= row.cells.size())
        return;
    Cell &cell = row.cells[col];
    if (cell.width == 2) {
        cell = blankCell();
        if (col + 1 < row.cells.size())
            row.cells[col + 1] = blankCell();
    } else if (cell.width == 0) {
        cell = blankCell();
        if (col > 0 && row.cells[col - 1].width == 2)
            row.cells[col - 1] = blankCell();
    }
}

Row TerminalEmulator::pushHistory(Row row)
{
    if (scrollbackLimit_ <= 0)
        return row;
    history_.push_back(std::move(row));
    Row recycled;
    while (static_cast<int>(history_.size()) > scrollbackLimit_) {
        recycled = std::move(history_.front());
        history_.pop_front();
        ++historyTrimmed_;
    }
    return recycled;
}

void TerminalEmulator::scrollUp(int count)
{
    if (count <= 0 || rows_ <= 0)
        return;
    const int regionHeight = scrollBottom_ - scrollTop_ + 1;
    count = qMin(count, regionHeight);
    RowList &lines = activeLines();
    const bool fullScreen = scrollTop_ == 0 && scrollBottom_ == rows_ - 1;
    const bool storeHistory = !altActive_ && fullScreen && scrollbackLimit_ > 0;
    if (fullScreen)
        markFullDirty();
    else
        markRowsDirty(scrollTop_, scrollBottom_);
    if (fullScreen) {
        for (int i = 0; i < count; ++i) {
            Row removed = std::move(lines.front());
            lines.pop_front();
            Row replacement;
            if (storeHistory) {
                replacement = pushHistory(std::move(removed));
                if (replacement.cells.isEmpty())
                    replacement = makeBlankRow();
                else
                    resetRow(replacement);
            } else {
                resetRow(removed);
                replacement = std::move(removed);
            }
            lines.push_back(std::move(replacement));
        }
        return;
    }
    for (int i = 0; i < count; ++i) {
        Row removed = std::move(lines[scrollTop_]);
        lines.erase(lines.begin() + scrollTop_);
        resetRow(removed);
        lines.insert(lines.begin() + scrollBottom_, std::move(removed));
    }
}

void TerminalEmulator::scrollDown(int count)
{
    if (count <= 0 || rows_ <= 0)
        return;
    const int regionHeight = scrollBottom_ - scrollTop_ + 1;
    count = qMin(count, regionHeight);
    RowList &lines = activeLines();
    const bool fullScreen = scrollTop_ == 0 && scrollBottom_ == rows_ - 1;
    if (fullScreen)
        markFullDirty();
    else
        markRowsDirty(scrollTop_, scrollBottom_);
    if (fullScreen) {
        for (int i = 0; i < count; ++i) {
            Row removed = std::move(lines.back());
            lines.pop_back();
            resetRow(removed);
            lines.push_front(std::move(removed));
        }
        return;
    }
    for (int i = 0; i < count; ++i) {
        Row removed = std::move(lines[scrollBottom_]);
        lines.erase(lines.begin() + scrollBottom_);
        resetRow(removed);
        lines.insert(lines.begin() + scrollTop_, std::move(removed));
    }
}

void TerminalEmulator::lineFeed()
{
    if (cy_ == scrollBottom_) {
        scrollUp(1);
    } else if (cy_ < rows_ - 1) {
        ++cy_;
    }
}

void TerminalEmulator::reverseIndex()
{
    if (cy_ == scrollTop_) {
        scrollDown(1);
    } else if (cy_ > 0) {
        --cy_;
    }
}

void TerminalEmulator::carriageReturn()
{
    cx_ = 0;
    wrapPending_ = false;
}

void TerminalEmulator::backspace()
{
    if (cx_ > 0)
        --cx_;
    wrapPending_ = false;
}

void TerminalEmulator::horizontalTab()
{
    wrapPending_ = false;
    int next = cols_ - 1;
    for (int i = cx_ + 1; i < cols_; ++i) {
        if (i < tabStops_.size() && tabStops_.at(i)) {
            next = i;
            break;
        }
    }
    cx_ = qMax(cx_, next);
    cx_ = qBound(0, cx_, cols_ - 1);
}

void TerminalEmulator::wrapLine()
{
    RowList &lines = activeLines();
    if (cy_ >= 0 && cy_ < static_cast<int>(lines.size()))
        lines[cy_].wrapped = true;
    lineFeed();
    cx_ = 0;
    wrapPending_ = false;
}

void TerminalEmulator::printAscii(ushort ch)
{
    if (cols_ < 1 || rows_ < 1)
        return;
    cx_ = qBound(0, cx_, cols_ - 1);
    cy_ = qBound(0, cy_, rows_ - 1);
    if (wrapPending_) {
        if (autoWrap_)
            wrapLine();
        else
            wrapPending_ = false;
    }
    RowList &lines = activeLines();
    if (static_cast<int>(lines.size()) != rows_)
        ensureLineSize(lines);
    Row &row = lines[cy_];
    if (row.cells.size() != cols_)
        resizeRow(row, cols_);
    markRowDirty(cy_);
    if (insertMode_) {
        for (int i = cols_ - 1; i > cx_; --i)
            row.cells[i] = row.cells[i - 1];
        row.cells[cx_] = makeBlank();
        sanitizeRow(row);
    }
    clearWideAt(row, cx_);
    Cell cell;
    cell.glyph = (ch >= 0x20 && ch < 0x100)
        ? latin1Glyphs()[ch]
        : QString(QChar(ch));
    cell.fg = fg_;
    cell.bg = bg_;
    cell.attrs = attrs_;
    cell.width = 1;
    row.cells[cx_] = cell;
    lastGlyph_ = cell.glyph;
    lastWidth_ = 1;
    const int next = cx_ + 1;
    if (next >= cols_) {
        cx_ = cols_ - 1;
        wrapPending_ = autoWrap_;
    } else {
        cx_ = next;
        wrapPending_ = false;
    }
}

void TerminalEmulator::printGlyph(const QString &glyph, uint cp)
{
    if (glyph.isEmpty() || cols_ < 1 || rows_ < 1)
        return;

    if (cp == 0x09 || cp == 0x0a || cp == 0x0d)
        return;

    int width = codepointWidth(cp);
    QString drawGlyph = glyph;
    if (width == 0) {
        appendCombining(glyph);
        return;
    }

    const int charset = activeCharset_ == 0 ? g0_ : g1_;
    bool remapped = false;
    if (charset == CharsetDecSpecial && cp >= 0x60 && cp <= 0x7e) {
        const QString mapped = decSpecialGlyph(cp);
        if (!mapped.isEmpty()) {
            drawGlyph = mapped;
            width = 1;
            remapped = true;
        }
    }
    if (remapped)
        drawGlyph = internGlyph(drawGlyph);
    lastGlyph_ = drawGlyph;
    lastWidth_ = writeGlyph(drawGlyph, width, insertMode_);
}

int TerminalEmulator::writeGlyph(const QString &glyph, int width, bool insert)
{
    width = qBound(1, width, qMin(2, cols_));
    cx_ = qBound(0, cx_, cols_ - 1);
    cy_ = qBound(0, cy_, rows_ - 1);
    if (wrapPending_) {
        if (autoWrap_)
            wrapLine();
        else
            wrapPending_ = false;
    }
    if (width == 2 && cx_ == cols_ - 1) {
        if (autoWrap_) {
            wrapLine();
        } else {
            width = 1;
        }
    }

    RowList &lines = activeLines();
    if (static_cast<int>(lines.size()) != rows_)
        ensureLineSize(lines);
    Row &row = lines[cy_];
    if (row.cells.size() != cols_)
        resizeRow(row, cols_);
    markRowDirty(cy_);

    if (insert) {
        const int shift = width;
        for (int i = cols_ - 1; i >= cx_ + shift; --i)
            row.cells[i] = row.cells[i - shift];
        for (int i = cx_; i < cx_ + shift && i < cols_; ++i)
            row.cells[i] = makeBlank();
        sanitizeRow(row);
    }

    clearWideAt(row, cx_);
    if (width == 2)
        clearWideAt(row, cx_ + 1);

    Cell lead;
    lead.glyph = glyph;
    lead.fg = fg_;
    lead.bg = bg_;
    lead.attrs = attrs_;
    lead.width = width;
    row.cells[cx_] = lead;
    if (width == 2)
        row.cells[cx_ + 1] = makeContinuation();

    const int next = cx_ + width;
    if (next >= cols_) {
        cx_ = cols_ - 1;
        wrapPending_ = autoWrap_;
    } else {
        cx_ = next;
        wrapPending_ = false;
    }
    return width;
}

void TerminalEmulator::appendCombining(const QString &glyph)
{
    if (glyph.isEmpty() || cols_ < 1 || rows_ < 1)
        return;
    int x = wrapPending_ ? cx_ : cx_ - 1;
    int y = cy_;
    if (x < 0) {
        if (cy_ > 0) {
            --y;
            x = cols_ - 1;
        } else {
            x = 0;
        }
    }
    auto &lines = activeLines();
    if (y < 0 || y >= static_cast<int>(lines.size()))
        return;
    Row &row = lines[y];
    if (x >= row.cells.size())
        x = row.cells.size() - 1;
    if (x < 0)
        return;
    markRowDirty(y);
    if (row.cells[x].width == 0 && x > 0)
        --x;
    Cell &cell = row.cells[x];
    // A row limit does not bound the number of marks attached to one cell.
    constexpr int maxCellCodeUnits = 32;
    if (cell.width != 0 && glyph.size() <= maxCellCodeUnits - cell.glyph.size())
        cell.glyph += glyph;
}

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
                printGlyph(internCodepointGlyph(cp, &glyphUnit, 1),
                           cp);
                ++i;
                continue;
            }
        }
        QString raw(unit);
        if (unit.isHighSurrogate() && i + 1 < text.size()
            && text.at(i + 1).isLowSurrogate()) {
            const uint combined = QChar::surrogateToUcs4(unit, text.at(i + 1));
            raw = internGlyph(text.mid(i, 2));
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
                for (Cell &cell : row.cells) {
                    cell.glyph = QStringLiteral("E");
                    cell.fg = fg_;
                    cell.bg = bg_;
                    cell.attrs = attrs_;
                    cell.width = 1;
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

void TerminalEmulator::dispatchCsi(uint cp)
{
    const QChar prefix = csiPrefix_;
    const bool noPrefix = prefix.isNull();
    const bool noIntermediate = csiIntermediate_.isEmpty();
    const int argCount = csiArgCount();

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
