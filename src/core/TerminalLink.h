#pragma once

#include <QUrl>
#include <QVector>

namespace zerminal {

class TerminalEmulator;

/// Only these schemes may be opened directly from terminal links.  Explicit
/// OSC 8 hyperlinks are accepted only for this whitelist so a remote program
/// cannot trigger local files or arbitrary protocol handlers on click.
inline bool isAllowedTerminalLinkScheme(const QUrl &url)
{
    if (!url.isValid() || url.scheme().isEmpty())
        return false;
    const QString scheme = url.scheme().toLower();
    return scheme == QLatin1String("http") || scheme == QLatin1String("https")
        || scheme == QLatin1String("ftp") || scheme == QLatin1String("mailto");
}

/// A matched URL and its cell range.  startRow/startColumn are inclusive;
/// endRow/endColumn are exclusive.  Rows use the terminal's global row space.
struct TerminalLinkMatch {
    QUrl url;
    int startRow = 0;
    int startColumn = 0;
    int endRow = 0;
    int endColumn = 0;
    /// Non-zero when the link came from an OSC 8 cell hyperlink.
    quint32 hyperlinkId = 0;
};

inline bool terminalLinkContains(const TerminalLinkMatch &link, int row, int column)
{
    if (link.url.isEmpty() || row < link.startRow || row > link.endRow)
        return false;
    if (row == link.startRow && column < link.startColumn)
        return false;
    if (row == link.endRow && column >= link.endColumn)
        return false;
    return true;
}

/// All URL matches found in the soft-wrapped logical line containing row.
/// Scanning once per logical line lets hover tracking reuse the result while
/// the pointer moves across cells of the same line.
struct TerminalLinkLine {
    int startRow = -1;
    int endRow = -1;
    bool contextTruncated = false;
    QVector<TerminalLinkMatch> links;
};

TerminalLinkLine terminalLinksInLine(const TerminalEmulator &emulator, int row,
                                     int maxContextRows = 20);

TerminalLinkMatch terminalLinkAt(const TerminalEmulator &emulator, int row,
                                 int column);

/// Returns the http/https/ftp URL covering the given global terminal cell.
/// Soft-wrapped rows are joined into one logical line, trailing sentence
/// punctuation is excluded unless it belongs to a balanced URL, and bare
/// `www.` links are prefixed with http://.
inline QUrl terminalUrlAt(const TerminalEmulator &emulator, int row, int column)
{
    return terminalLinkAt(emulator, row, column).url;
}

} // namespace zerminal
