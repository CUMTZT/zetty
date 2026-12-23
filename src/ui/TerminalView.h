#pragma once

#include "core/Models.h"
#include "core/SshPrompt.h"
#include "core/TerminalEmulator.h"
#include "core/TerminalLink.h"
#include "core/TerminalSearch.h"

#include <QElapsedTimer>
#include <QFontMetricsF>
#include <QFutureWatcher>
#include <QPoint>
#include <QMap>
#include <QUrl>
#include <QVector>
#include <QWidget>

#include <atomic>
#include <functional>
#include <memory>

class QFileSystemWatcher;
class QScrollBar;
class QTimer;
class QDragEnterEvent;
class QDragMoveEvent;
class QDropEvent;

namespace zerminal {

class BuiltinSshBackend;
class ITerminalTransport;
class PtyProcess;
class TerminalEmulator;

/// Interactive terminal surface: PTY/libssh2 hosting, VT rendering, selection,
/// clipboard, scrollback, IME input, mouse reporting and context actions.
class TerminalView : public QWidget {
    Q_OBJECT

public:
    enum class State {
        Idle,
        Starting,
        Unknown,
        Running,
        Exited,
        Disconnected,
    };

    using PromptHandler = SshPromptHandler;

    explicit TerminalView(QWidget *parent = nullptr);
    ~TerminalView() override;

    void setPromptHandler(PromptHandler handler) { promptHandler_ = std::move(handler); }

    /// Resets the emulator and launches the requested session.
    bool startSession(const LaunchSpec &spec);
    /// Restores an SSH pane without auto-connecting (layout restore mode).
    void showDisconnected(const LaunchSpec &spec, const QString &reason);
    void stopSession();

    void setSearchText(const QString &text, bool caseSensitive, bool useRegex = false);
    void clearSearch();
    void findNextMatch();
    void findPreviousMatch();
    int searchMatchCount() const { return static_cast<int>(searchMatches_.size()); }
    int currentSearchMatchIndex() const { return currentSearchMatch_; }
    QString searchText() const { return searchText_; }
    bool searchRegexEnabled() const { return searchRegex_; }

    void applyAppearance(const AppearanceSettings &appearance);
    void applyTerminalSettings(const TerminalSettings &settings);
    void setShortcutConfig(const QMap<QString, ShortcutState> &shortcuts);
    /// Defers terminal grid recalculation while a pane is being reparented.
    void setLayoutFrozen(bool frozen);

    State state() const { return state_; }
    bool isSessionActive() const
    {
        return state_ == State::Starting || state_ == State::Unknown
            || state_ == State::Running;
    }
    bool isAlternateScreen() const
    {
        return emulator_ && emulator_->isAlternateScreen();
    }
    bool canChangeRemoteDirectoryInPlace() const;
    /// Writes `cd '<dir>'` into the live shell without reconnecting.
    /// Returns false when the session is not ready or is in an alternate screen.
    bool changeRemoteDirectory(const QString &remoteDirectory);
    /// True while closing this view would terminate a foreground process or
    /// disconnect an active SSH session.
    bool hasRunningProcess() const;
    const LaunchSpec &launchSpec() const { return currentSpec_; }
    QString terminalTitle() const { return terminalTitle_; }
    QString currentDirectory() const
    {
        return emulator_ ? emulator_->currentDirectory() : QString();
    }
    /// Best-effort working directory parsed from the active shell prompt when
    /// the remote shell has not emitted OSC 7 / OSC 1337.
    QString promptDirectory() const;
    QString lastExitMessage() const { return lastExitMessage_; }
    QString connectionStatusText() const { return connectionStatusText_; }
    QString autoReconnectStatus() const { return autoReconnectStatus_; }

    /// Status shown in the pane while the window is waiting to retry an
    /// unexpectedly ended SSH session.  Empty during normal sessions.
    void setAutoReconnectStatus(const QString &text);
    void clearAutoReconnectStatus();

public slots:
    void copySelection();
    void pasteClipboard();
    void selectAll();
    void clearScrollback();
    void focusTerminal();

signals:
    void titleChanged(const QString &title);
    void stateChanged();
    void connectionStatusChanged();
    void searchResultsChanged(int currentMatch, int matchCount);
    void searchErrorChanged(const QString &error);
    void searchRequested();
    /// Emitted once when a remote SSH session has authenticated and is usable.
    void sessionEstablished();
    /// Emitted when a remote SSH backend exits non-zero/abnormally, or ends
    /// before the session became established.  The argument records whether
    /// this session had reached the established state.
    void sessionEndedUnexpectedly(bool wasEstablished);
    void gridResized(int columns, int rows);
    void focusGainedTerminal();
    void splitRequested(Qt::Orientation orientation);
    void sftpRequested();
    void closePaneRequested();
    void reconnectRequested();
    void bell();
    void urlActivated(const QUrl &url);
    void localFilesDropped(const QStringList &files);
    /// A paste or backend write was refused instead of silently losing input.
    void inputRejected(const QString &message);

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    bool focusNextPrevChild(bool next) override;
    void focusInEvent(QFocusEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void inputMethodEvent(QInputMethodEvent *event) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;

private slots:
    void onBackendData(const QByteArray &data);
    void onBackendConnected();
    void onBackendFinished(int exitCode, bool normalExit, const QString &message);
    void onEmulatorContentChanged();
    void onEmulatorTitleChanged(const QString &title);
    void onBlinkTimeout();
    void onScrollBarValueChanged(int value);

private:
    void releaseChannel();
    void markFailure(const QString &message);
    void appendNotice(const QString &message, bool error);
    void checkOpenSshConnectionReady();
    void beginOpenSshReadinessWatch(const QString &path);
    void stopOpenSshReadinessWatch();
    bool isRemoteSsh() const;
    ITerminalTransport *activeTransport() const;
    void markSessionEstablished();

    void updateFontMetrics();
    void recalcGrid();
    void updateScrollBar();
    void updateScrollBarGeometry();
    void updateBlinkState();
    void resetCursorBlink(bool repaint = true);
    void scheduleFrameUpdate();
    void flushPendingFrameUpdate();
    const QFont &cellFont(bool cjk, const CellAttributes &attrs) const;
    const QFontMetricsF &cellFontMetrics(bool cjk, const CellAttributes &attrs) const;
    QRect cursorCellRect() const;
    void scrollToBottom();
    void setScrollOffset(int offset);
    int maxScrollOffset() const;
    struct SearchJobResult {
        QVector<TerminalSearchMatch> matches;
        QString error;
    };
    enum class SearchPendingNavigation {
        None,
        Next,
        Previous,
    };
    bool searchRequiresBackgroundScan() const;
    void cancelSearchJob();
    void startAsyncSearch(bool initial, bool reveal);
    void applySearchMatches(const QVector<TerminalSearchMatch> &matches,
                            const QString &error, bool initial, bool reveal,
                            int oldIndex, const TerminalSearchMatch &previous);
    void refreshSearchMatches(bool initial, bool reveal);
    int initialSearchMatchIndex() const;
    void ensureSearchMatchVisible(int index);
    void emitSearchResults();
    void scheduleSearchRefresh();
    void rebuildSearchSegments();
    int globalRowForViewportRow(int row) const;
    int viewportRowForGlobalRow(int row) const;
    const Row *lineForGlobalRow(int row) const;
    const Row *lineForViewportRow(int row) const;

    void clearSelection();
    void trimSelection(int rows);
    void updateSelectionTo(const QPoint &cell);
    void selectWordAt(const QPoint &cell);
    QPoint cellAt(const QPointF &pos) const;
    QString selectionText() const;
    bool hasNonWhitespaceSelection() const;

    QColor effectiveForeground(const Cell &cell) const;
    QColor effectiveBackground(const Cell &cell) const;
    void visibleColors(const Cell &cell, QColor *fg, QColor *bg) const;
    QColor indexedColor(int index) const;
    bool selectionContains(int globalRow, int col) const;

    void writeRaw(const QByteArray &data, bool terminalReply = false);
    qint64 pendingInputBytes() const
    {
        return static_cast<qint64>(pendingInput_.size() - pendingInputOffset_);
    }
    void consumePendingInput(int bytes);
    void flushPendingInput();
    void clearPendingInput();
    void notifyInputQueueFull();
    void onBuiltinInputBufferChanged(qint64 pendingBytes, qint64 acceptedBytes);
    void onBuiltinInputRejected();
    void sendText(const QString &text);
    void sendPasted(const QString &text);
    void scheduleInitialInput();
    void flushInitialInput();
    void handleKeyPress(QKeyEvent *event);
    QByteArray encodeKey(QKeyEvent *event) const;
    int xtermModifierParam(Qt::KeyboardModifiers modifiers) const;
    bool looksLikeAppMouse(Qt::KeyboardModifiers modifiers) const;
    void updateHoveredLink(const QPointF &pos);
    void clearHoveredLink();
    void updateAppMouse(const QPointF &pos, Qt::MouseButtons buttons, Qt::MouseButton button,
                        bool press, bool release, Qt::KeyboardModifiers modifiers);
    QByteArray encodeMouse(int button, int col, int row, bool press, bool motion,
                           Qt::KeyboardModifiers modifiers) const;
    bool handleClipboardShortcut(QKeyEvent *event);

    TerminalEmulator *emulator_ = nullptr;
    PtyProcess *pty_ = nullptr;
    BuiltinSshBackend *builtin_ = nullptr;
    PromptHandler promptHandler_;
    State state_ = State::Idle;
    LaunchSpec currentSpec_;
    QString terminalTitle_;
    QString lastExitMessage_;
    QString connectionStatusText_;
    QString autoReconnectStatus_;
    QString monitoredControlPath_;
    bool sessionEstablished_ = false;
    bool layoutFrozen_ = false;
    AppearanceSettings appearance_;
    TerminalSettings terminalSettings_;
    QMap<QString, ShortcutState> shortcuts_;

    QFont baseFont_;
    QFont boldFont_;
    QFont italicFont_;
    QFont boldItalicFont_;
    QFont cjkFont_;
    QFont cjkBoldFont_;
    QFont cjkItalicFont_;
    QFont cjkBoldItalicFont_;
    QFontMetricsF baseFontMetrics_{QFont()};
    QFontMetricsF boldFontMetrics_{QFont()};
    QFontMetricsF italicFontMetrics_{QFont()};
    QFontMetricsF boldItalicFontMetrics_{QFont()};
    QFontMetricsF cjkFontMetrics_{QFont()};
    QFontMetricsF cjkBoldFontMetrics_{QFont()};
    QFontMetricsF cjkItalicFontMetrics_{QFont()};
    QFontMetricsF cjkBoldItalicFontMetrics_{QFont()};
    qreal cellWidth_ = 8.5;
    qreal cellHeight_ = 18.0;
    qreal fontAscent_ = 12.0;
    qreal fontLineHeight_ = 16.0;
    qreal fontDescent_ = 4.0;
    bool geometryReady_ = false;
    int cols_ = 80;
    int rows_ = 24;

    QScrollBar *scrollBar_ = nullptr;
    QTimer *blinkTimer_ = nullptr;
    QTimer *frameTimer_ = nullptr;
    QTimer *syncOutputTimer_ = nullptr;
    QTimer *sshReadyTimer_ = nullptr;
    QFileSystemWatcher *sshReadyWatcher_ = nullptr;
    QTimer *searchRefreshTimer_ = nullptr;
    QTimer *initialInputTimer_ = nullptr;
    bool blinkOn_ = true;
    QRect pendingFrameRect_;
    bool pendingFullFrame_ = false;
    QRect lastCursorPaintRect_;
    bool updatingScrollBar_ = false;
    int scrollOffset_ = 0;
    int lastHistorySize_ = 0;
    int lastHistoryTrimmed_ = 0;
    int lastContentReset_ = 0;
    bool lastAltScreen_ = false;
    int wheelRemainder_ = 0;
    QElapsedTimer inputRejectCooldown_;
    QByteArray pendingInput_;
    int pendingInputOffset_ = 0;
    QByteArray initialInput_;
    bool backendOutputSeen_ = false;
    bool backendOutputHasNewline_ = false;
    bool sendingInitialInput_ = false;
    qint64 inFlightInputBytes_ = 0;
    qint64 builtinInputPending_ = 0;
    bool flushingInput_ = false;

    bool selecting_ = false;
    bool hasSelection_ = false;
    // Selection coordinates are stored in the full buffer (scrollback plus
    // screen) row space, so scrolling the viewport does not change what is
    // selected. Paint and hit-testing translate them to viewport rows.
    QPoint selectionAnchor_;
    QPoint selectionHead_;
    QString searchText_;
    bool searchCaseSensitive_ = false;
    bool searchRegex_ = false;
    bool searchDirty_ = false;
    bool searchRefreshPending_ = false;
    QString searchError_;
    QVector<TerminalSearchMatch> searchMatches_;
    struct SearchSegment {
        int row = 0;
        int startColumn = 0;
        int endColumn = 0;
        int matchIndex = 0;
    };
    QVector<SearchSegment> searchSegments_;
    QFutureWatcher<SearchJobResult> *searchWatcher_ = nullptr;
    std::shared_ptr<std::atomic<bool>> searchCancel_;
    quint64 searchGeneration_ = 0;
    SearchPendingNavigation searchPendingNavigation_ = SearchPendingNavigation::None;
    int currentSearchMatch_ = -1;
    int mouseReportButton_ = -1;
    QPoint lastMouseCell_{0, 0};
    QPoint hoveredLinkCell_{-1, -1};
    TerminalLinkMatch hoveredLink_;
    TerminalLinkMatch pressedLink_;
    QString imePreedit_;
};

} // namespace zerminal
