#include "core/TerminalCommandHistory.h"
#include "core/TerminalEmulator.h"
#include "core/TerminalInputEncoder.h"
#include "core/TerminalLink.h"
#include "core/TerminalSearch.h"

#include <QKeyEvent>
#include <QSignalSpy>
#include <atomic>
#include <QtTest>

using namespace zetty;

namespace {

QString rowText(const TerminalEmulator &emu, int row)
{
    QString text;
    const Row &r = emu.screenRow(row);
    for (const CompactCell &cell : r.cells) {
        if (cell.width() == 0)
            continue;
        cell.appendGlyphTo(&text, &emu.glyphPool().pooledGlyphs());
    }
    while (text.endsWith(QLatin1Char(' ')))
        text.chop(1);
    return text;
}

QString historyText(const TerminalEmulator &emu, int row)
{
    QString text;
    const Row &r = emu.historyRow(row);
    for (const CompactCell &cell : r.cells) {
        if (cell.width() == 0)
            continue;
        cell.appendGlyphTo(&text, &emu.glyphPool().pooledGlyphs());
    }
    while (text.endsWith(QLatin1Char(' ')))
        text.chop(1);
    return text;
}

} // namespace

class TestTerminalEmulator : public QObject {
    Q_OBJECT

private slots:
    void basicTextAndNewline();
    void autowrapAndSoftWrapFlag();
    void scrollback();
    void historyCountersTrackTrimAndReset();
    void cursorPositionAndErase();
    void sgrColorsAndAttributes();
    void sgrColonAndRgb();
    void scrollRegionAndInsertDeleteLines();
    void insertDeleteAndEraseChars();
    void alternateScreen();
    void saveRestoreCursor();
    void titleAndOscSplitAcrossFeeds();
    void cwdFromOsc1337();
    void utf8ChineseAndCombining();
    void repliesToQueries();
    void decLineDrawing();
    void cursorStyleAndModes();
    void resizeKeepsContentAndClampsCursor();
    void wideCharacterOverwrite();
    void clearAndReset();
    void searchFindsScreenAndHistoryMatches();
    void searchMapsColumnsAndIgnoresTrailingBlanks();
    void searchAlternateScreenOnly();
    void searchMasksHiddenText();
    void searchMatchesAcrossSoftWrap();
    void searchRegexMatchesAndReportsErrors();
    void searchRegexRejectsHighRiskPatterns();
    void repeatCharacter();
    void codepointWidths();
    void urlDetection();
    void synchronizedOutputMode();
    void searchSnapshotAndCancellation();
    void inputEncoderKeyAndMouse();
    void osc8Hyperlinks();
    void osc52ClipboardWrites();
    void kittyKeyboardProtocol();
    void kittyKeyboardEncoding();
    void stickyCommandHistoryTracksTrimAndFilters();
};

void TestTerminalEmulator::basicTextAndNewline()
{
    TerminalEmulator emu;
    emu.resize(20, 5);
    emu.feed("hello\r\nworld");
    QCOMPARE(rowText(emu, 0), QStringLiteral("hello"));
    QCOMPARE(rowText(emu, 1), QStringLiteral("world"));
    QCOMPARE(emu.cursorX(), 5);
    QCOMPARE(emu.cursorY(), 1);
}

void TestTerminalEmulator::autowrapAndSoftWrapFlag()
{
    TerminalEmulator emu;
    emu.resize(4, 4);
    emu.feed("abcdef");
    QCOMPARE(rowText(emu, 0), QStringLiteral("abcd"));
    QCOMPARE(rowText(emu, 1), QStringLiteral("ef"));
    QVERIFY(emu.screenRow(0).wrapped);
    QVERIFY(!emu.screenRow(1).wrapped);
    QCOMPARE(emu.cursorX(), 2);
    QCOMPARE(emu.cursorY(), 1);

    // Explicit newline after filling the row must not be marked as a soft wrap.
    TerminalEmulator emu2;
    emu2.resize(4, 4);
    emu2.feed("abcd\r\nxy");
    QVERIFY(!emu2.screenRow(0).wrapped);
    QCOMPARE(rowText(emu2, 1), QStringLiteral("xy"));

    // Disabling autowrap overwrites the last cell instead of wrapping.
    TerminalEmulator emu3;
    emu3.resize(4, 2);
    emu3.feed("\x1b[?7labcdef");
    QCOMPARE(rowText(emu3, 0), QStringLiteral("abcf"));
    QCOMPARE(emu3.cursorY(), 0);
}

void TestTerminalEmulator::scrollback()
{
    TerminalEmulator emu;
    emu.resize(8, 3);
    emu.setScrollbackLimit(2);
    emu.feed("1\r\n2\r\n3\r\n4\r\n5");
    QCOMPARE(rowText(emu, 0), QStringLiteral("3"));
    QCOMPARE(rowText(emu, 1), QStringLiteral("4"));
    QCOMPARE(rowText(emu, 2), QStringLiteral("5"));
    QCOMPARE(emu.historySize(), 2);
    QCOMPARE(historyText(emu, 0), QStringLiteral("1"));
    QCOMPARE(historyText(emu, 1), QStringLiteral("2"));

    emu.feed("\x1b[3J");
    QCOMPARE(emu.historySize(), 0);
    // ED 3 does not clear the visible screen.
    QCOMPARE(rowText(emu, 0), QStringLiteral("3"));

    emu.feed("\x1b[1S");
    QCOMPARE(rowText(emu, 0), QStringLiteral("4"));
    QCOMPARE(emu.historySize(), 1);
    QCOMPARE(historyText(emu, 0), QStringLiteral("3"));
}

void TestTerminalEmulator::historyCountersTrackTrimAndReset()
{
    TerminalEmulator emu;
    emu.resize(8, 3);
    emu.setScrollbackLimit(2);
    emu.feed("1\r\n2\r\n3\r\n4\r\n5");
    QCOMPARE(emu.historySize(), 2);
    QCOMPARE(emu.historyTrimmedCount(), 0);
    QCOMPARE(emu.contentResetCount(), 1);

    emu.feed("\x1b[3J");
    QCOMPARE(emu.historySize(), 0);
    QCOMPARE(emu.historyTrimmedCount(), 2);
    QCOMPARE(emu.contentResetCount(), 1);

    emu.feed("\x1b[1S\x1b[1S\x1b[1S");
    QCOMPARE(emu.historySize(), 2);
    QCOMPARE(emu.historyTrimmedCount(), 3);
    emu.setScrollbackLimit(1);
    QCOMPARE(emu.historySize(), 1);
    QCOMPARE(emu.historyTrimmedCount(), 4);

    emu.clearAll();
    QCOMPARE(emu.historySize(), 0);
    QCOMPARE(emu.historyTrimmedCount(), 5);
    QCOMPARE(emu.contentResetCount(), 2);
}

void TestTerminalEmulator::cursorPositionAndErase()
{
    TerminalEmulator emu;
    emu.resize(10, 4);
    emu.feed("hello\r\nworld");
    emu.feed("\x1b[1;1H"); // CUP row 1 col 1
    QCOMPARE(emu.cursorX(), 0);
    QCOMPARE(emu.cursorY(), 0);
    emu.feed("\x1b[2K");
    QCOMPARE(rowText(emu, 0), QString());
    emu.feed("\x1b[2;3H\x1b[K"); // erase to end of line at row2 col3
    QCOMPARE(rowText(emu, 1), QStringLiteral("wo"));
    emu.feed("\x1b[1;1H\x1b[1K"); // erase from start to cursor
    QCOMPARE(rowText(emu, 0), QString());
    emu.feed("\x1b[1;1Hxyz\x1b[2J");
    QCOMPARE(rowText(emu, 0), QString());
    QCOMPARE(rowText(emu, 1), QString());
    // ED 2 leaves the cursor where it was.
    QCOMPARE(emu.cursorX(), 3);
    QCOMPARE(emu.cursorY(), 0);

    emu.feed("\r\nA\x1b[2D\x1b[1C"); // CR LF, A, back 2 (clamped 0), forward 1
    QCOMPARE(emu.cursorX(), 1);
    QCOMPARE(emu.cursorY(), 1);
}

void TestTerminalEmulator::sgrColorsAndAttributes()
{
    TerminalEmulator emu;
    emu.resize(30, 2);
    emu.feed("\x1b[1;3;31mA\x1b[0;38;2;1;2;3;48;5;200mB\x1b[0;92mC\x1b[0mD");
    const Row &row = emu.screenRow(0);
    QCOMPARE(emu.cellGlyph(row.cells[0]), QStringLiteral("A"));
    QVERIFY(row.cells[0].attributes().bold);
    QVERIFY(row.cells[0].attributes().italic);
    QCOMPARE(row.cells[0].foreground().kind, TermColor::Indexed);
    QCOMPARE(row.cells[0].foreground().value, 1u);
    QCOMPARE(row.cells[0].background().kind, TermColor::Default);

    QCOMPARE(row.cells[1].foreground().kind, TermColor::Rgb);
    QCOMPARE(row.cells[1].foreground().value, 0x010203u);
    QCOMPARE(row.cells[1].background().kind, TermColor::Indexed);
    QCOMPARE(row.cells[1].background().value, 200u);
    QVERIFY(!row.cells[1].attributes().bold);

    QCOMPARE(row.cells[2].foreground().kind, TermColor::Indexed);
    QCOMPARE(row.cells[2].foreground().value, 10u);
    QCOMPARE(row.cells[3].foreground().kind, TermColor::Default);
}

void TestTerminalEmulator::sgrColonAndRgb()
{
    TerminalEmulator emu;
    emu.resize(10, 2);
    emu.feed("\x1b[38:2::10:20:30mA\x1b[48:5:42mB\x1b[4:0mC\x1b[4:3mD\x1b[0m");
    const Row &row = emu.screenRow(0);
    QCOMPARE(row.cells[0].foreground().kind, TermColor::Rgb);
    QCOMPARE(row.cells[0].foreground().value, (10u << 16) | (20u << 8) | 30u);
    QCOMPARE(row.cells[1].background().kind, TermColor::Indexed);
    QCOMPARE(row.cells[1].background().value, 42u);
    // "4:0" turns underline off; "4:3" turns it back on.
    QVERIFY(!row.cells[2].attributes().underline);
    QVERIFY(row.cells[3].attributes().underline);
}

void TestTerminalEmulator::scrollRegionAndInsertDeleteLines()
{
    TerminalEmulator emu;
    emu.resize(8, 5);
    emu.feed("A\r\nB\r\nC\r\nD\r\nE");
    emu.feed("\x1b[2;4r"); // region rows 2-4; DECSTBM homes the cursor
    QCOMPARE(emu.cursorX(), 0);
    QCOMPARE(emu.cursorY(), 0);
    // Cursor down at the bottom margin scrolls inside the region only.
    emu.feed("\x1b[4;1H\n");
    QCOMPARE(rowText(emu, 0), QStringLiteral("A"));
    QCOMPARE(rowText(emu, 1), QStringLiteral("C"));
    QCOMPARE(rowText(emu, 2), QStringLiteral("D"));
    QCOMPARE(rowText(emu, 3), QString());
    QCOMPARE(rowText(emu, 4), QStringLiteral("E"));
    QCOMPARE(emu.historySize(), 0); // partial region scrolls are not scrollback

    emu.feed("\x1b[2;1H\x1b[2L"); // insert 2 lines at row 2 (within region)
    QCOMPARE(rowText(emu, 1), QString());
    QCOMPARE(rowText(emu, 2), QString());
    QCOMPARE(rowText(emu, 3), QStringLiteral("C"));
    QCOMPARE(rowText(emu, 4), QStringLiteral("E"));

    emu.feed("\x1b[2;1H\x1b[1M"); // delete line 2
    QCOMPARE(rowText(emu, 1), QString());
    QCOMPARE(rowText(emu, 2), QStringLiteral("C"));
    QCOMPARE(rowText(emu, 3), QString());
    QCOMPARE(rowText(emu, 4), QStringLiteral("E"));

    emu.feed("\x1b[r"); // reset region
    QCOMPARE(emu.cursorY(), 0);
}

void TestTerminalEmulator::insertDeleteAndEraseChars()
{
    TerminalEmulator emu;
    emu.resize(8, 2);
    emu.feed("abcdef\x1b[1;3H"); // cursor at col 3 (index 2)
    emu.feed("\x1b[2@");
    QCOMPARE(rowText(emu, 0), QStringLiteral("ab  cdef"));
    emu.feed("\x1b[2P");
    QCOMPARE(rowText(emu, 0), QStringLiteral("abcdef"));
    emu.feed("\x1b[1;3H\x1b[2X");
    QCOMPARE(rowText(emu, 0), QStringLiteral("ab  ef"));
    emu.feed("\x1b[1;1H");
    // Insert mode shifts characters to the right while typing.
    emu.feed("\x1b[4hX");
    QCOMPARE(rowText(emu, 0), QStringLiteral("Xab  ef"));
    emu.feed("\x1b[4l");
}

void TestTerminalEmulator::alternateScreen()
{
    TerminalEmulator emu;
    emu.resize(10, 3);
    emu.feed("one\r\ntwo");
    QCOMPARE(emu.cursorY(), 1);
    emu.feed("\x1b[?1049h");
    QVERIFY(emu.isAlternateScreen());
    QCOMPARE(emu.cursorX(), 0);
    QCOMPARE(emu.cursorY(), 0);
    QCOMPARE(rowText(emu, 0), QString());
    emu.feed("ALT");
    QCOMPARE(rowText(emu, 0), QStringLiteral("ALT"));
    const int historyBefore = emu.historySize();
    emu.feed("\r\n\r\n\r\n\r\nSCROLL");
    QCOMPARE(emu.historySize(), historyBefore);
    emu.feed("\x1b[?1049l");
    QVERIFY(!emu.isAlternateScreen());
    QCOMPARE(rowText(emu, 0), QStringLiteral("one"));
    QCOMPARE(rowText(emu, 1), QStringLiteral("two"));
    QCOMPARE(emu.cursorY(), 1);
    QCOMPARE(emu.cursorX(), 3);

    // Mode 47 and 1047 also switch the buffer.
    emu.feed("\x1b[?47h");
    QVERIFY(emu.isAlternateScreen());
    emu.feed("\x1b[?47l");
    QVERIFY(!emu.isAlternateScreen());
    QCOMPARE(rowText(emu, 0), QStringLiteral("one"));
}

void TestTerminalEmulator::saveRestoreCursor()
{
    TerminalEmulator emu;
    emu.resize(10, 4);
    emu.feed("abc\x1b[31m\x1b[2;3H\x1b" "7");
    emu.feed("\x1b[0m\x1b[1;1HXYZ\x1b" "8");
    QCOMPARE(emu.cursorX(), 2);
    QCOMPARE(emu.cursorY(), 1);
    emu.feed("Q");
    const Row &row = emu.screenRow(1);
    QCOMPARE(emu.cellGlyph(row.cells[2]), QStringLiteral("Q"));
    QCOMPARE(row.cells[2].foreground().kind, TermColor::Indexed);
    QCOMPARE(row.cells[2].foreground().value, 1u);

    // CSI s / CSI u save and restore as well.
    emu.feed("\x1b[3;4H\x1b[s\x1b[1;1H\x1b[u");
    QCOMPARE(emu.cursorX(), 3);
    QCOMPARE(emu.cursorY(), 2);
}

void TestTerminalEmulator::titleAndOscSplitAcrossFeeds()
{
    TerminalEmulator emu;
    QSignalSpy titleSpy(&emu, &TerminalEmulator::titleChanged);
    QSignalSpy dirSpy(&emu, &TerminalEmulator::currentDirectoryChanged);
    const QByteArray bytes = QByteArray("before\x1b]2;My Terminal\x07") + "after\x1b]2;Second\x1b\\"
        + "\x1b]0;Third\x07" + "\x1b]7;file://localhost/tmp/work\x07";
    // Feed in small chunks to verify the parser state survives boundaries.
    for (int i = 0; i < bytes.size(); i += 3)
        emu.feed(bytes.mid(i, 3));
    QCOMPARE(emu.title(), QStringLiteral("Third"));
    QVERIFY(titleSpy.count() >= 3);
    QCOMPARE(dirSpy.count(), 1);
    QCOMPARE(emu.currentDirectory(), QStringLiteral("/tmp/work"));
    QCOMPARE(rowText(emu, 0), QStringLiteral("beforeafter"));
}

void TestTerminalEmulator::cwdFromOsc1337()
{
    TerminalEmulator emu;
    QSignalSpy dirSpy(&emu, &TerminalEmulator::currentDirectoryChanged);
    emu.feed("\x1b]1337;CurrentDir=/Users/macmini\x07");
    QCOMPARE(dirSpy.count(), 1);
    QCOMPARE(emu.currentDirectory(), QStringLiteral("/Users/macmini"));

    // Shell integrations may report a home-relative path; keep it for the
    // SFTP start-path resolver to expand against the remote home directory.
    emu.feed("\x1b]1337;CurrentDir=~/project\x1b\\");
    QCOMPARE(dirSpy.count(), 2);
    QCOMPARE(emu.currentDirectory(), QStringLiteral("~/project"));
}

void TestTerminalEmulator::utf8ChineseAndCombining()
{
    TerminalEmulator emu;
    emu.resize(10, 3);
    const QByteArray chinese = QStringLiteral("中文").toUtf8();
    emu.feed(chinese.left(2));
    emu.feed(chinese.mid(2, 2));
    emu.feed(chinese.mid(4));
    const Row &row = emu.screenRow(0);
    QCOMPARE(row.cells[0].width(), 2);
    QCOMPARE(emu.cellGlyph(row.cells[0]), QStringLiteral("中"));
    QCOMPARE(row.cells[1].width(), 0);
    QCOMPARE(row.cells[2].width(), 2);
    QCOMPARE(emu.cellGlyph(row.cells[2]), QStringLiteral("文"));
    QCOMPARE(row.cells[3].width(), 0);
    QCOMPARE(emu.cursorX(), 4);

    emu.feed("e\xcc\x81x");
    QCOMPARE(emu.cellGlyph(row.cells[4]), QStringLiteral("e\u0301"));
    QCOMPARE(row.cells[4].width(), 1);
    QCOMPARE(emu.cellGlyph(row.cells[5]), QStringLiteral("x"));
    QCOMPARE(emu.cursorX(), 6);
}

void TestTerminalEmulator::repliesToQueries()
{
    TerminalEmulator emu;
    emu.resize(20, 5);
    QSignalSpy replySpy(&emu, &TerminalEmulator::replyGenerated);
    emu.feed("ab\x1b[3;4H");
    emu.feed("\x1b[6n");
    QCOMPARE(replySpy.count(), 1);
    QCOMPARE(replySpy.at(0).at(0).toByteArray(), QByteArray("\x1b[3;4R"));
    emu.feed("\x1b[?6n");
    QCOMPARE(replySpy.at(1).at(0).toByteArray(), QByteArray("\x1b[?3;4R"));
    emu.feed("\x1b[5n");
    QCOMPARE(replySpy.at(2).at(0).toByteArray(), QByteArray("\x1b[0n"));
    emu.feed("\x1b[c");
    QVERIFY(replySpy.at(3).at(0).toByteArray().startsWith("\x1b[?"));
    emu.feed("\x1b[>c");
    QVERIFY(replySpy.at(4).at(0).toByteArray().startsWith("\x1b[>"));
    emu.feed("\x1b[18t");
    QCOMPARE(replySpy.at(5).at(0).toByteArray(), QByteArray("\x1b[8;5;20t"));

    // Origin mode changes cursor position reports.
    emu.feed("\x1b[2;4r\x1b[?6h\x1b[1;1H\x1b[6n");
    QCOMPARE(replySpy.at(6).at(0).toByteArray(), QByteArray("\x1b[1;1R"));
    QCOMPARE(emu.cursorY(), 1);
    emu.feed("\x1b[3G\x1b[99d");
    QCOMPARE(emu.cursorX(), 2);
    QCOMPARE(emu.cursorY(), 3); // origin-relative row is clipped to the scroll region
    emu.feed("\x1b[?6l");
}

void TestTerminalEmulator::decLineDrawing()
{
    TerminalEmulator emu;
    emu.resize(10, 2);
    emu.feed("\x1b(0lqk\x1b(Bok");
    const Row &row = emu.screenRow(0);
    QCOMPARE(emu.cellGlyph(row.cells[0]), QStringLiteral("\u250c"));
    QCOMPARE(emu.cellGlyph(row.cells[1]), QStringLiteral("\u2500"));
    QCOMPARE(emu.cellGlyph(row.cells[2]), QStringLiteral("\u2510"));
    QCOMPARE(emu.cellGlyph(row.cells[3]), QStringLiteral("o"));
    QCOMPARE(emu.cellGlyph(row.cells[4]), QStringLiteral("k"));
    QCOMPARE(row.cells[4].width(), 1);
}

void TestTerminalEmulator::cursorStyleAndModes()
{
    TerminalEmulator emu;
    QVERIFY(emu.cursorVisible());
    QVERIFY(!emu.bracketedPasteMode());
    QVERIFY(!emu.applicationCursorKeys());
    emu.feed("\x1b[?25l\x1b[?2004h\x1b[?1h\x1b[?1002h\x1b[?1006h\x1b[?1004h");
    QVERIFY(!emu.cursorVisible());
    QVERIFY(emu.bracketedPasteMode());
    QVERIFY(emu.applicationCursorKeys());
    QCOMPARE(emu.mouseTrackingMode(), 1002);
    QVERIFY(emu.sgrMouseMode());
    QVERIFY(emu.focusEventsMode());
    emu.feed("\x1b[?1002l\x1b[?1006l\x1b[?1004l");
    QCOMPARE(emu.mouseTrackingMode(), 0);
    QVERIFY(!emu.sgrMouseMode());
    QVERIFY(!emu.focusEventsMode());

    QVERIFY(!emu.hasApplicationCursorStyle());
    emu.feed("\x1b[5 q");
    QVERIFY(emu.hasApplicationCursorStyle());
    QCOMPARE(emu.applicationCursorStyle(), CursorStyle::Bar);
    QVERIFY(emu.cursorBlinkSetByApp());
    QVERIFY(emu.applicationCursorBlink());
    emu.feed("\x1b[2 q");
    QCOMPARE(emu.applicationCursorStyle(), CursorStyle::Block);
    QVERIFY(!emu.applicationCursorBlink());
    emu.feed("\x1b[0 q");
    QVERIFY(!emu.hasApplicationCursorStyle());

    emu.feed("\x1b[?25h\x1b[?2004l\x1b[?1l");
    QVERIFY(emu.cursorVisible());
    QVERIFY(!emu.bracketedPasteMode());
    QVERIFY(!emu.applicationCursorKeys());
}

void TestTerminalEmulator::resizeKeepsContentAndClampsCursor()
{
    TerminalEmulator emu;
    emu.resize(10, 4);
    emu.feed("0123456789\r\nabcdefghij\x1b[4;9H");
    emu.resize(5, 2);
    QCOMPARE(rowText(emu, 0), QStringLiteral("01234"));
    QCOMPARE(rowText(emu, 1), QStringLiteral("abcde"));
    QCOMPARE(emu.cursorY(), 1);
    QCOMPARE(emu.cursorX(), 4);
    emu.resize(8, 3);
    QCOMPARE(rowText(emu, 0), QStringLiteral("01234"));
    QCOMPARE(rowText(emu, 1), QStringLiteral("abcde"));
    QCOMPARE(emu.cursorY(), 1);
}

void TestTerminalEmulator::wideCharacterOverwrite()
{
    TerminalEmulator emu;
    emu.resize(6, 2);
    emu.feed("\xe4\xb8\xad\xe6\x96\x87"); // 中文
    QCOMPARE(emu.cursorX(), 4);
    // Overwrite the second half of 文 with a narrow character.
    emu.feed("\x1b[1;4HX");
    const Row &row = emu.screenRow(0);
    QCOMPARE(emu.cellGlyph(row.cells[0]), QStringLiteral("中"));
    QCOMPARE(row.cells[1].width(), 0);
    QCOMPARE(row.cells[2].width(), 1);
    QCOMPARE(emu.cellGlyph(row.cells[3]), QStringLiteral("X"));
    QCOMPARE(row.cells[3].width(), 1);
    QVERIFY(row.cells[3].width() != 0);

    // Erasing through the lead of a wide glyph must not leave an orphan.
    emu.feed("\x1b[2J\x1b[1;1H\xe4\xb8\xadX\x1b[1;1H\x1b[1K");
    const Row &row2 = emu.screenRow(0);
    for (const CompactCell &c : row2.cells) {
        QVERIFY(c.width() == 0 || c.width() == 1 || c.width() == 2);
        if (c.width() == 0)
            QVERIFY(emu.cellGlyph(c).isEmpty());
    }
    QVERIFY(row2.cells[0].width() != 0 || emu.cellGlyph(row2.cells[0]) == QStringLiteral(" "));
    QVERIFY(row2.cells[0].width() == 1); // orphan wide lead was turned into a blank
}

void TestTerminalEmulator::clearAndReset()
{
    TerminalEmulator emu;
    emu.resize(10, 3);
    emu.setScrollbackLimit(10);
    emu.feed("line1\r\nline2\r\nline3\r\nline4\x1b]2;Title\x07");
    QCOMPARE(emu.title(), QStringLiteral("Title"));
    QVERIFY(emu.historySize() > 0);
    emu.clearAll();
    QCOMPARE(emu.historySize(), 0);
    QCOMPARE(rowText(emu, 0), QString());
    QCOMPARE(emu.cursorX(), 0);
    QCOMPARE(emu.cursorY(), 0);
    QCOMPARE(emu.title(), QStringLiteral("Title"));

    emu.feed("abc\x1b[?25l\x1b[?2004h\x1b[31mX\x1b]2;Changed\x07");
    emu.softReset();
    QCOMPARE(emu.title(), QStringLiteral("Changed"));
    QVERIFY(emu.cursorVisible());
    QVERIFY(!emu.bracketedPasteMode());
    QCOMPARE(rowText(emu, 0), QStringLiteral("abcX"));
    emu.reset();
    QCOMPARE(emu.title(), QString());
    QCOMPARE(rowText(emu, 0), QString());
    QCOMPARE(emu.cursorX(), 0);

    // RIS via ESC c clears content and title.
    emu.feed("xyz\x1b]2;T\x07\x1b" "c");
    QCOMPARE(emu.title(), QString());
    QCOMPARE(rowText(emu, 0), QString());
    // DECSTR via CSI ! p does not erase the screen.
    emu.feed("keep\x1b[!p");
    QCOMPARE(rowText(emu, 0), QStringLiteral("keep"));
    QVERIFY(emu.cursorVisible());
}

void TestTerminalEmulator::repeatCharacter()
{
    TerminalEmulator emu;
    emu.resize(10, 2);
    emu.feed("-X\x1b[3b");
    QCOMPARE(rowText(emu, 0), QStringLiteral("-XXXX"));
    QCOMPARE(emu.cursorX(), 5);

    emu.feed(QStringLiteral("中").toUtf8());
    emu.feed("\x1b[b");
    QCOMPARE(emu.cellGlyph(emu.screenRow(0).cells.at(7)), QStringLiteral("中"));
    QCOMPARE(emu.screenRow(0).cells.at(7).width(), 2);
    QCOMPARE(emu.screenRow(0).cells.at(8).width(), 0);
}

void TestTerminalEmulator::codepointWidths()
{
    QCOMPARE(TerminalEmulator::codepointWidth('A'), 1);
    QCOMPARE(TerminalEmulator::codepointWidth(0x4e2d), 2);
    QCOMPARE(TerminalEmulator::codepointWidth(0x0301), 0);
    QCOMPARE(TerminalEmulator::codepointWidth(0x200d), 0);
    QCOMPARE(TerminalEmulator::codepointWidth(0x1f600), 2);
    QCOMPARE(TerminalEmulator::codepointWidth(0x09), 0);
}

void TestTerminalEmulator::searchFindsScreenAndHistoryMatches()
{
    TerminalEmulator emu;
    emu.resize(20, 2);
    emu.feed(QByteArrayLiteral("alpha\r\nbeta\r\ngamma\r\n"));
    QVERIFY(emu.historySize() > 0);

    const QVector<TerminalSearchMatch> history =
        findTerminalMatches(emu, QStringLiteral("alpha"), false);
    QCOMPARE(history.size(), 1);
    QVERIFY(history.first().row < emu.historySize());
    QCOMPARE(history.first().startColumn, 0);
    QCOMPARE(history.first().endColumn, 5);

    const QVector<TerminalSearchMatch> screen =
        findTerminalMatches(emu, QStringLiteral("gamma"), false);
    QCOMPARE(screen.size(), 1);
    QVERIFY(screen.first().row >= emu.historySize());

    QCOMPARE(findTerminalMatches(emu, QStringLiteral("GAMMA"), false).size(), 1);
    QCOMPARE(findTerminalMatches(emu, QStringLiteral("GAMMA"), true).size(), 0);
    QVERIFY(findTerminalMatches(emu, QString(), false).isEmpty());
}

void TestTerminalEmulator::searchMapsColumnsAndIgnoresTrailingBlanks()
{
    TerminalEmulator emu;
    emu.resize(20, 4);
    emu.feed(QStringLiteral("中abc   \r\n").toUtf8());

    const QVector<TerminalSearchMatch> wide =
        findTerminalMatches(emu, QStringLiteral("中"), false);
    QCOMPARE(wide.size(), 1);
    QCOMPARE(wide.first().startColumn, 0);
    QCOMPARE(wide.first().endColumn, 2);

    const QVector<TerminalSearchMatch> ascii =
        findTerminalMatches(emu, QStringLiteral("abc"), false);
    QCOMPARE(ascii.size(), 1);
    QCOMPARE(ascii.first().startColumn, 2);
    QCOMPARE(ascii.first().endColumn, 5);

    QVERIFY(findTerminalMatches(emu, QStringLiteral("   "), false).isEmpty());
}

void TestTerminalEmulator::searchAlternateScreenOnly()
{
    TerminalEmulator emu;
    emu.resize(20, 2);
    emu.feed(QByteArrayLiteral("primary needle\r\n"));
    emu.feed(QByteArrayLiteral("\x1b[?1049halt screen target"));

    QVERIFY(emu.isAlternateScreen());
    QVERIFY(findTerminalMatches(emu, QStringLiteral("primary"), false).isEmpty());
    const QVector<TerminalSearchMatch> alt =
        findTerminalMatches(emu, QStringLiteral("target"), false);
    QCOMPARE(alt.size(), 1);
    QCOMPARE(alt.first().row, 0);
}

void TestTerminalEmulator::searchMasksHiddenText()
{
    TerminalEmulator emu;
    emu.resize(30, 2);
    emu.feed(QByteArrayLiteral("\x1b[8msecret\x1b[28m visible"));
    QVERIFY(findTerminalMatches(emu, QStringLiteral("secret"), false).isEmpty());
    const QVector<TerminalSearchMatch> visible =
        findTerminalMatches(emu, QStringLiteral("visible"), false);
    QCOMPARE(visible.size(), 1);
    QCOMPARE(visible.first().startColumn, 7);
}

void TestTerminalEmulator::searchMatchesAcrossSoftWrap()
{
    TerminalEmulator emu;
    emu.resize(4, 4);
    emu.feed(QByteArrayLiteral("abcdef"));
    QVERIFY(emu.screenRow(0).wrapped);

    const QVector<TerminalSearchMatch> spanning =
        findTerminalMatches(emu, QStringLiteral("cdef"), false);
    QCOMPARE(spanning.size(), 1);
    QCOMPARE(spanning.first().row, 0);
    QCOMPARE(spanning.first().startColumn, 2);
    QCOMPARE(spanning.first().endRow, 1);
    QCOMPARE(spanning.first().endColumn, 2);

    const QVector<TerminalSearchMatch> boundary =
        findTerminalMatches(emu, QStringLiteral("cd"), false);
    QCOMPARE(boundary.size(), 1);
    QCOMPARE(boundary.first().row, 0);
    QCOMPARE(boundary.first().startColumn, 2);
    QCOMPARE(boundary.first().endRow, 1);
    QCOMPARE(boundary.first().endColumn, 0);

    TerminalEmulator explicitBreak;
    explicitBreak.resize(4, 4);
    explicitBreak.feed(QByteArrayLiteral("abcd\r\nef"));
    QVERIFY(!explicitBreak.screenRow(0).wrapped);
    QVERIFY(findTerminalMatches(explicitBreak, QStringLiteral("cdef"), false).isEmpty());
    const QVector<TerminalSearchMatch> sameRow =
        findTerminalMatches(explicitBreak, QStringLiteral("cd"), false);
    QCOMPARE(sameRow.size(), 1);
    QCOMPARE(sameRow.first().row, 0);
    QCOMPARE(sameRow.first().endRow, 0);
    QCOMPARE(sameRow.first().endColumn, 4);
}

void TestTerminalEmulator::searchRegexMatchesAndReportsErrors()
{
    TerminalEmulator emu;
    emu.resize(20, 4);
    emu.feed(QByteArrayLiteral("abc123\r\ndef456\r\n"));

    QString error = QStringLiteral("stale");
    const QVector<TerminalSearchMatch> regex =
        findTerminalMatches(emu, QStringLiteral("abc\\d+"), false, true, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(regex.size(), 1);
    QCOMPARE(regex.first().startColumn, 0);
    QCOMPARE(regex.first().endColumn, 6);

    const QVector<TerminalSearchMatch> caseMismatch =
        findTerminalMatches(emu, QStringLiteral("ABC\\d+"), true, true, &error);
    QVERIFY(error.isEmpty());
    QCOMPARE(caseMismatch.size(), 0);

    error.clear();
    const QVector<TerminalSearchMatch> invalid =
        findTerminalMatches(emu, QStringLiteral("["), false, true, &error);
    QVERIFY(invalid.isEmpty());
    QVERIFY(!error.isEmpty());
    QVERIFY(findTerminalMatches(emu, QStringLiteral("^"), false, true).isEmpty());

    TerminalEmulator wrapped;
    wrapped.resize(4, 3);
    wrapped.feed(QByteArrayLiteral("abcdef"));
    const QVector<TerminalSearchMatch> cross =
        findTerminalMatches(wrapped, QStringLiteral("c.e"), false, true);
    QCOMPARE(cross.size(), 1);
    QCOMPARE(cross.first().row, 0);
    QCOMPARE(cross.first().startColumn, 2);
    QCOMPARE(cross.first().endRow, 1);
    QCOMPARE(cross.first().endColumn, 1);
}

void TestTerminalEmulator::searchRegexRejectsHighRiskPatterns()
{
    TerminalEmulator emu;
    emu.resize(40, 4);
    emu.feed(QByteArrayLiteral("aaaaaaaaaaaaaaaaaaaa\r\nabcabc\r\nabc123"));

    const QStringList risky = {
        QStringLiteral("(a+)+$"),
        QStringLiteral("(a*)*"),
        QStringLiteral("((a+))+"),
        QStringLiteral("(a|aa)+"),
        QStringLiteral("(a)\\1"),
        QStringLiteral("(a){1001}"),
        QStringLiteral("(?R)"),
        QStringLiteral("(?x)(a+) +"),
        QStringLiteral("(?x)(a+)#)\n+"),
        QStringLiteral("(?x)(a+)\n+"),
        QStringLiteral("(?>(a+)+)"),
        QStringLiteral("(?|(a+)+)"),
        QStringLiteral("(a)(?>\\1)"),
        QStringLiteral("(a)(?|\\1)"),
        QStringLiteral("(?>a{1001})"),
        QStringLiteral("(?|a{1001})"),
        QStringLiteral("(?&r)"),
        QStringLiteral("(?P>r)"),
        QStringLiteral("(?+1)"),
        QStringLiteral("(?-1)"),
        QStringLiteral("(a)\\g1"),
        QStringLiteral("(a)\\g-1"),
        QStringLiteral("(?<n>a)\\k{n}"),
        QStringLiteral("(*NO_AUTO_POSSESS)"),
        QStringLiteral("(a+)(?#c)+"),
        QStringLiteral("(a+)\\Q\\E+"),
        QStringLiteral("(a+)\\E+"),
        QStringLiteral(".*.*.*x"),
        QStringLiteral("a+a+a+b"),
        QStringLiteral("\\w+\\w+\\w+!"),
        QStringLiteral(".*(?#c).*(?#d).*x"),
        QString(513, QLatin1Char('a')),
    };
    for (const QString &pattern : risky) {
        QString error;
        const QVector<TerminalSearchMatch> matches =
            findTerminalMatches(emu, pattern, false, true, &error);
        QVERIFY2(matches.isEmpty(), qPrintable(pattern));
        QVERIFY2(!error.isEmpty(), qPrintable(pattern));
    }

    QString error;
    const QVector<TerminalSearchMatch> grouped =
        findTerminalMatches(emu, QStringLiteral("(abc)+"), false, true, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(grouped.size(), 2);

    const QVector<TerminalSearchMatch> bounded =
        findTerminalMatches(emu, QStringLiteral("\\d{2,3}"), false, true, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(bounded.size(), 1);
    QCOMPARE(bounded.first().endColumn, 6);

    const QVector<TerminalSearchMatch> literal =
        findTerminalMatches(emu, QStringLiteral("\\Q(a+)+\\E"), false, true, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY(literal.isEmpty());

    const QStringList allowed = {
        QStringLiteral("(?i:abc)"),
        QStringLiteral("(?-i:abc)"),
        QStringLiteral("(?<=a)b"),
        QStringLiteral("(?<name>abc)"),
        QStringLiteral("(?>abc)"),
        QStringLiteral("(?|abc)"),
        QStringLiteral("(a){20}"),
    };
    for (const QString &pattern : allowed) {
        error.clear();
        const QVector<TerminalSearchMatch> matches =
            findTerminalMatches(emu, pattern, false, true, &error);
        QVERIFY2(error.isEmpty(), qPrintable(pattern + QStringLiteral(": ") + error));
        QVERIFY2(!matches.isEmpty(), qPrintable(pattern));
    }
    error.clear();
    QVERIFY(findTerminalMatches(emu, QStringLiteral("(a){1000}"), false, true, &error)
                .isEmpty());
    QVERIFY2(error.isEmpty(), qPrintable(error));

    error.clear();
    QVERIFY(findTerminalMatches(emu, QStringLiteral("foo.*bar.*baz"), false, true, &error)
                .isEmpty());
    QVERIFY2(error.isEmpty(), qPrintable(error));

    error.clear();
    QCOMPARE(findTerminalMatches(emu, QStringLiteral("\\s*\\w+\\s+\\d+\\s*"), false, true, &error)
                 .size(),
             0);
    QVERIFY2(error.isEmpty(), qPrintable(error));
}

void TestTerminalEmulator::searchSnapshotAndCancellation()
{
    TerminalEmulator emu;
    emu.resize(20, 2);
    emu.feed(QByteArrayLiteral("alpha\r\nbeta\r\n"));

    const TerminalSearchBuffer buffer = snapshotTerminalSearchBuffer(emu);
    const QVector<TerminalSearchMatch> snapshotMatches =
        findTerminalMatches(buffer, QStringLiteral("alpha"), false);
    const QVector<TerminalSearchMatch> liveMatches =
        findTerminalMatches(emu, QStringLiteral("alpha"), false);
    QCOMPARE(snapshotMatches.size(), 1);
    QCOMPARE(snapshotMatches.first().row, liveMatches.first().row);
    QCOMPARE(snapshotMatches.first().startColumn, liveMatches.first().startColumn);
    QCOMPARE(snapshotMatches.first().endColumn, liveMatches.first().endColumn);

    emu.feed(QByteArrayLiteral("gamma\r\n"));
    QVERIFY(findTerminalMatches(emu, QStringLiteral("gamma"), false).size() == 1);
    QVERIFY(findTerminalMatches(buffer, QStringLiteral("gamma"), false).isEmpty());

    std::atomic<bool> cancel{true};
    QString error;
    QVERIFY(findTerminalMatches(buffer, QStringLiteral("alpha"), false, false,
                                &error, &cancel).isEmpty());
}

void TestTerminalEmulator::synchronizedOutputMode()
{
    TerminalEmulator emu;
    QVERIFY(!emu.synchronizedOutput());
    emu.feed("\x1b[?2026h");
    QVERIFY(emu.synchronizedOutput());
    emu.feed("\x1b[?2026l");
    QVERIFY(!emu.synchronizedOutput());
    emu.feed("\x1b[?2026h");
    QVERIFY(emu.synchronizedOutput());
    emu.feed("\x1b[!p");
    QVERIFY(!emu.synchronizedOutput());
    emu.feed("\x1b[?2026h");
    QVERIFY(emu.synchronizedOutput());
    emu.reset();
    QVERIFY(!emu.synchronizedOutput());
}

void TestTerminalEmulator::urlDetection()
{
    TerminalEmulator multi;
    multi.resize(80, 4);
    multi.feed("visit https://example.com/a and https://example.org/b\r\n");
    const TerminalLinkLine line = terminalLinksInLine(multi, 0);
    QCOMPARE(line.startRow, 0);
    QCOMPARE(line.endRow, 0);
    QCOMPARE(line.links.size(), 2);
    QVERIFY(line.links.at(0).url.toString().startsWith(QStringLiteral("https://example.com/a")));
    QVERIFY(line.links.at(1).url.toString().startsWith(QStringLiteral("https://example.org/b")));
    QVERIFY(terminalLinkContains(line.links.at(0), 0, 6));
    QVERIFY(!terminalLinkContains(line.links.at(0), 0, 3));
    QVERIFY(!terminalLinkContains(line.links.at(0), 0, line.links.at(0).endColumn));

    TerminalEmulator emu;
    emu.resize(40, 5);
    emu.feed("see (https://example.com/a_(b)?q=1).");
    const QString text = rowText(emu, 0);
    const int start = text.indexOf(QStringLiteral("https"));
    QVERIFY(start >= 0);
    const QString expected = QStringLiteral("https://example.com/a_(b)?q=1");
    const TerminalLinkLine invalidLine = terminalLinksInLine(emu, 99);
    QCOMPARE(invalidLine.startRow, -1);
    QCOMPARE(invalidLine.endRow, -1);
    QVERIFY(invalidLine.links.isEmpty());
    const TerminalLinkMatch link = terminalLinkAt(emu, 0, start + 3);
    QCOMPARE(link.url.toString(), expected);
    QCOMPARE(link.startRow, 0);
    QCOMPARE(link.startColumn, start);
    QCOMPARE(link.endRow, 0);
    QCOMPARE(link.endColumn, start + expected.size());
    QVERIFY(terminalUrlAt(emu, 0, start - 1).isEmpty());
    const int wrapper = text.indexOf(QStringLiteral(")."), start);
    QVERIFY(wrapper >= 0);
    QVERIFY(terminalUrlAt(emu, 0, wrapper).isEmpty());
    QVERIFY(terminalUrlAt(emu, 0, text.size() - 1).isEmpty());
    QVERIFY(terminalUrlAt(emu, 1, 0).isEmpty());

    TerminalEmulator wrapped;
    wrapped.resize(14, 3);
    wrapped.feed("http://example.com/verylongpath");
    const TerminalLinkMatch wrappedLink = terminalLinkAt(wrapped, 1, 0);
    QCOMPARE(wrappedLink.startRow, 0);
    QCOMPARE(wrappedLink.startColumn, 0);
    QVERIFY(wrappedLink.endRow > 0);
    const TerminalLinkLine wrappedLine = terminalLinksInLine(wrapped, 1);
    QCOMPARE(wrappedLine.startRow, 0);
    QVERIFY(wrappedLine.endRow > 0);
    QCOMPARE(wrappedLine.links.size(), 1);
    QVERIFY(terminalLinkContains(wrappedLine.links.first(), 1, 0));
    QCOMPARE(terminalUrlAt(wrapped, 0, 2).toString(),
             QStringLiteral("http://example.com/verylongpath"));
    QCOMPARE(terminalUrlAt(wrapped, 1, 0).toString(),
             QStringLiteral("http://example.com/verylongpath"));

    TerminalEmulator www;
    www.resize(40, 3);
    www.feed("visit www.baidu.com now");
    const QString wwwText = rowText(www, 0);
    const int wwwStart = wwwText.indexOf(QStringLiteral("www."));
    QVERIFY(wwwStart >= 0);
    const TerminalLinkMatch wwwLink = terminalLinkAt(www, 0, wwwStart + 4);
    QCOMPARE(wwwLink.url.toString(), QStringLiteral("http://www.baidu.com"));
    QCOMPARE(wwwLink.startColumn, wwwStart);
    QCOMPARE(wwwLink.endColumn, wwwStart + QStringLiteral("www.baidu.com").size());

    TerminalEmulator plain;
    plain.resize(60, 3);
    plain.feed("example.com mailto:user@example.com");
    QVERIFY(terminalUrlAt(plain, 0, 2).isEmpty());
}

void TestTerminalEmulator::inputEncoderKeyAndMouse()
{
    auto encode = [](int key, Qt::KeyboardModifiers modifiers,
                     const QString &text, bool appCursor = false) {
        const QKeyEvent event(QEvent::KeyPress, key, modifiers, text);
        return TerminalInputEncoder::encodeKey(&event, appCursor);
    };

    QCOMPARE(encode(Qt::Key_Up, Qt::NoModifier, QString()),
             QByteArrayLiteral("\x1b[A"));
    QCOMPARE(encode(Qt::Key_Up, Qt::NoModifier, QString(), true),
             QByteArrayLiteral("\x1bOA"));
    QCOMPARE(TerminalInputEncoder::encodeKey(nullptr, false), QByteArray());
    QCOMPARE(encode(Qt::Key_Tab, Qt::ShiftModifier, QString()),
             QByteArrayLiteral("\x1b[Z"));
    QCOMPARE(encode(Qt::Key_F5, Qt::NoModifier, QString()),
             QByteArrayLiteral("\x1b[15~"));
    QCOMPARE(encode(Qt::Key_Return, Qt::NoModifier, QString()),
             QByteArrayLiteral("\r"));
    QCOMPARE(encode(Qt::Key_Return, Qt::AltModifier, QString()),
             QByteArrayLiteral("\x1b\r"));

#ifdef Q_OS_MACOS
    const Qt::KeyboardModifiers ctrl = Qt::MetaModifier;
#else
    const Qt::KeyboardModifiers ctrl = Qt::ControlModifier;
#endif
    QCOMPARE(encode(Qt::Key_C, ctrl, QStringLiteral("c")),
             QByteArrayLiteral("\x03"));
    QCOMPARE(encode(Qt::Key_C, ctrl | Qt::AltModifier, QStringLiteral("c")),
             QByteArrayLiteral("\x1b\x03"));
    QCOMPARE(encode(Qt::Key_X, Qt::AltModifier, QStringLiteral("x")),
             QByteArrayLiteral("\x1bx"));
    QCOMPARE(encode(Qt::Key_X, Qt::NoModifier, QStringLiteral("x")),
             QByteArrayLiteral("x"));
    // On macOS ControlModifier is the Command modifier; command shortcuts are
    // left for the widget/shortcut layer.
#ifdef Q_OS_MACOS
    QVERIFY(encode(Qt::Key_C, Qt::ControlModifier, QStringLiteral("c")).isEmpty());
#endif

    QCOMPARE(TerminalInputEncoder::encodeMouse(0, 5, 3, true, false, Qt::NoModifier,
                                               true, 80, 24),
             QByteArrayLiteral("\x1b[<0;6;4M"));
    QCOMPARE(TerminalInputEncoder::encodeMouse(0, 5, 3, false, false, Qt::NoModifier,
                                               true, 80, 24),
             QByteArrayLiteral("\x1b[<0;6;4m"));
    QCOMPARE(TerminalInputEncoder::encodeMouse(0, 0, 0, true, false, Qt::ShiftModifier,
                                               true, 10, 10),
             QByteArrayLiteral("\x1b[<4;1;1M"));
    QCOMPARE(TerminalInputEncoder::encodeMouse(0, 5, 3, true, false, Qt::NoModifier,
                                               false, 80, 24),
             QByteArrayLiteral("\x1b[M\x20\x26\x24"));
    QCOMPARE(TerminalInputEncoder::encodeMouse(0, 5, 3, false, false, Qt::NoModifier,
                                               false, 80, 24),
             QByteArrayLiteral("\x1b[M\x23\x26\x24"));
    QVERIFY(TerminalInputEncoder::encodeMouse(0, 0, 0, true, false, Qt::NoModifier,
                                              true, 0, 24).isEmpty());
    QVERIFY(TerminalInputEncoder::encodeMouse(0, 0, 0, true, false, Qt::NoModifier,
                                              true, 80, 0).isEmpty());
    QVERIFY(TerminalInputEncoder::encodeMouse(0, 250, 0, true, false, Qt::NoModifier,
                                              false, 300, 300).isEmpty());
}


void TestTerminalEmulator::osc8Hyperlinks()
{
    TerminalEmulator emu;
    emu.resize(60, 4);
    emu.feed("\x1b]8;;https://example.com/docs\x07" "Docs\x1b]8;;\x07 "
             "plain https://auto.example/path");
    const TerminalLinkMatch explicitLink = terminalLinkAt(emu, 0, 1);
    QCOMPARE(explicitLink.url.toString(),
             QStringLiteral("https://example.com/docs"));
    QCOMPARE(explicitLink.startRow, 0);
    QCOMPARE(explicitLink.startColumn, 0);
    QCOMPARE(explicitLink.endRow, 0);
    QCOMPARE(explicitLink.endColumn, 4);
    QVERIFY(terminalUrlAt(emu, 0, 4).isEmpty());
    QCOMPARE(terminalUrlAt(emu, 0, 12).toString(),
             QStringLiteral("https://auto.example/path"));

    // ST-terminated OSC 8 link spanning a soft-wrapped logical line.
    TerminalEmulator wrapped;
    wrapped.resize(5, 4);
    wrapped.feed("\x1b]8;;https://example.org/wrap\x1b\\abcdefghij\x1b]8;;\x1b\\");
    const TerminalLinkLine wrappedLine = terminalLinksInLine(wrapped, 0);
    QCOMPARE(wrappedLine.links.size(), 1);
    const TerminalLinkMatch wrappedLink = wrappedLine.links.first();
    QCOMPARE(wrappedLink.url.toString(), QStringLiteral("https://example.org/wrap"));
    QCOMPARE(wrappedLink.startRow, 0);
    QCOMPARE(wrappedLink.startColumn, 0);
    QCOMPARE(wrappedLink.endRow, 1);
    QCOMPARE(wrappedLink.endColumn, 5);
    QVERIFY(terminalLinkContains(terminalLinkAt(wrapped, 1, 2), 1, 2));
    QCOMPARE(terminalLinkAt(wrapped, 1, 2).url.toString(),
             QStringLiteral("https://example.org/wrap"));

    // An explicit OSC 8 target overrides the visible URL text.
    TerminalEmulator override;
    override.resize(60, 2);
    override.feed("\x1b]8;;https://target.example/secret\x07"
                  "https://display.example\x1b]8;;\x07");
    QCOMPARE(terminalUrlAt(override, 0, 3).toString(),
             QStringLiteral("https://target.example/secret"));

    // Link state does not leak across erase or screen switches.
    TerminalEmulator alt;
    alt.resize(30, 2);
    alt.feed("\x1b]8;;https://main.example\x07" "A");
    QCOMPARE(terminalUrlAt(alt, 0, 0).toString(),
             QStringLiteral("https://main.example"));
    alt.feed("\x1b[2K");
    QVERIFY(terminalUrlAt(alt, 0, 0).isEmpty());
    alt.feed("\x1b[1;1H\x1b]8;;https://main.example\x07" "A\x1b[?1049h" "B");
    QVERIFY(terminalUrlAt(alt, 0, 0).isEmpty());

    // Only safe URL schemes are accepted; other schemes are rejected.
    const auto linkForUri = [](const QByteArray &uri) {
        TerminalEmulator e;
        e.resize(40, 2);
        e.feed(QByteArrayLiteral("\x1b]8;;") + uri
               + QByteArrayLiteral("\x07") + "x" + QByteArrayLiteral("\x1b]8;;\x07"));
        return terminalUrlAt(e, 0, 0);
    };
    QCOMPARE(linkForUri("http://example.com/a").toString(),
             QStringLiteral("http://example.com/a"));
    QCOMPARE(linkForUri("https://example.com/a").toString(),
             QStringLiteral("https://example.com/a"));
    QCOMPARE(linkForUri("ftp://example.com/a").toString(),
             QStringLiteral("ftp://example.com/a"));
    QCOMPARE(linkForUri("mailto:user@example.com").toString(),
             QStringLiteral("mailto:user@example.com"));
    QVERIFY(linkForUri("file:///etc/passwd").isEmpty());
    QVERIFY(linkForUri("smb://server/share").isEmpty());
    QVERIFY(linkForUri("x-scheme-handler/evil").isEmpty());
    QVERIFY(linkForUri("javascript:alert(1)").isEmpty());
    QVERIFY(isAllowedTerminalLinkScheme(QUrl(QStringLiteral("https://example.com"))));
    QVERIFY(!isAllowedTerminalLinkScheme(QUrl(QStringLiteral("file:///tmp/x"))));

    // The OSC 8 id= parameter keeps same-URI links distinct.
    TerminalEmulator ids;
    ids.resize(20, 2);
    ids.feed(QByteArrayLiteral("\x1b]8;id=first;https://same.example\x07") + "A"
             + QByteArrayLiteral("\x1b]8;id=second;https://same.example\x07") + "B"
             + QByteArrayLiteral("\x1b]8;;\x07"));
    const TerminalLinkLine idLine = terminalLinksInLine(ids, 0);
    QCOMPARE(idLine.links.size(), 2);
    QCOMPARE(idLine.links.at(0).startColumn, 0);
    QCOMPARE(idLine.links.at(0).endColumn, 1);
    QCOMPARE(idLine.links.at(1).startColumn, 1);
    QCOMPARE(idLine.links.at(1).endColumn, 2);
    QVERIFY(idLine.links.at(0).hyperlinkId != 0);
    QVERIFY(idLine.links.at(0).hyperlinkId != idLine.links.at(1).hyperlinkId);

    TerminalEmulator splitIds;
    splitIds.resize(4, 3);
    splitIds.feed(QByteArrayLiteral("\x1b]8;id=a;https://same.example\x07") + "abcd"
                  + QByteArrayLiteral("\x1b]8;id=b;https://same.example\x07") + "ef"
                  + QByteArrayLiteral("\x1b]8;;\x07"));
    const TerminalLinkLine splitLine = terminalLinksInLine(splitIds, 0);
    QCOMPARE(splitLine.links.size(), 2);
    QCOMPARE(splitLine.links.at(0).endRow, 0);
    QCOMPARE(splitLine.links.at(0).endColumn, 4);
    QCOMPARE(splitLine.links.at(1).startRow, 1);
    QCOMPARE(splitLine.links.at(1).startColumn, 0);

    // Same link id across a wide-character wrap stays one logical link.
    TerminalEmulator wide;
    wide.resize(5, 3);
    wide.feed(QByteArrayLiteral("\x1b]8;;https://wide.example\x07")
              + QStringLiteral("abcd中").toUtf8()
              + QByteArrayLiteral("\x1b]8;;\x07"));
    QVERIFY(wide.screenRow(0).wrapped);
    const TerminalLinkLine wideLine = terminalLinksInLine(wide, 0);
    QCOMPARE(wideLine.links.size(), 1);
    QCOMPARE(wideLine.links.first().startRow, 0);
    QCOMPARE(wideLine.links.first().startColumn, 0);
    QCOMPARE(wideLine.links.first().endRow, 1);
    QCOMPARE(wideLine.links.first().endColumn, 2);
    QCOMPARE(terminalLinkAt(wide, 1, 0).url.toString(),
             QStringLiteral("https://wide.example"));

    // Hyperlinks survive scrolling into history.
    TerminalEmulator history;
    history.resize(12, 2);
    history.feed(QByteArrayLiteral("\x1b]8;;https://scroll.example\x07") + "old"
                 + QByteArrayLiteral("\x1b]8;;\x07") + "\r\nline2\r\nline3");
    QVERIFY(history.historySize() >= 1);
    QCOMPARE(terminalUrlAt(history, 0, 0).toString(),
             QStringLiteral("https://scroll.example"));

    // Exceeding the hyperlink table cap recycles unreferenced entries.
    TerminalEmulator recycled;
    recycled.resize(10, 2);
    recycled.setScrollbackLimit(2);
    for (int i = 0; i < 4300; ++i) {
        recycled.feed(QByteArrayLiteral("\x1b]8;;https://recycle.example/")
                      + QByteArray::number(i) + QByteArrayLiteral("\x07") + "x");
    }
    recycled.feed(QByteArrayLiteral("\x1b]8;;\x07"));
    const int bottomGlobalRow = recycled.historySize() + recycled.rows() - 1;
    QCOMPARE(terminalLinkAt(recycled, bottomGlobalRow, 9).url.toString(),
             QStringLiteral("https://recycle.example/4299"));

    // Long title/directory payloads are ignored while valid ones still apply.
    TerminalEmulator bounded;
    bounded.feed("\x1b]2;Small\x07");
    bounded.feed("\x1b]7;/small\x07");
    QCOMPARE(bounded.title(), QStringLiteral("Small"));
    QCOMPARE(bounded.currentDirectory(), QStringLiteral("/small"));
    bounded.feed(QByteArrayLiteral("\x1b]2;") + QByteArray(5000, 'b')
                 + QByteArrayLiteral("\x07"));
    bounded.feed(QByteArrayLiteral("\x1b]7;/") + QByteArray(5000, 'c')
                 + QByteArrayLiteral("\x07"));
    QCOMPARE(bounded.title(), QStringLiteral("Small"));
    QCOMPARE(bounded.currentDirectory(), QStringLiteral("/small"));

    TerminalEmulator invalid;
    invalid.resize(20, 2);
    invalid.feed(QByteArrayLiteral("\x1b]8;;not a uri\x07x\x1b]8;;\x07"));
    QVERIFY(terminalUrlAt(invalid, 0, 0).isEmpty());
}

void TestTerminalEmulator::osc52ClipboardWrites()
{
    TerminalEmulator emu;
    QSignalSpy spy(&emu, &TerminalEmulator::clipboardWriteRequested);
    const QByteArray encoded =
        QStringLiteral("hello 世界").toUtf8().toBase64();

    emu.feed(QByteArrayLiteral("\x1b]52;c;") + encoded + '\x07');
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.takeFirst().at(0).toString(), QStringLiteral("hello 世界"));

    // ST terminator, empty selector, and unpadded base64.
    const QByteArray shortBase64 = QByteArrayLiteral("aGk=");
    emu.feed(QByteArrayLiteral("\x1b]52;;aGk\x1b\\"));
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.takeFirst().at(0).toString(), QStringLiteral("hi"));
    QVERIFY(shortBase64.startsWith("aGk"));

    // Queries, invalid selectors/base64, and oversized payloads are ignored.
    emu.feed(QByteArrayLiteral("\x1b]52;c;?\x07"));
    emu.feed(QByteArrayLiteral("\x1b]52;x;YQ==\x07"));
    emu.feed(QByteArrayLiteral("\x1b]52;c;not*base64\x07"));
    emu.feed(QByteArrayLiteral("\x1b]52;c;YQ=\x07"));
    emu.feed(QByteArrayLiteral("\x1b]52;c;YQ== \x07"));
    const QByteArray huge(100 * 1024, 'A');
    emu.feed(QByteArrayLiteral("\x1b]52;c;") + huge + '\x07');
    QCOMPARE(spy.count(), 0);

    // An empty payload requests clearing the clipboard.
    emu.feed(QByteArrayLiteral("\x1b]52;c;\x07"));
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.takeFirst().at(0).toString(), QString());
}

void TestTerminalEmulator::kittyKeyboardProtocol()
{
    TerminalEmulator emu;
    QSignalSpy replies(&emu, &TerminalEmulator::replyGenerated);

    emu.feed("\x1b[?u");
    QCOMPARE(replies.count(), 1);
    QCOMPARE(replies.takeFirst().at(0).toByteArray(),
             QByteArrayLiteral("\x1b[?0u"));

    emu.feed("\x1b[=5u");
    QCOMPARE(emu.kittyKeyboardFlags(), 5);
    emu.feed("\x1b[=8;2u");
    QCOMPARE(emu.kittyKeyboardFlags(), 13);
    emu.feed("\x1b[=4;3u");
    QCOMPARE(emu.kittyKeyboardFlags(), 9);
    emu.feed("\x1b[=63u");
    QCOMPARE(emu.kittyKeyboardFlags(), 31);
    emu.feed("\x1b[=32u");
    QCOMPARE(emu.kittyKeyboardFlags(), 0);

    emu.feed("\x1b[>1u");
    QCOMPARE(emu.kittyKeyboardFlags(), 1);
    emu.feed("\x1b[>4u");
    QCOMPARE(emu.kittyKeyboardFlags(), 4);
    emu.feed("\x1b[<u");
    QCOMPARE(emu.kittyKeyboardFlags(), 1);
    emu.feed("\x1b[<2u");
    QCOMPARE(emu.kittyKeyboardFlags(), 0);

    // Popping a pushed frame restores the flags that were active at push time.
    emu.feed("\x1b[=8u");
    emu.feed("\x1b[>1u");
    QCOMPARE(emu.kittyKeyboardFlags(), 1);
    emu.feed("\x1b[<u");
    QCOMPARE(emu.kittyKeyboardFlags(), 8);
    emu.feed("\x1b[?u");
    QCOMPARE(replies.takeFirst().at(0).toByteArray(),
             QByteArrayLiteral("\x1b[?8u"));

    // Main and alternate screens keep independent keyboard mode stacks.
    emu.feed("\x1b[=1u");
    emu.feed("\x1b[?1049h");
    QCOMPARE(emu.kittyKeyboardFlags(), 0);
    emu.feed("\x1b[=4u");
    emu.feed("\x1b[>2u");
    QCOMPARE(emu.kittyKeyboardFlags(), 2);
    emu.feed("\x1b[?1049l");
    QCOMPARE(emu.kittyKeyboardFlags(), 1);
    emu.feed("\x1b[?1049h");
    QCOMPARE(emu.kittyKeyboardFlags(), 2);
    emu.feed("\x1b[<u");
    QCOMPARE(emu.kittyKeyboardFlags(), 4);
    emu.feed("\x1b[?1049l");
    QCOMPARE(emu.kittyKeyboardFlags(), 1);

    // Stack depth is bounded.
    emu.feed("\x1b[=0u");
    for (int i = 0; i < 80; ++i)
        emu.feed("\x1b[>1u");
    QCOMPARE(emu.kittyKeyboardFlags(), 1);
    for (int i = 0; i < 80; ++i)
        emu.feed("\x1b[<u");
    QCOMPARE(emu.kittyKeyboardFlags(), 0);

    emu.feed("\x1b[=1u");
    emu.reset();
    QCOMPARE(emu.kittyKeyboardFlags(), 0);
}

void TestTerminalEmulator::kittyKeyboardEncoding()
{
#ifdef Q_OS_MACOS
    const Qt::KeyboardModifiers ctrl = Qt::MetaModifier;
#else
    const Qt::KeyboardModifiers ctrl = Qt::ControlModifier;
#endif
    auto encode = [](int key, Qt::KeyboardModifiers modifiers, const QString &text,
                     int flags, bool appCursor, bool release, bool repeat) {
        const QKeyEvent event(release ? QEvent::KeyRelease : QEvent::KeyPress,
                              key, modifiers, text);
        return TerminalInputEncoder::encodeKey(&event, appCursor, flags, release,
                                               repeat);
    };

    // Disambiguate escape codes (flag 1).
    QCOMPARE(encode(Qt::Key_Escape, Qt::NoModifier, QStringLiteral("\x1b"), 1,
                    false, false, false),
             QByteArrayLiteral("\x1b[27u"));
    QCOMPARE(encode(Qt::Key_C, ctrl, QStringLiteral("\x03"), 1,
                    false, false, false),
             QByteArrayLiteral("\x1b[99;5u"));
    QCOMPARE(encode(Qt::Key_X, Qt::AltModifier, QStringLiteral("x"), 1,
                    false, false, false),
             QByteArrayLiteral("\x1b[120;3u"));
    QCOMPARE(encode(Qt::Key_A, Qt::ShiftModifier, QStringLiteral("A"), 1,
                    false, false, false),
             QByteArrayLiteral("A"));
    QCOMPARE(encode(Qt::Key_A, Qt::NoModifier, QStringLiteral("a"), 1,
                    false, false, false),
             QByteArrayLiteral("a"));
    QCOMPARE(encode(Qt::Key_Up, Qt::NoModifier, QString(), 1,
                    false, false, false),
             QByteArrayLiteral("\x1b[A"));
    QCOMPARE(encode(Qt::Key_Up, Qt::ShiftModifier, QString(), 1,
                    false, false, false),
             QByteArrayLiteral("\x1b[1;2A"));
    QCOMPARE(encode(Qt::Key_Up, Qt::NoModifier, QString(), 1,
                    true, false, false),
             QByteArrayLiteral("\x1bOA"));
    QCOMPARE(encode(Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r"), 1,
                    false, false, false),
             QByteArrayLiteral("\r"));
    QCOMPARE(encode(Qt::Key_Return, ctrl, QStringLiteral("\r"), 1,
                    false, false, false),
             QByteArrayLiteral("\x1b[13;5u"));
    QCOMPARE(encode(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"), 1,
                    false, false, false),
             QByteArrayLiteral("\t"));
    QCOMPARE(encode(Qt::Key_Backtab, Qt::ShiftModifier, QString(), 1,
                    false, false, false),
             QByteArrayLiteral("\x1b[Z"));
    QCOMPARE(encode(Qt::Key_Tab, Qt::ShiftModifier, QStringLiteral("\t"), 1,
                    false, false, false),
             QByteArrayLiteral("\x1b[Z"));
    QCOMPARE(encode(Qt::Key_Tab, ctrl, QStringLiteral("\t"), 1,
                    false, false, false),
             QByteArrayLiteral("\x1b[9;5u"));
    QCOMPARE(encode(Qt::Key_Backspace, Qt::NoModifier, QStringLiteral("\b"), 1,
                    false, false, false),
             QByteArrayLiteral("\x7f"));
    QCOMPARE(encode(Qt::Key_Backspace, ctrl, QStringLiteral("\b"), 1,
                    false, false, false),
             QByteArrayLiteral("\x1b[127;5u"));
    QCOMPARE(encode(Qt::Key_F5, Qt::NoModifier, QString(), 1,
                    false, false, false),
             QByteArrayLiteral("\x1b[15~"));
    QCOMPARE(encode(Qt::Key_F5, Qt::ShiftModifier, QString(), 1,
                    false, false, false),
             QByteArrayLiteral("\x1b[15;2~"));

    // Report all keys as escape codes (flag 8).
    QCOMPARE(encode(Qt::Key_A, Qt::NoModifier, QStringLiteral("a"), 8,
                    false, false, false),
             QByteArrayLiteral("\x1b[97u"));
    QCOMPARE(encode(Qt::Key_A, Qt::ShiftModifier, QStringLiteral("A"), 8,
                    false, false, false),
             QByteArrayLiteral("\x1b[97;2u"));
    QCOMPARE(encode(Qt::Key_Up, Qt::NoModifier, QString(), 8,
                    false, false, false),
             QByteArrayLiteral("\x1b[1;1A"));
    QCOMPARE(encode(Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r"), 8,
                    false, false, false),
             QByteArrayLiteral("\x1b[13u"));
    QCOMPARE(encode(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"), 8,
                    false, false, false),
             QByteArrayLiteral("\x1b[9u"));
    QCOMPARE(encode(Qt::Key_Backspace, Qt::NoModifier, QStringLiteral("\b"), 8,
                    false, false, false),
             QByteArrayLiteral("\x1b[127u"));
    QCOMPARE(encode(Qt::Key_CapsLock, Qt::NoModifier, QString(), 8,
                    false, false, false),
             QByteArrayLiteral("\x1b[57358u"));

    // Event types (flag 2): repeat = 2, release = 3.
    QCOMPARE(encode(Qt::Key_Up, Qt::NoModifier, QString(), 1 | 2,
                    false, false, false),
             QByteArrayLiteral("\x1b[A"));
    QCOMPARE(encode(Qt::Key_Up, Qt::NoModifier, QString(), 1 | 2,
                    false, false, true),
             QByteArrayLiteral("\x1b[1;1:2A"));
    QCOMPARE(encode(Qt::Key_Up, Qt::NoModifier, QString(), 1 | 2,
                    false, true, false),
             QByteArrayLiteral("\x1b[1;1:3A"));
    QCOMPARE(encode(Qt::Key_Escape, Qt::NoModifier, QStringLiteral("\x1b"), 1 | 2,
                    false, true, false),
             QByteArrayLiteral("\x1b[27;1:3u"));
    QVERIFY(encode(Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r"), 1 | 2,
                   false, true, false).isEmpty());
    QCOMPARE(encode(Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r"), 8 | 2,
                    false, true, false),
             QByteArrayLiteral("\x1b[13;1:3u"));
    QCOMPARE(encode(Qt::Key_A, Qt::NoModifier, QStringLiteral("a"), 8 | 2,
                    false, false, true),
             QByteArrayLiteral("\x1b[97;1:2u"));
    QCOMPARE(encode(Qt::Key_A, Qt::NoModifier, QStringLiteral("a"), 8 | 2,
                    false, true, false),
             QByteArrayLiteral("\x1b[97;1:3u"));
    QCOMPARE(encode(Qt::Key_Return, ctrl, QStringLiteral("\r"), 1 | 2,
                    false, true, false),
             QByteArrayLiteral("\x1b[13;5:3u"));
    QCOMPARE(encode(Qt::Key_Tab, ctrl, QStringLiteral("\t"), 1 | 2,
                    false, true, false),
             QByteArrayLiteral("\x1b[9;5:3u"));
    QCOMPARE(encode(Qt::Key_Backspace, Qt::AltModifier, QStringLiteral("\b"), 1 | 2,
                    false, true, false),
             QByteArrayLiteral("\x1b[127;3:3u"));

    // Alternate keys (flag 4) and associated text (flag 16).
    QCOMPARE(encode(Qt::Key_A, ctrl | Qt::ShiftModifier,
                    QStringLiteral("A"), 1 | 4, false, false, false),
             QByteArrayLiteral("\x1b[97:65;6u"));
    QCOMPARE(encode(Qt::Key_A, Qt::ShiftModifier, QStringLiteral("A"), 8 | 16,
                    false, false, false),
             QByteArrayLiteral("\x1b[97;2;65u"));

    // Without protocol flags legacy encoding is unchanged.
    QCOMPARE(encode(Qt::Key_Escape, Qt::NoModifier, QStringLiteral("\x1b"), 0,
                    false, false, false),
             QByteArrayLiteral("\x1b"));
    QCOMPARE(encode(Qt::Key_C, ctrl, QStringLiteral("c"), 0,
                    false, false, false),
             QByteArrayLiteral("\x03"));
}

void TestTerminalEmulator::stickyCommandHistoryTracksTrimAndFilters()
{
    TerminalCommandHistory history;
    history.record(5, QStringLiteral("user@host:~$ cat src/ui/SftpPanel.cpp"));
    history.record(40, QStringLiteral("user@host:~$ "));
    history.record(41, QStringLiteral("root@host:/#"));
    history.record(42, QStringLiteral("[sudo] password for user: secret"));
    history.record(43, QStringLiteral("Enter passphrase for key: abc"));
    history.record(44, QStringLiteral("密码：123456"));
    history.record(50, QStringLiteral("user@host:~$ ls -la /var/log"));

    QCOMPARE(history.size(), 2);
    QVERIFY(history.activeForTopRow(5) == nullptr);
    QVERIFY(history.activeForTopRow(6) != nullptr);
    QCOMPARE(history.activeForTopRow(6)->globalRow, 5);
    QCOMPARE(history.activeForTopRow(50)->globalRow, 5);
    QCOMPARE(history.activeForTopRow(51)->globalRow, 50);

    QCOMPARE(TerminalCommandHistory::extractCommandText(
                 QStringLiteral("user@host:~$ cat src/ui/SftpPanel.cpp")),
             QStringLiteral("cat src/ui/SftpPanel.cpp"));
    QCOMPARE(TerminalCommandHistory::extractCommandText(
                 QStringLiteral("echo hello")),
             QStringLiteral("echo hello"));

    history.trimFront(10);
    QCOMPARE(history.size(), 1);
    QCOMPARE(history.activeForTopRow(41)->globalRow, 40);

    for (int i = 0; i < 80; ++i)
        history.record(100 + i, QStringLiteral("user@host:~$ echo %1").arg(i));
    QCOMPARE(history.size(), TerminalCommandHistory::kMaxEntries);
    QCOMPARE(history.activeForTopRow(200)->text,
             QStringLiteral("user@host:~$ echo 79"));

    history.clear();
    QVERIFY(history.isEmpty());
}

QTEST_GUILESS_MAIN(TestTerminalEmulator)
#include "test_terminalemulator.moc"
