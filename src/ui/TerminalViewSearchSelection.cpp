#include "ui/TerminalView.h"
#include "ui/TerminalViewInternal.h"
#include "core/QtCompat.h"

#include "core/BuiltinSshBackend.h"
#include "core/PromptDirectoryParser.h"
#include "core/PtyProcess.h"
#include "core/TerminalEmulator.h"
#include "core/TerminalLink.h"
#include "core/TerminalTextExtractor.h"
#include "ui/IconPainter.h"
#include "ui/LocalFileDrop.h"
#include "ui/ShortcutUtils.h"
#include "ui/TerminalFont.h"
#include "ui/Theme.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDragEnterEvent>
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
#include <QWheelEvent>
#include <memory>
#include <QtConcurrent>
#include <QFutureWatcher>

#include <algorithm>
#include <cmath>
#include <utility>

namespace zerminal {

using namespace terminal_view;

namespace {
constexpr int kAsyncSearchRowThreshold = 256;
}

bool TerminalView::selectionContains(int globalRow, int col) const
{
    return selection_.contains(globalRow, col);
}

void TerminalView::clearSelection()
{
    if (selection_.clear())
        update();
}

void TerminalView::trimSelection(int rows)
{
    if (rows <= 0 || (!selection_.isActive() && !selection_.isDragging()))
        return;
    selection_.trimTop(rows);
    update();
}

QPoint TerminalView::cellAt(const QPointF &pos) const
{
    if (cols_ < 1 || rows_ < 1)
        return QPoint(0, 0);
    const int col = static_cast<int>(std::floor((pos.x() - kPadLeft) / fonts_.cellWidth()));
    const int row = static_cast<int>(std::floor((pos.y() - kPadTop) / fonts_.cellHeight()));
    return QPoint(qBound(0, col, cols_ - 1), qBound(0, row, rows_ - 1));
}

void TerminalView::updateHoveredLink(const QPointF &pos)
{
    QPoint cell(-1, -1);
    if (pos.x() >= kPadLeft && pos.y() >= kPadTop
        && pos.x() < kPadLeft + cols_ * fonts_.cellWidth()
        && pos.y() < kPadTop + rows_ * fonts_.cellHeight()) {
        cell = cellAt(pos);
    }
    if (cell == hoveredLinkCell_)
        return;
    hoveredLinkCell_ = cell;
    TerminalLinkMatch link;
    if (cell.x() >= 0) {
        const int globalRow = globalRowForViewportRow(cell.y());
        const bool cacheValid = !hoveredLinkLineTruncated_
            && globalRow >= hoveredLinkLineStart_
            && globalRow <= hoveredLinkLineEnd_;
        if (!cacheValid) {
            TerminalLinkLine line = terminalLinksInLine(*emulator_, globalRow);
            hoveredLinkLineStart_ = line.startRow;
            hoveredLinkLineEnd_ = line.endRow;
            hoveredLinkLineTruncated_ = line.contextTruncated;
            hoveredLinkLineLinks_ = std::move(line.links);
        }
        for (const TerminalLinkMatch &candidate : hoveredLinkLineLinks_) {
            if (terminalLinkContains(candidate, globalRow, cell.x())) {
                link = candidate;
                break;
            }
        }
    }
    const bool same = link.url == hoveredLink_.url
        && link.startRow == hoveredLink_.startRow
        && link.startColumn == hoveredLink_.startColumn
        && link.endRow == hoveredLink_.endRow
        && link.endColumn == hoveredLink_.endColumn;
    if (same)
        return;
    hoveredLink_ = link;
    setCursor(link.url.isEmpty() ? Qt::IBeamCursor : Qt::PointingHandCursor);
    update();
}

void TerminalView::clearHoveredLink()
{
    hoveredLinkCell_ = QPoint(-1, -1);
    hoveredLinkLineStart_ = -1;
    hoveredLinkLineEnd_ = -1;
    hoveredLinkLineTruncated_ = false;
    hoveredLinkLineLinks_.clear();
    if (hoveredLink_.url.isEmpty())
        return;
    hoveredLink_ = TerminalLinkMatch();
    setCursor(Qt::IBeamCursor);
    update();
}

void TerminalView::updateSelectionTo(const QPoint &cell)
{
    if (!selection_.isDragging())
        return;
    selection_.extendDrag(QPoint(cell.x(), globalRowForViewportRow(cell.y())));
    update();
}

void TerminalView::selectWordAt(const QPoint &cell)
{
    const Row *line = lineForViewportRow(cell.y());
    if (!line || cell.x() < 0 || cell.x() >= cols_ || line->cells.size() != cols_)
        return;
    const QVector<QString> *pooledGlyphs = &emulator_->glyphPool().pooledGlyphs();
    const int cls = cellWordClass(line->cells.at(cell.x()), pooledGlyphs);
    int left = cell.x();
    int right = cell.x();
    if (cls == 2) {
        while (left > 0 && cellWordClass(line->cells.at(left - 1), pooledGlyphs) == 2)
            --left;
        while (right + 1 < cols_
               && cellWordClass(line->cells.at(right + 1), pooledGlyphs) == 2) {
            ++right;
        }
    }
    const int selectionRow = globalRowForViewportRow(cell.y());
    selection_.setActiveRange(QPoint(left, selectionRow), QPoint(right, selectionRow));
    update();
}

QString TerminalView::selectionText() const
{
    if (!selection_.isActive())
        return QString();
    const auto range = selection_.normalizedRange();
    const QPoint start = range.first;
    const QPoint end = range.second;
    QString result;
    for (int row = start.y(); row <= end.y(); ++row) {
        const Row *line = lineForGlobalRow(row);
        if (!line || line->cells.isEmpty())
            continue;
        const int from = row == start.y() ? qBound(0, start.x(), cols_ - 1) : 0;
        const int to = row == end.y() ? qBound(0, end.x(), cols_ - 1) : cols_ - 1;
        QString lineText;
        TerminalTextRowOptions options;
        options.columns = cols_;
        options.row = row;
        options.firstColumn = from;
        options.lastColumnInclusive = to;
        options.pooledGlyphs = &emulator_->glyphPool().pooledGlyphs();
        appendTerminalRowText(*line, &lineText, nullptr, nullptr, options);
        while (lineText.endsWith(QLatin1Char(' ')))
            lineText.chop(1);
        result.append(lineText);
        if (row < end.y()) {
            if (!line->wrapped)
                result.append(QLatin1Char('\n'));
        }
    }
    return result;
}

bool TerminalView::hasNonWhitespaceSelection() const
{
    if (!selection_.isActive())
        return false;
    const auto range = selection_.normalizedRange();
    const QPoint start = range.first;
    const QPoint end = range.second;
    for (int row = start.y(); row <= end.y(); ++row) {
        const Row *line = lineForGlobalRow(row);
        if (!line || line->cells.isEmpty())
            continue;
        const int from = row == start.y() ? qBound(0, start.x(), cols_ - 1) : 0;
        const int to = row == end.y() ? qBound(0, end.x(), cols_ - 1) : cols_ - 1;
        QString lineText;
        TerminalTextRowOptions options;
        options.columns = cols_;
        options.row = row;
        options.firstColumn = from;
        options.lastColumnInclusive = to;
        options.pooledGlyphs = &emulator_->glyphPool().pooledGlyphs();
        appendTerminalRowText(*line, &lineText, nullptr, nullptr, options);
        for (const QChar ch : lineText) {
            if (!ch.isSpace())
                return true;
        }
    }
    return false;
}

void TerminalView::copySelection()
{
    if (!selection_.isActive())
        return;
    const QString text = selectionText();
    if (!text.isEmpty()) {
        QClipboard *clipboard = QApplication::clipboard();
        if (clipboard)
            clipboard->setText(text);
        return;
    }
    // A whitespace-only selection clears the clipboard text.
    if (QClipboard *clipboard = QApplication::clipboard())
        clipboard->setText(text);
}

void TerminalView::selectAll()
{
    if (cols_ < 1 || rows_ < 1)
        return;
    selection_.setActiveRange(QPoint(0, globalRowForViewportRow(0)),
                              QPoint(cols_ - 1, globalRowForViewportRow(rows_ - 1)));
    update();
}

void TerminalView::clearScrollback()
{
    cancelSearchJob();
    searchPendingNavigation_ = SearchPendingNavigation::None;
    searchRefreshPending_ = false;
    emulator_->clearScrollback();
    clearStickyCommands();
    setScrollOffset(0);
    clearSelection();
}

void TerminalView::setSearchText(const QString &text, bool caseSensitive, bool useRegex)
{
    searchText_ = text;
    searchCaseSensitive_ = caseSensitive;
    searchRegex_ = useRegex;
    searchDirty_ = false;
    searchRefreshPending_ = false;
    searchPendingNavigation_ = SearchPendingNavigation::None;
    if (searchRefreshTimer_)
        searchRefreshTimer_->stop();
    if (searchText_.isEmpty()) {
        cancelSearchJob();
        searchMatches_.clear();
        searchSegments_.clear();
        currentSearchMatch_ = -1;
        if (!searchError_.isEmpty()) {
            searchError_.clear();
            emit searchErrorChanged(searchError_);
        }
        emitSearchResults();
        update();
        return;
    }
    refreshSearchMatches(true, true);
}

void TerminalView::clearSearch()
{
    cancelSearchJob();
    searchRefreshPending_ = false;
    searchPendingNavigation_ = SearchPendingNavigation::None;
    searchText_.clear();
    searchMatches_.clear();
    searchSegments_.clear();
    searchRegex_ = false;
    currentSearchMatch_ = -1;
    searchDirty_ = false;
    if (searchRefreshTimer_)
        searchRefreshTimer_->stop();
    if (!searchError_.isEmpty()) {
        searchError_.clear();
        emit searchErrorChanged(searchError_);
    }
    emitSearchResults();
    update();
}

void TerminalView::findNextMatch()
{
    if (searchText_.isEmpty())
        return;
    if (searchDirty_) {
        if (searchRefreshTimer_)
            searchRefreshTimer_->stop();
        if (searchWatcher_) {
            searchPendingNavigation_ = SearchPendingNavigation::Next;
            return;
        }
        if (searchRequiresBackgroundScan()) {
            startAsyncSearch(false, false);
            searchPendingNavigation_ = SearchPendingNavigation::Next;
            return;
        }
        refreshSearchMatches(false, false);
    }
    if (searchMatches_.isEmpty()) {
        emitSearchResults();
        return;
    }
    const int count = static_cast<int>(searchMatches_.size());
    if (currentSearchMatch_ < 0)
        currentSearchMatch_ = initialSearchMatchIndex();
    else
        currentSearchMatch_ = (currentSearchMatch_ + 1) % count;
    ensureSearchMatchVisible(currentSearchMatch_);
    emitSearchResults();
    update();
}

void TerminalView::findPreviousMatch()
{
    if (searchText_.isEmpty())
        return;
    if (searchDirty_) {
        if (searchRefreshTimer_)
            searchRefreshTimer_->stop();
        if (searchWatcher_) {
            searchPendingNavigation_ = SearchPendingNavigation::Previous;
            return;
        }
        if (searchRequiresBackgroundScan()) {
            startAsyncSearch(false, false);
            searchPendingNavigation_ = SearchPendingNavigation::Previous;
            return;
        }
        refreshSearchMatches(false, false);
    }
    if (searchMatches_.isEmpty()) {
        emitSearchResults();
        return;
    }
    const int count = static_cast<int>(searchMatches_.size());
    if (currentSearchMatch_ < 0)
        currentSearchMatch_ = initialSearchMatchIndex();
    else
        currentSearchMatch_ = (currentSearchMatch_ - 1 + count) % count;
    ensureSearchMatchVisible(currentSearchMatch_);
    emitSearchResults();
    update();
}

bool TerminalView::searchRequiresBackgroundScan() const
{
    if (!emulator_)
        return false;
    const int totalRows = emulator_->isAlternateScreen()
        ? emulator_->rows()
        : emulator_->historySize() + emulator_->rows();
    return totalRows > kAsyncSearchRowThreshold;
}

void TerminalView::cancelSearchJob()
{
    ++searchGeneration_;
    if (searchCancel_) {
        searchCancel_->store(true, std::memory_order_relaxed);
        searchCancel_.reset();
    }
    if (searchWatcher_) {
        searchWatcher_->disconnect(this);
        searchWatcher_ = nullptr;
    }
}

void TerminalView::startAsyncSearch(bool initial, bool reveal)
{
    cancelSearchJob();
    searchRefreshPending_ = false;
    const int oldIndex = currentSearchMatch_;
    const int oldCount = static_cast<int>(searchMatches_.size());
    TerminalSearchMatch previous;
    if (oldIndex >= 0 && oldIndex < oldCount)
        previous = searchMatches_.at(oldIndex);

    auto cancel = std::make_shared<std::atomic<bool>>(false);
    searchCancel_ = cancel;
    const quint64 generation = searchGeneration_;
    const QString needle = searchText_;
    const bool caseSensitive = searchCaseSensitive_;
    const bool useRegex = searchRegex_;
    TerminalSearchBuffer buffer = snapshotTerminalSearchBuffer(*emulator_);

    auto *watcher = new QFutureWatcher<SearchJobResult>(this);
    searchWatcher_ = watcher;
    connect(watcher, &QFutureWatcherBase::finished, watcher, &QObject::deleteLater);
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, generation, initial, reveal, oldIndex, previous]() {
        if (generation != searchGeneration_ || watcher != searchWatcher_)
            return;
        searchWatcher_ = nullptr;
        searchCancel_.reset();
        const SearchJobResult result = watcher->result();
        applySearchMatches(result.matches, result.error, initial, reveal,
                           oldIndex, previous);
        if (searchRefreshPending_) {
            searchRefreshPending_ = false;
            const bool carryInitial = initial && result.matches.isEmpty();
            refreshSearchMatches(carryInitial, carryInitial && reveal);
            return;
        }
        const SearchPendingNavigation nav = searchPendingNavigation_;
        searchPendingNavigation_ = SearchPendingNavigation::None;
        if (nav == SearchPendingNavigation::Next)
            findNextMatch();
        else if (nav == SearchPendingNavigation::Previous)
            findPreviousMatch();
    });
    watcher->setFuture(QtConcurrent::run(
        [buffer = std::move(buffer), needle, caseSensitive, useRegex, cancel]() {
            SearchJobResult result;
            result.matches = findTerminalMatches(buffer, needle, caseSensitive,
                                                 useRegex, &result.error,
                                                 cancel.get());
            return result;
        }));
    searchDirty_ = true;
}

void TerminalView::applySearchMatches(const QVector<TerminalSearchMatch> &matches,
                                      const QString &error, bool initial, bool reveal,
                                      int oldIndex, const TerminalSearchMatch &previous)
{
    searchMatches_ = matches;
    if (searchError_ != error) {
        searchError_ = error;
        emit searchErrorChanged(searchError_);
    }
    if (searchMatches_.isEmpty()) {
        currentSearchMatch_ = -1;
    } else if (initial) {
        currentSearchMatch_ = initialSearchMatchIndex();
        if (reveal && currentSearchMatch_ >= 0)
            ensureSearchMatchVisible(currentSearchMatch_);
    } else if (oldIndex < 0) {
        currentSearchMatch_ = initialSearchMatchIndex();
    } else {
        const int count = static_cast<int>(searchMatches_.size());
        int restored = -1;
        if (oldIndex >= 0) {
            for (int i = 0; i < count; ++i) {
                if (searchMatches_.at(i).row == previous.row
                    && searchMatches_.at(i).startColumn == previous.startColumn
                    && searchMatches_.at(i).endRow == previous.endRow
                    && searchMatches_.at(i).endColumn == previous.endColumn) {
                    restored = i;
                    break;
                }
            }
        }
        currentSearchMatch_ = restored >= 0
            ? restored : qBound(0, oldIndex, count - 1);
    }
    rebuildSearchSegments();
    searchDirty_ = false;
    emitSearchResults();
    update();
}

void TerminalView::refreshSearchMatches(bool initial, bool reveal)
{
    if (searchText_.isEmpty()) {
        cancelSearchJob();
        searchPendingNavigation_ = SearchPendingNavigation::None;
        searchRefreshPending_ = false;
        searchMatches_.clear();
        searchSegments_.clear();
        currentSearchMatch_ = -1;
        searchDirty_ = false;
        if (!searchError_.isEmpty()) {
            searchError_.clear();
            emit searchErrorChanged(searchError_);
        }
        emitSearchResults();
        update();
        return;
    }
    if (searchRequiresBackgroundScan()) {
        if (searchWatcher_ && !initial) {
            searchRefreshPending_ = true;
            searchDirty_ = true;
            return;
        }
        searchRefreshPending_ = false;
        startAsyncSearch(initial, reveal);
        return;
    }
    cancelSearchJob();
    searchRefreshPending_ = false;
    const int oldIndex = currentSearchMatch_;
    const int oldCount = static_cast<int>(searchMatches_.size());
    TerminalSearchMatch previous;
    if (oldIndex >= 0 && oldIndex < oldCount)
        previous = searchMatches_.at(oldIndex);

    QString error;
    const QVector<TerminalSearchMatch> matches =
        findTerminalMatches(*emulator_, searchText_, searchCaseSensitive_, searchRegex_, &error);
    applySearchMatches(matches, error, initial, reveal, oldIndex, previous);
    const SearchPendingNavigation nav = searchPendingNavigation_;
    searchPendingNavigation_ = SearchPendingNavigation::None;
    if (nav == SearchPendingNavigation::Next)
        findNextMatch();
    else if (nav == SearchPendingNavigation::Previous)
        findPreviousMatch();
}

int TerminalView::initialSearchMatchIndex() const
{
    if (searchMatches_.isEmpty())
        return -1;
    const int count = static_cast<int>(searchMatches_.size());
    const int top = emulator_->isAlternateScreen()
        ? 0 : qMax(0, emulator_->historySize() - scrollOffset_);
    for (int i = 0; i < count; ++i) {
        if (searchMatches_.at(i).row >= top)
            return i;
    }
    return count - 1;
}

void TerminalView::ensureSearchMatchVisible(int index)
{
    if (index < 0 || index >= static_cast<int>(searchMatches_.size())
        || emulator_->isAlternateScreen()) {
        return;
    }
    const int history = emulator_->historySize();
    const int top = history - scrollOffset_;
    const int bottom = top + rows_ - 1;
    const int row = searchMatches_.at(index).row;
    if (row >= top && row <= bottom)
        return;
    const int targetTop = qBound(0, row - rows_ / 2, history);
    setScrollOffset(history - targetTop);
}

void TerminalView::emitSearchResults()
{
    emit searchResultsChanged(currentSearchMatch_ >= 0 ? currentSearchMatch_ + 1 : 0,
                              static_cast<int>(searchMatches_.size()));
}

void TerminalView::rebuildSearchSegments()
{
    searchSegments_.clear();
    const int columns = qMax(1, cols_);
    for (int i = 0; i < searchMatches_.size(); ++i) {
        const TerminalSearchMatch &match = searchMatches_.at(i);
        if (match.row == match.endRow) {
            if (match.endColumn > match.startColumn) {
                searchSegments_.append(
                    SearchSegment{match.row, match.startColumn, match.endColumn, i});
            }
            continue;
        }
        searchSegments_.append(
            SearchSegment{match.row, match.startColumn, columns, i});
        for (int row = match.row + 1; row < match.endRow; ++row)
            searchSegments_.append(SearchSegment{row, 0, columns, i});
        if (match.endColumn > 0)
            searchSegments_.append(SearchSegment{match.endRow, 0, match.endColumn, i});
    }
    std::sort(searchSegments_.begin(), searchSegments_.end(),
              [](const SearchSegment &left, const SearchSegment &right) {
                  if (left.row != right.row)
                      return left.row < right.row;
                  if (left.startColumn != right.startColumn)
                      return left.startColumn < right.startColumn;
                  if (left.endColumn != right.endColumn)
                      return left.endColumn < right.endColumn;
                  return left.matchIndex < right.matchIndex;
              });
}

void TerminalView::scheduleSearchRefresh()
{
    if (searchText_.isEmpty() || !searchRefreshTimer_)
        return;
    searchDirty_ = true;
    searchRefreshTimer_->start();
}

} // namespace zerminal
