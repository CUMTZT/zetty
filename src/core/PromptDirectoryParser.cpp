#include "core/PromptDirectoryParser.h"

#include "core/TerminalEmulator.h"

#include <QRegularExpression>

namespace zerminal {

namespace {

QString logicalScreenRowText(const TerminalEmulator &emulator, int row, int *startRowOut)
{
    const int totalRows = emulator.rows();
    if (totalRows <= 0 || row < 0 || row >= totalRows) {
        if (startRowOut)
            *startRowOut = -1;
        return QString();
    }
    int startRow = row;
    int walkedBack = 0;
    while (startRow > 0 && walkedBack < 8
           && emulator.screenRow(startRow - 1).wrapped) {
        --startRow;
        ++walkedBack;
    }
    if (startRowOut)
        *startRowOut = startRow;
    QString text;
    int walkedForward = 0;
    for (int r = startRow; r < totalRows && walkedForward < 16; ++r, ++walkedForward) {
        const Row &line = emulator.screenRow(r);
        const QVector<QString> *pooledGlyphs = &emulator.glyphPool().pooledGlyphs();
        for (const CompactCell &cell : line.cells) {
            if (cell.width() == 0)
                continue;
            if (cell.rawGlyph() == 0)
                text.append(QLatin1Char(' '));
            else
                cell.appendGlyphTo(&text, pooledGlyphs);
        }
        if (!line.wrapped)
            break;
    }
    while (!text.isEmpty() && text.at(text.size() - 1).isSpace())
        text.chop(1);
    return text;
}

bool isValidPromptDirectory(const QString &dir)
{
    if (dir.isEmpty() || dir.size() > 1024)
        return false;
    if (dir != QLatin1String("~") && !dir.startsWith(QLatin1String("~/"))
        && !dir.startsWith(QLatin1Char('/'))) {
        return false;
    }
    if (dir.contains(QLatin1String("://")) || dir == QLatin1String("...")
        || dir.startsWith(QLatin1String(".../")) || dir.startsWith(QChar(0x2026))) {
        return false;
    }
    for (const QChar ch : dir) {
        if (ch.unicode() < 0x20 || ch.unicode() == 0x7f)
            return false;
    }
    return true;
}

} // namespace

namespace PromptDirectoryParser {

QString extractFromLine(const QString &line, bool allowHeaderOnly)
{
    QString s = line.trimmed();
    if (s.isEmpty() || s.size() > 1024)
        return QString();
    static const QRegularExpression venvPrefix(
        QStringLiteral("^(?:\\([^()\\r\\n]{1,64}\\)\\s+)+"));
    s.remove(venvPrefix);
    static const QRegularExpression bracketedPrompt(QStringLiteral(
        "^\\[[^\\s@:\\[\\]/]+@[^\\s:\\[\\]/]+\\s+(~(?:/[^\\]\\r\\n]*?)?|/[^\\]\\r\\n]*?)\\]"
        "\\s?[#$%\\x{276F}>](?:\\s|$)"));
    static const QRegularExpression colonPrompt(QStringLiteral(
        "^[^\\s@:\\[\\]/]+@[^\\s:\\[\\]/]+:(~(?:/.*?)?|/.*?)\\s?[#$%\\x{276F}>](?:\\s|$)"));
    static const QRegularExpression spacedPrompt(QStringLiteral(
        "^[^\\s@:\\[\\]/]+@[^\\s:\\[\\]/]+\\s+(~(?:/.*?)?|/.*?)\\s+[#$%\\x{276F}>](?:\\s|$)"));
    static const QRegularExpression headerBracketed(QStringLiteral(
        "^\\[[^\\s@:\\[\\]/]+@[^\\s:\\[\\]/]+(?::|\\s+)(~(?:/[^\\]\\r\\n]*)?|/[^\\]\\r\\n]*)\\]$"));
    static const QRegularExpression headerPlain(QStringLiteral(
        "^[^\\s@:\\[\\]/]+@[^\\s:\\[\\]/]+(?::|\\s+)(~(?:/.*)?|/.*)$"));

    QRegularExpressionMatch match = bracketedPrompt.match(s);
    if (!match.hasMatch())
        match = colonPrompt.match(s);
    if (!match.hasMatch())
        match = spacedPrompt.match(s);
    if (!match.hasMatch() && allowHeaderOnly) {
        match = headerBracketed.match(s);
        if (!match.hasMatch())
            match = headerPlain.match(s);
    }
    if (!match.hasMatch())
        return QString();
    const QString candidate = match.captured(1).trimmed();
    return isValidPromptDirectory(candidate) ? candidate : QString();
}

QString parse(const TerminalEmulator &emulator)
{
    if (emulator.isAlternateScreen() || emulator.rows() <= 0)
        return QString();
    int startRow = -1;
    const QString currentLine =
        logicalScreenRowText(emulator, emulator.cursorY(), &startRow);
    const QString direct = extractFromLine(currentLine, false);
    if (!direct.isEmpty())
        return direct;
    static const QRegularExpression barePromptLine(
        QStringLiteral("^(?:\\([^()\\r\\n]{1,64}\\)\\s+)?[#$%\\x{276F}>](?:\\s|$)"));
    if (startRow > 0 && barePromptLine.match(currentLine.trimmed()).hasMatch()) {
        const QString headerLine = logicalScreenRowText(emulator, startRow - 1, nullptr);
        return extractFromLine(headerLine, true);
    }
    return QString();
}

} // namespace PromptDirectoryParser

} // namespace zerminal
