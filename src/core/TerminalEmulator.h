#pragma once

#include "core/Models.h"

#include <QByteArray>
#include <QObject>
#include <QString>
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QStringDecoder>
#else
#include <QTextCodec>
#endif
#include <QVector>

#include <deque>
#include <memory>

namespace zerminal {

struct TermColor {
    enum Kind {
        Default = 0,
        Indexed = 1,
        Rgb = 2,
    };

    Kind kind = Default;
    uint32_t value = 0;

    static TermColor defaultColor() { return TermColor(); }
    static TermColor indexed(int index)
    {
        TermColor c;
        c.kind = Indexed;
        c.value = static_cast<uint32_t>(index & 0xff);
        return c;
    }
    static TermColor rgb(int r, int g, int b)
    {
        TermColor c;
        c.kind = Rgb;
        c.value = (static_cast<uint32_t>(qBound(0, r, 255)) << 16)
            | (static_cast<uint32_t>(qBound(0, g, 255)) << 8)
            | static_cast<uint32_t>(qBound(0, b, 255));
        return c;
    }
    bool isDefault() const { return kind == Default; }
    bool operator==(const TermColor &o) const { return kind == o.kind && value == o.value; }
    bool operator!=(const TermColor &o) const { return !(*this == o); }
};

struct CellAttributes {
    bool bold = false;
    bool dim = false;
    bool italic = false;
    bool underline = false;
    bool blink = false;
    bool reverse = false;
    bool hidden = false;
    bool strikethrough = false;

    bool operator==(const CellAttributes &o) const
    {
        return bold == o.bold && dim == o.dim && italic == o.italic
            && underline == o.underline && blink == o.blink && reverse == o.reverse
            && hidden == o.hidden && strikethrough == o.strikethrough;
    }
    bool operator!=(const CellAttributes &o) const { return !(*this == o); }
};

struct Cell {
    QString glyph = QStringLiteral(" ");
    TermColor fg;
    TermColor bg;
    CellAttributes attrs;
    /// 1 = normal cell, 2 = leading cell of a double-width glyph,
    /// 0 = trailing placeholder of a double-width glyph.
    int width = 1;
};

struct Row {
    QVector<Cell> cells;
    /// True when this row was soft-wrapped into the following row.
    bool wrapped = false;
};

/// A compact xterm/VT-style terminal emulator.
///
/// It owns the character grid, scrollback, alternate screen and parser state.
/// Bytes go in through feed(); responses that must be written back to the pty
/// (device attributes, cursor position reports, ...) are emitted via
/// replyGenerated(). Rendering is deliberately left to the UI layer.
class TerminalEmulator : public QObject {
    Q_OBJECT

public:
    explicit TerminalEmulator(QObject *parent = nullptr);
    ~TerminalEmulator() override;

    struct ContentDelta {
        bool full = false;
        int firstRow = -1;
        int lastRow = -1;
    };
    /// Returns and clears the active-screen rows dirtied since the last call.
    ContentDelta takeContentDelta();

    void feed(const QByteArray &bytes);
    void resize(int cols, int rows);

    /// Full reset (RIS / new session): clears buffers, history, modes and title.
    void reset();
    /// Soft reset (DECSTR): resets modes and attributes but keeps content.
    void softReset();
    /// Clears the screen and scrollback and homes the cursor (menu action).
    void clearAll();
    void clearScrollback();
    void setScrollbackLimit(int lines);
    int scrollbackLimit() const { return scrollbackLimit_; }

    int cols() const { return cols_; }
    int rows() const { return rows_; }
    int historySize() const { return static_cast<int>(history_.size()); }
    /// Number of history rows removed since construction.  Consumers use the
    /// delta to keep selections and scroll positions anchored to the same
    /// terminal content while streaming output trims the scrollback.
    int historyTrimmedCount() const { return historyTrimmed_; }
    /// Incremented when the full screen/history content is reset.  A change
    /// tells views that row coordinates no longer refer to the old content.
    int contentResetCount() const { return contentReset_; }

    const Row &historyRow(int index) const { return history_.at(static_cast<size_t>(index)); }
    const Row &screenRow(int index) const;

    bool isAlternateScreen() const { return altActive_; }
    const QString &title() const { return title_; }
    const QString &currentDirectory() const { return cwd_; }

    int cursorX() const { return cx_; }
    int cursorY() const { return cy_; }
    bool wrapPending() const { return wrapPending_; }
    bool cursorVisible() const { return cursorVisible_; }

    bool hasApplicationCursorStyle() const { return appCursorShapeSet_; }
    CursorStyle applicationCursorStyle() const { return appCursorShape_; }
    bool cursorBlinkSetByApp() const { return appCursorBlinkSet_; }
    bool applicationCursorBlink() const { return appCursorBlink_; }

    bool applicationCursorKeys() const { return appCursorKeys_; }
    bool bracketedPasteMode() const { return bracketedPaste_; }
    bool focusEventsMode() const { return focusEvents_; }
    int mouseTrackingMode() const { return mouseTrackingMode_; }
    bool sgrMouseMode() const { return sgrMouse_; }
    bool newlineMode() const { return newlineMode_; }
    bool autoWrap() const { return autoWrap_; }
    /// True while DEC private mode 2026 (synchronized output) is enabled.
    bool synchronizedOutput() const { return synchronizedOutput_; }

    static Cell blankCell();
    /// Display width of a Unicode code point in terminal cells (0, 1 or 2).
    static int codepointWidth(uint cp);

signals:
    void contentChanged();
    void titleChanged(const QString &title);
    void currentDirectoryChanged(const QString &directory);
    void bell();
    void replyGenerated(const QByteArray &bytes);

private:
    enum class ParseState {
        Ground,
        Escape,
        EscapeIntermediate,
        Charset,
        CsiEntry,
        CsiParam,
        CsiIntermediate,
        CsiIgnore,
        OscString,
        OscEsc,
        IgnoreString,
        IgnoreStringEsc,
    };

    enum Charset {
        CharsetAscii = 0,
        CharsetDecSpecial = 1,
    };

    struct SavedState {
        int x = 0;
        int y = 0;
        bool wrapPending = false;
        CellAttributes attrs;
        TermColor fg;
        TermColor bg;
        bool originMode = false;
        bool autoWrap = true;
        int g0 = CharsetAscii;
        int g1 = CharsetAscii;
        int activeCharset = 0;
    };

    using RowList = std::deque<Row>;
    RowList &activeLines() { return altActive_ ? altLines_ : primaryLines_; }
    const RowList &activeLines() const { return altActive_ ? altLines_ : primaryLines_; }

    void processText(const QString &text);
    void handleCodePoint(uint cp, const QString &raw);
    void handleGround(uint cp, const QString &raw);
    void handleEscape(uint cp);
    void handleEscapeIntermediate(uint cp);
    void handleCharset(uint cp);
    void handleCsiEntry(uint cp);
    void handleCsiParam(uint cp);
    void handleCsiIntermediate(uint cp);
    void handleCsiIgnore(uint cp);
    void handleOscString(uint cp, const QString &raw);
    void handleOscEsc(uint cp);

    void executeControl(QChar ch);
    void executeC1(uint cp);
    void dispatchEscape(uint cp);
    void dispatchCsi(uint cp);
    void dispatchOsc();

    void printGlyph(const QString &glyph, uint cp);
    void printAscii(ushort ch);
    int writeGlyph(const QString &glyph, int width, bool insert);
    void appendCombining(const QString &glyph);
    void wrapLine();
    void lineFeed();
    void reverseIndex();
    void carriageReturn();
    void backspace();
    void horizontalTab();

    void clearWideAt(Row &row, int col);
    void sanitizeRow(Row &row) const;
    void resizeRow(Row &row, int cols);
    Cell makeBlank() const;
    Cell makeContinuation() const;
    Row makeBlankRow() const;
    void resetRow(Row &row) const;
    void ensureLineSize(RowList &lines);
    Row pushHistory(Row row);

    void scrollUp(int count);
    void scrollDown(int count);
    void insertLines(int count);
    void deleteLines(int count);
    void insertChars(int count);
    void deleteChars(int count);
    void eraseChars(int count);
    void eraseDisplay(int mode);
    void eraseLine(int mode);
    void eraseCells(int rowIndex, int from, int toInclusive);

    void cursorUp(int n);
    void cursorDown(int n);
    void cursorForward(int n);
    void cursorBackward(int n);
    void setCursorPosition(int col, int row);
    void setCursorX(int x);
    void setCursorY(int y);

    void saveCursor();
    void restoreCursor();
    void enterAlternateScreen();
    void leaveAlternateScreen();
    void setAlternateScreen(bool enable);
    void setScrollRegion(int top, int bottom);
    void setDecMode(int mode, bool enable);
    void setAnsiMode(int mode, bool enable);
    void setModeList(bool decPrivate, bool enable, const QString &params);
    void handleSgr(const QString &params);
    void handleCursorStyle(int value);
    void reply(const QByteArray &bytes);
    void replyCursorPosition(bool decPrivate);
    void resetState(bool clearHistory);
    void markRowDirty(int row);
    void markRowsDirty(int firstRow, int lastRow);
    void markFullDirty();
    void setTitle(const QString &title);
    void setCurrentDirectory(const QString &directory);

    int csiArgCount() const;
    bool csiPlainRange(int index, int *begin, int *end) const;
    int csiInt(int index, int fallback) const;
    int csiInt1(int index) const;

    RowList primaryLines_;
    RowList altLines_;
    std::deque<Row> history_;
    int historyTrimmed_ = 0;
    int contentReset_ = 0;
    bool dirtyFull_ = false;
    int dirtyFirstRow_ = -1;
    int dirtyLastRow_ = -1;
    bool altActive_ = false;
    int cols_ = 80;
    int rows_ = 24;
    int scrollbackLimit_ = 5000;
    int scrollTop_ = 0;
    int scrollBottom_ = 23;

    int cx_ = 0;
    int cy_ = 0;
    bool wrapPending_ = false;
    bool autoWrap_ = true;
    bool originMode_ = false;
    bool insertMode_ = false;
    bool newlineMode_ = false;
    bool synchronizedOutput_ = false;
    bool cursorVisible_ = true;
    bool appCursorKeys_ = false;
    bool appKeypad_ = false;
    bool bracketedPaste_ = false;
    bool focusEvents_ = false;
    int mouseTrackingMode_ = 0;
    bool sgrMouse_ = false;

    bool appCursorShapeSet_ = false;
    CursorStyle appCursorShape_ = CursorStyle::Block;
    bool appCursorBlinkSet_ = false;
    bool appCursorBlink_ = true;

    CellAttributes attrs_;
    TermColor fg_;
    TermColor bg_;

    QVector<bool> tabStops_;
    int g0_ = CharsetAscii;
    int g1_ = CharsetAscii;
    int activeCharset_ = 0;
    int charsetSlot_ = 0; // 0=G0, 1=G1; G2/G3 are ignored

    SavedState savedCursor_;
    SavedState altReturnState_;

    QString lastGlyph_;
    int lastWidth_ = 0;

    ParseState state_ = ParseState::Ground;
    QString csiParams_;
    QString csiIntermediate_;
    QChar csiPrefix_;
    QString escIntermediate_;
    QString oscPayload_;
    bool oscOverflow_ = false;
    QChar charsetSlotChar_;

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    std::unique_ptr<QStringDecoder> decoder_;
#else
    std::unique_ptr<QTextDecoder> decoder_;
    QTextCodec *utf8Codec_ = nullptr;
#endif
    int tabWidth_ = 8;

    QString title_;
    QString cwd_;
};

} // namespace zerminal
