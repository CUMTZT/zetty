#include "core/TerminalEmulator.h"
#include "core/TerminalGlyphCache.h"
#include "core/UnicodeWidth.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace zerminal {

int TerminalEmulator::codepointWidth(uint cp)
{
    return UnicodeWidth::codepointWidth(cp);
}

CompactCell TerminalEmulator::blankCell()
{
    return CompactCell::blank();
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
    activeHyperlinkId_ = 0;
    kittyMain_ = KeyboardProtocolState();
    kittyAlt_ = KeyboardProtocolState();
    if (clearHistory) {
        hyperlinks_.clear();
        hyperlinkIds_.clear();
        hyperlinkClock_ = 0;
    }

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
        glyphPool_.clear();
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

int TerminalEmulator::kittyKeyboardFlags() const
{
    return altActive_ ? kittyAlt_.flags : kittyMain_.flags;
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
    activeHyperlinkId_ = 0;
    if (altActive_)
        kittyAlt_ = KeyboardProtocolState();
    else
        kittyMain_ = KeyboardProtocolState();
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
    pruneHyperlinks(false);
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

CompactCell TerminalEmulator::makeBlank() const
{
    CompactCell cell;
    cell.setRawCodepoint(' ');
    cell.setBackground(bg_);
    cell.setWidth(1);
    return cell;
}

CompactCell TerminalEmulator::makeContinuation() const
{
    CompactCell cell;
    cell.setRawCodepoint(0);
    cell.setForeground(fg_);
    cell.setBackground(bg_);
    cell.setAttributes(attrs_);
    cell.setHyperlinkId(activeHyperlinkId_);
    cell.setWidth(0);
    return cell;
}

Row TerminalEmulator::makeBlankRow() const
{
    Row row;
    row.cells = QVector<CompactCell>(cols_);
    row.wrapped = false;
    return row;
}

void TerminalEmulator::resetRow(Row &row) const
{
    row.wrapped = false;
    if (row.cells.size() != cols_)
        row.cells.resize(cols_);
    const CompactCell blank = blankCell();
    for (CompactCell &cell : row.cells)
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
        CompactCell &cell = row.cells[i];
        if (cell.width() == 2) {
            if (i + 1 < n && row.cells[i + 1].width() == 0) {
                i += 2;
                continue;
            }
            cell = blankCell();
            ++i;
        } else if (cell.width() == 0) {
            cell = blankCell();
            ++i;
        } else {
            if (cell.width() != 1)
                cell.setWidth(1);
            ++i;
        }
    }
}

void TerminalEmulator::clearWideAt(Row &row, int col)
{
    if (col < 0 || col >= row.cells.size())
        return;
    CompactCell &cell = row.cells[col];
    if (cell.width() == 2) {
        cell = blankCell();
        if (col + 1 < row.cells.size())
            row.cells[col + 1] = blankCell();
    } else if (cell.width() == 0) {
        cell = blankCell();
        if (col > 0 && row.cells[col - 1].width() == 2)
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
    CompactCell cell;
    cell.setRawCodepoint(ch);
    cell.setForeground(fg_);
    cell.setBackground(bg_);
    cell.setAttributes(attrs_);
    cell.setHyperlinkId(activeHyperlinkId_);
    cell.setWidth(1);
    row.cells[cx_] = cell;
    lastGlyph_ = (ch >= 0x20 && ch < 0x100)
        ? terminal_glyphs::latin1Glyph(ch)
        : QString(QChar(ch));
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
        const QString mapped = terminal_glyphs::decSpecialGlyph(cp);
        if (!mapped.isEmpty()) {
            drawGlyph = mapped;
            width = 1;
            remapped = true;
        }
    }
    if (remapped)
        drawGlyph = terminal_glyphs::internGlyph(drawGlyph);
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

    CompactCell lead;
    lead.setGlyphOrFallback(glyph, &glyphPool_);
    lead.setForeground(fg_);
    lead.setBackground(bg_);
    lead.setAttributes(attrs_);
    lead.setHyperlinkId(activeHyperlinkId_);
    lead.setWidth(width);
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
    if (row.cells[x].width() == 0 && x > 0)
        --x;
    CompactCell &cell = row.cells[x];
    // A row limit does not bound the number of marks attached to one cell.
    constexpr int maxCellCodeUnits = 32;
    if (cell.width() != 0) {
        QString combined = cell.glyph(glyphPool_);
        if (glyph.size() <= maxCellCodeUnits - combined.size()) {
            combined += glyph;
            cell.setGlyphOrFallback(combined, &glyphPool_);
        }
    }
}

} // namespace zerminal
