#include "ui/TerminalView.h"
#include "ui/TerminalViewInternal.h"
#include "core/QtCompat.h"

#include "core/BuiltinSshBackend.h"
#include "core/PromptDirectoryParser.h"
#include "core/PtyProcess.h"
#include "core/SshCommandBuilder.h"
#include "core/TerminalEmulator.h"
#include "core/TerminalLink.h"
#include "ui/IconPainter.h"
#include "ui/LocalFileDrop.h"
#include "ui/ShortcutUtils.h"
#include "ui/TerminalFont.h"
#include "ui/Theme.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QFocusEvent>
#include <QFontMetricsF>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QKeySequence>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QScrollBar>
#include <QFileSystemWatcher>
#include <QDir>
#include <QTimer>
#include <QWheelEvent>
#include <QtMath>

#include <algorithm>
#include <cmath>

namespace zerminal {

using namespace terminal_view;

TerminalView::TerminalView(QWidget *parent)
    : QWidget(parent)
{
    setFocusPolicy(Qt::StrongFocus);
    setAcceptDrops(true);
    setMouseTracking(true);
    setAttribute(Qt::WA_InputMethodEnabled, true);
    setCursor(Qt::IBeamCursor);
    setMinimumSize(120, 80);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setAccessibleName(QStringLiteral("终端"));
    setObjectName(QStringLiteral("terminalView"));

    emulator_ = new TerminalEmulator(this);
    appearance_ = AppearanceSettings();
    terminalSettings_ = TerminalSettings();
    updateFontMetrics();
    emulator_->setScrollbackLimit(terminalSettings_.scrollbackLines);
    lastHistoryTrimmed_ = emulator_->historyTrimmedCount();
    lastContentReset_ = emulator_->contentResetCount();
    lastAltScreen_ = emulator_->isAlternateScreen();

    scrollBar_ = new QScrollBar(Qt::Vertical, this);
    scrollBar_->setFocusPolicy(Qt::NoFocus);
    scrollBar_->setSingleStep(3);
    scrollBar_->hide();
    connect(scrollBar_, &QScrollBar::valueChanged, this, &TerminalView::onScrollBarValueChanged);

    blinkTimer_ = new QTimer(this);
    blinkTimer_->setInterval(530);
    connect(blinkTimer_, &QTimer::timeout, this, &TerminalView::onBlinkTimeout);

    frameTimer_ = new QTimer(this);
    frameTimer_->setSingleShot(true);
    frameTimer_->setInterval(16);
    connect(frameTimer_, &QTimer::timeout, this, [this]() {
        if (emulator_ && emulator_->synchronizedOutput())
            return;
        flushPendingFrameUpdate();
    });

    syncOutputTimer_ = new QTimer(this);
    syncOutputTimer_->setSingleShot(true);
    syncOutputTimer_->setInterval(120);
    connect(syncOutputTimer_, &QTimer::timeout, this, [this]() {
        pendingFullFrame_ = true;
        pendingFrameRect_ = QRect();
        flushPendingFrameUpdate();
    });

    sshReadyTimer_ = new QTimer(this);
    sshReadyTimer_->setInterval(250);
    connect(sshReadyTimer_, &QTimer::timeout,
            this, &TerminalView::checkOpenSshConnectionReady);
    sshReadyWatcher_ = new QFileSystemWatcher(this);
    connect(sshReadyWatcher_, &QFileSystemWatcher::fileChanged, this,
            &TerminalView::checkOpenSshConnectionReady);
    connect(sshReadyWatcher_, &QFileSystemWatcher::directoryChanged, this,
            &TerminalView::checkOpenSshConnectionReady);

    searchRefreshTimer_ = new QTimer(this);
    searchRefreshTimer_->setSingleShot(true);
    searchRefreshTimer_->setInterval(120);
    connect(searchRefreshTimer_, &QTimer::timeout, this,
            [this]() { refreshSearchMatches(false, false); });

    initialInputTimer_ = new QTimer(this);
    initialInputTimer_->setSingleShot(true);
    initialInputTimer_->setInterval(200);
    connect(initialInputTimer_, &QTimer::timeout, this,
            &TerminalView::flushInitialInput);

    connect(emulator_, &TerminalEmulator::contentChanged, this,
            &TerminalView::onEmulatorContentChanged);
    connect(emulator_, &TerminalEmulator::titleChanged, this,
            &TerminalView::onEmulatorTitleChanged);
    connect(emulator_, &TerminalEmulator::replyGenerated, this,
            [this](const QByteArray &reply) { writeRaw(reply, true); });
    connect(emulator_, &TerminalEmulator::bell, this, [this]() {
        QApplication::beep();
        emit bell();
    });
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            [this]() { update(); });
}

TerminalView::~TerminalView()
{
    cancelSearchJob();
    if (ITerminalTransport *transport = activeTransport()) {
        if (pty_)
            disconnect(pty_, nullptr, this, nullptr);
        if (builtin_)
            disconnect(builtin_, nullptr, this, nullptr);
        transport->stopTransport();
    }
}

ITerminalTransport *TerminalView::activeTransport() const
{
    if (pty_)
        return pty_;
    if (builtin_)
        return builtin_;
    return nullptr;
}

void TerminalView::updateFontMetrics()
{
    QString family = appearance_.fontFamily.trimmed();
    if (family.isEmpty())
        family = QStringLiteral("JetBrains Mono");
    baseFont_ = QFont(family);
    baseFont_.setPixelSize(qBound(8, appearance_.fontSize, 48));
    baseFont_.setKerning(true);
    baseFont_.setStyleStrategy(terminalFontStyleStrategy());
    boldFont_ = baseFont_;
    boldFont_.setBold(true);
    italicFont_ = baseFont_;
    italicFont_.setItalic(true);
    boldItalicFont_ = baseFont_;
    boldItalicFont_.setBold(true);
    boldItalicFont_.setItalic(true);

    // Qt's CJK fallback glyphs are rasterized noticeably taller than the same
    // font in Chromium/xterm.js at the same pixel size.  Use a slightly smaller
    // fallback for CJK cells so the optical height stays close to Tabby without
    // changing the Latin glyph size.
    const int basePixelSize = baseFont_.pixelSize();
    const int cjkPixelSize = cjkFallbackPixelSize(baseFont_, basePixelSize);
    auto scaledCjkFont = [cjkPixelSize](const QFont &font) {
        QFont scaled = font;
        scaled.setPixelSize(cjkPixelSize);
        return scaled;
    };
    cjkFont_ = scaledCjkFont(baseFont_);
    cjkBoldFont_ = scaledCjkFont(boldFont_);
    cjkItalicFont_ = scaledCjkFont(italicFont_);
    cjkBoldItalicFont_ = scaledCjkFont(boldItalicFont_);
    baseFontMetrics_ = QFontMetricsF(baseFont_);
    boldFontMetrics_ = QFontMetricsF(boldFont_);
    italicFontMetrics_ = QFontMetricsF(italicFont_);
    boldItalicFontMetrics_ = QFontMetricsF(boldItalicFont_);
    cjkFontMetrics_ = QFontMetricsF(cjkFont_);
    cjkBoldFontMetrics_ = QFontMetricsF(cjkBoldFont_);
    cjkItalicFontMetrics_ = QFontMetricsF(cjkItalicFont_);
    cjkBoldItalicFontMetrics_ = QFontMetricsF(cjkBoldItalicFont_);

    cellWidth_ = baseFontMetrics_.horizontalAdvance(QLatin1Char('M'));
    if (cellWidth_ <= 1.0)
        cellWidth_ = qMax<qreal>(5.0, baseFontMetrics_.averageCharWidth());
    fontLineHeight_ = qMax<qreal>(1.0, baseFontMetrics_.height());
    fontAscent_ = baseFontMetrics_.ascent();
    fontDescent_ = baseFontMetrics_.descent();
    const qreal lineHeight = qBound(1.0, appearance_.lineHeight, 2.0);
    cellHeight_ = qMax(fontLineHeight_, std::ceil(fontLineHeight_ * lineHeight));
    setFont(baseFont_);
}

void TerminalView::applyAppearance(const AppearanceSettings &appearance)
{
    appearance_ = appearance;
    updateFontMetrics();
    if (geometryReady_)
        recalcGrid();
    else
        updateScrollBarGeometry();
    updateBlinkState();
    update();
}

void TerminalView::applyTerminalSettings(const TerminalSettings &settings)
{
    terminalSettings_ = settings;
    emulator_->setScrollbackLimit(settings.scrollbackLines);
    lastHistorySize_ = emulator_->historySize();
    lastHistoryTrimmed_ = emulator_->historyTrimmedCount();
    lastContentReset_ = emulator_->contentResetCount();
    lastAltScreen_ = emulator_->isAlternateScreen();
    scrollOffset_ = qBound(0, scrollOffset_, maxScrollOffset());
    updateScrollBar();
    update();
}

void TerminalView::releaseChannel()
{
    cancelSearchJob();
    searchPendingNavigation_ = SearchPendingNavigation::None;
    searchRefreshPending_ = false;
    clearPendingInput();
    initialInput_.clear();
    if (initialInputTimer_)
        initialInputTimer_->stop();
    stopOpenSshReadinessWatch();
    connectionStatusText_.clear();
    if (pty_) {
        PtyProcess *process = pty_;
        pty_ = nullptr;
        disconnect(process, nullptr, this, nullptr);
        process->stop();
        process->deleteLater();
        process = nullptr;
    }
    if (builtin_) {
        BuiltinSshBackend *backend = builtin_;
        builtin_ = nullptr;
        disconnect(backend, nullptr, this, nullptr);
        backend->stop();
        backend->deleteLater();
    }
}

void TerminalView::markFailure(const QString &message)
{
    state_ = State::Exited;
    sessionEstablished_ = false;
    lastExitMessage_ = message;
    appendNotice(message, true);
    updateBlinkState();
    updateScrollBar();
    update();
}

void TerminalView::appendNotice(const QString &message, bool error)
{
    QString clean;
    clean.reserve(message.size());
    for (const QChar ch : message) {
        if (ch == QLatin1Char('\n') || ch == QLatin1Char('\r'))
            clean.append(QLatin1Char(' '));
        else if (ch.unicode() >= 0x20 && ch.unicode() != 0x7f)
            clean.append(ch);
    }
    QString text;
    text += QStringLiteral("\r\n");
    text += error ? QStringLiteral("\x1b[1;31m") : QStringLiteral("\x1b[2m");
    text += QStringLiteral("Zerminal · ");
    text += clean;
    text += QStringLiteral("\x1b[0m\r\n");
    emulator_->feed(text.toUtf8());
}

bool TerminalView::startSession(const LaunchSpec &spec)
{
    releaseChannel();
    state_ = State::Idle;
    sessionEstablished_ = false;
    autoReconnectStatus_.clear();
    terminalTitle_.clear();
    lastExitMessage_.clear();
    currentSpec_ = spec;
    initialInput_ = spec.initialInput.toUtf8();
    backendOutputSeen_ = false;
    backendOutputHasNewline_ = false;
    sendingInitialInput_ = false;
    if (initialInputTimer_)
        initialInputTimer_->stop();
    scrollOffset_ = 0;
    lastHistorySize_ = 0;
    wheelRemainder_ = 0;
    inputRejectCooldown_.invalidate();
    imePreedit_.clear();
    mouseReportButton_ = -1;
    hasSelection_ = false;
    selecting_ = false;
    emulator_->reset();
    lastHistorySize_ = emulator_->historySize();
    lastHistoryTrimmed_ = emulator_->historyTrimmedCount();
    lastContentReset_ = emulator_->contentResetCount();
    lastAltScreen_ = emulator_->isAlternateScreen();
    updateBlinkState();
    updateScrollBar();
    update();

    QString error;
    bool started = false;
    if (spec.backend == LaunchBackend::BuiltinSsh) {
        builtin_ = new BuiltinSshBackend(this);
        builtin_->setPromptHandler(promptHandler_);
        connect(builtin_, &BuiltinSshBackend::connected, this,
                &TerminalView::onBackendConnected);
        connect(builtin_, &BuiltinSshBackend::dataReceived, this, &TerminalView::onBackendData);
        connect(builtin_, &BuiltinSshBackend::finished, this, &TerminalView::onBackendFinished);
        connect(builtin_, &BuiltinSshBackend::writeRejected, this,
                &TerminalView::onBuiltinInputRejected);
        connect(builtin_, &BuiltinSshBackend::inputBufferChanged, this,
                &TerminalView::onBuiltinInputBufferChanged);
        connect(builtin_, &BuiltinSshBackend::connectionProgress, this,
                [this](const SshConnectionDiagnostic &progress) {
                    QString text;
                    const QString title = sshConnectionDiagnosticTitle(progress);
                    if (progress.state == SshConnectionState::Running) {
                        text = QStringLiteral("正在连接 · %1 · %2…")
                                   .arg(title, sshConnectionStageText(progress.stage));
                    } else if (progress.state == SshConnectionState::Succeeded) {
                        text = QStringLiteral("正在连接 · %1 · %2完成")
                                   .arg(title, sshConnectionStageText(progress.stage));
                    } else if (progress.state == SshConnectionState::Failed) {
                        text = QStringLiteral("%1 · %2失败")
                                   .arg(title, sshConnectionStageText(progress.stage));
                    }
                    if (!text.isEmpty()) {
                        connectionStatusText_ = text;
                        emit connectionStatusChanged();
                    }
                });
        started = builtin_->start(spec.builtinSsh, cols_, rows_, &error);
        if (started) {
            state_ = State::Starting;
            connectionStatusText_ = spec.jumpHostNames.isEmpty()
                ? QStringLiteral("正在连接 SSH…")
                : QStringLiteral("正在连接 SSH（%1 级跳板）…").arg(spec.jumpHostNames.size());
        }
    } else {
        pty_ = new PtyProcess(this);
        connect(pty_, &PtyProcess::dataReceived, this, &TerminalView::onBackendData);
        connect(pty_, &PtyProcess::finished, this, &TerminalView::onBackendFinished);
        connect(pty_, &PtyProcess::writeBufferChanged, this,
                [this](qint64) { flushPendingInput(); });
        started = pty_->start(spec, cols_, rows_, &error);
        const bool remoteOpenSsh = !spec.isLocal && spec.hasSshSnapshot;
        if (started) {
            if (remoteOpenSsh) {
                const SshControlSharingInfo sharing =
                    SshCommandBuilder::effectiveControlSharing(spec.args);
                if (sharing.state == SshControlSharing::Expected) {
                    state_ = State::Starting;
                    connectionStatusText_ = spec.jumpHostNames.isEmpty()
                        ? QStringLiteral("正在连接 SSH…")
                        : QStringLiteral("正在连接 SSH（%1 级跳板）…")
                              .arg(spec.jumpHostNames.size());
                    beginOpenSshReadinessWatch(sharing.controlPath);
                } else {
                    state_ = State::Unknown;
                    stopOpenSshReadinessWatch();
                    connectionStatusText_ =
                        sharing.state == SshControlSharing::Disabled
                        ? QStringLiteral("连接状态未知（未启用连接共享）")
                        : QStringLiteral("连接状态未知（无法确认连接共享）");
                }
            } else {
                state_ = State::Running;
            }
        }
    }

    if (!started)
        markFailure(error.isEmpty() ? QStringLiteral("无法启动会话") : error);

    updateBlinkState();
    updateScrollBar();
    update();
    emit stateChanged();
    return started;
}

void TerminalView::showDisconnected(const LaunchSpec &spec, const QString &reason)
{
    releaseChannel();
    state_ = State::Disconnected;
    sessionEstablished_ = false;
    autoReconnectStatus_.clear();
    terminalTitle_.clear();
    currentSpec_ = spec;
    scrollOffset_ = 0;
    lastHistorySize_ = 0;
    imePreedit_.clear();
    mouseReportButton_ = -1;
    clearSelection();
    emulator_->reset();
    lastHistorySize_ = emulator_->historySize();
    lastHistoryTrimmed_ = emulator_->historyTrimmedCount();
    lastContentReset_ = emulator_->contentResetCount();
    lastAltScreen_ = emulator_->isAlternateScreen();
    lastExitMessage_ = reason.isEmpty()
        ? QStringLiteral("该 SSH 会话未自动重连，点击重新连接")
        : reason;
    appendNotice(lastExitMessage_, false);
    updateBlinkState();
    updateScrollBar();
    emit titleChanged(QString());
    emit stateChanged();
    update();
}

void TerminalView::stopSession()
{
    releaseChannel();
    sessionEstablished_ = false;
    autoReconnectStatus_.clear();
    if (state_ != State::Idle) {
        state_ = State::Idle;
        updateBlinkState();
        update();
        emit stateChanged();
    }
}

void TerminalView::setAutoReconnectStatus(const QString &text)
{
    if (autoReconnectStatus_ == text)
        return;
    autoReconnectStatus_ = text;
    emit connectionStatusChanged();
}

void TerminalView::clearAutoReconnectStatus()
{
    setAutoReconnectStatus(QString());
}

bool TerminalView::isRemoteSsh() const
{
    return !currentSpec_.isLocal && currentSpec_.hasSshSnapshot;
}

void TerminalView::scheduleInitialInput()
{
    if (initialInput_.isEmpty() || !sessionEstablished_ || !(pty_ || builtin_))
        return;
    if (initialInputTimer_)
        initialInputTimer_->start();
}

void TerminalView::flushInitialInput()
{
    if (initialInput_.isEmpty() || !sessionEstablished_ || !(pty_ || builtin_))
        return;
    const bool outputLooksLikeShell =
        backendOutputHasNewline_ || state_ == State::Running
        || currentSpec_.backend == LaunchBackend::BuiltinSsh;
    if (!backendOutputSeen_ || !outputLooksLikeShell) {
        // An OpenSSH password/host-key prompt or a shell still starting up
        // must never consume the queued `cd` command as input.  Wait for
        // actual shell output.
        return;
    }
    QByteArray input = initialInput_;
    initialInput_.clear();
    input.replace("\r\n", "\r");
    input.replace('\n', '\r');
    sendingInitialInput_ = true;
    writeRaw(input);
    sendingInitialInput_ = false;
}

void TerminalView::markSessionEstablished()
{
    if (sessionEstablished_ || !isRemoteSsh())
        return;
    sessionEstablished_ = true;
    scheduleInitialInput();
    emit sessionEstablished();
}

bool TerminalView::hasRunningProcess() const
{
    if (!isSessionActive() || !currentSpec_.isLocal)
        return false;
    ITerminalTransport *transport = activeTransport();
    return transport && transport->hasForegroundJob();
}

void TerminalView::onBackendData(const QByteArray &data)
{
    if (data.isEmpty())
        return;
    backendOutputSeen_ = true;
    if (data.contains('\n') || data.contains('\r'))
        backendOutputHasNewline_ = true;
    emulator_->feed(data);
    if (state_ == State::Running || state_ == State::Unknown)
        markSessionEstablished();
    if (sessionEstablished_ && !initialInput_.isEmpty())
        scheduleInitialInput();
}

void TerminalView::onBackendConnected()
{
    if (state_ != State::Starting)
        return;
    stopOpenSshReadinessWatch();
    connectionStatusText_.clear();
    state_ = State::Running;
    markSessionEstablished();
    updateBlinkState();
    updateScrollBar();
    update();
    emit stateChanged();
}

void TerminalView::onBackendFinished(int exitCode, bool normalExit, const QString &message)
{
    if (state_ == State::Idle)
        return;
    const bool wasEstablished = sessionEstablished_;
    const bool oneShotRemoteCommand =
        !currentSpec_.sshProfile.remoteCommand.isEmpty();
    const bool unexpected = isRemoteSsh() && !oneShotRemoteCommand
        && (!normalExit || exitCode != 0 || !wasEstablished);
    stopOpenSshReadinessWatch();
    cancelSearchJob();
    searchPendingNavigation_ = SearchPendingNavigation::None;
    searchRefreshPending_ = false;
    connectionStatusText_.clear();
    state_ = State::Exited;
    clearPendingInput();
    lastExitMessage_ = message;
    if (!normalExit || exitCode != 0)
        appendNotice(message, true);
    currentSpec_.keepAliveFiles.clear();
    updateBlinkState();
    updateScrollBar();
    update();
    emit connectionStatusChanged();
    emit stateChanged();
    sessionEstablished_ = false;
    if (unexpected)
        emit sessionEndedUnexpectedly(wasEstablished);
}

void TerminalView::beginOpenSshReadinessWatch(const QString &path)
{
    stopOpenSshReadinessWatch();
    monitoredControlPath_ = path;
    if (path.isEmpty())
        return;
    const QFileInfo info(path);
    if (info.exists()) {
        stopOpenSshReadinessWatch();
        connectionStatusText_.clear();
        state_ = State::Running;
        markSessionEstablished();
        return;
    }
    if (!sshReadyWatcher_)
        return;
    const QString directory = info.absolutePath();
    if (!directory.isEmpty() && QDir(directory).exists()) {
        sshReadyWatcher_->addPath(directory);
        if (QFileInfo::exists(path)) {
            stopOpenSshReadinessWatch();
            connectionStatusText_.clear();
            state_ = State::Running;
            markSessionEstablished();
            return;
        }
    }
    if (sshReadyWatcher_->files().isEmpty() && sshReadyWatcher_->directories().isEmpty()) {
        if (sshReadyTimer_)
            sshReadyTimer_->start();
    }
}

void TerminalView::stopOpenSshReadinessWatch()
{
    if (sshReadyTimer_)
        sshReadyTimer_->stop();
    if (sshReadyWatcher_) {
        const QStringList files = sshReadyWatcher_->files();
        if (!files.isEmpty())
            sshReadyWatcher_->removePaths(files);
        const QStringList directories = sshReadyWatcher_->directories();
        if (!directories.isEmpty())
            sshReadyWatcher_->removePaths(directories);
    }
    monitoredControlPath_.clear();
}

void TerminalView::checkOpenSshConnectionReady()
{
    if (state_ != State::Starting || currentSpec_.isLocal
        || monitoredControlPath_.isEmpty() || !pty_) {
        stopOpenSshReadinessWatch();
        return;
    }
    if (!QFileInfo::exists(monitoredControlPath_)) {
        const QFileInfo info(monitoredControlPath_);
        const QString directory = info.absolutePath();
        const bool directoryExists = !directory.isEmpty() && QDir(directory).exists();
        if (sshReadyWatcher_) {
            if (directoryExists) {
                const bool retrying =
                    sshReadyTimer_ && sshReadyTimer_->isActive();
                if (retrying && sshReadyWatcher_->directories().contains(directory))
                    sshReadyWatcher_->removePath(directory);
                if (!sshReadyWatcher_->directories().contains(directory))
                    sshReadyWatcher_->addPath(directory);
            } else {
                const QStringList stale = sshReadyWatcher_->directories();
                for (const QString &watched : stale) {
                    if (!QDir(watched).exists())
                        sshReadyWatcher_->removePath(watched);
                }
            }
        }
        if (!QFileInfo::exists(monitoredControlPath_)) {
            if (sshReadyWatcher_) {
                const bool watching = directoryExists
                    && sshReadyWatcher_->directories().contains(directory);
                if (watching) {
                    if (sshReadyTimer_)
                        sshReadyTimer_->stop();
                } else if (sshReadyTimer_ && !sshReadyTimer_->isActive()) {
                    sshReadyTimer_->start();
                }
            } else if (sshReadyTimer_ && !sshReadyTimer_->isActive()) {
                sshReadyTimer_->start();
            }
            return;
        }
    }
    stopOpenSshReadinessWatch();
    connectionStatusText_.clear();
    state_ = State::Running;
    markSessionEstablished();
    updateBlinkState();
    updateScrollBar();
    update();
    emit connectionStatusChanged();
    emit stateChanged();
}

void TerminalView::onEmulatorContentChanged()
{
    const TerminalEmulator::ContentDelta delta = emulator_->takeContentDelta();
    const int history = emulator_->historySize();
    const int previousHistory = lastHistorySize_;
    const int trimmed =
        qMax(0, emulator_->historyTrimmedCount() - lastHistoryTrimmed_);
    const int contentReset = emulator_->contentResetCount();
    const bool resetChanged = contentReset != lastContentReset_;
    const bool altScreen = emulator_->isAlternateScreen();
    const bool altChanged = altScreen != lastAltScreen_;
    lastHistoryTrimmed_ = emulator_->historyTrimmedCount();
    lastContentReset_ = contentReset;
    lastAltScreen_ = altScreen;

    if (altScreen || resetChanged) {
        scrollOffset_ = 0;
        if (resetChanged || altChanged)
            clearSelection();
        if (altChanged || resetChanged) {
            cancelSearchJob();
            searchPendingNavigation_ = SearchPendingNavigation::None;
            searchRefreshPending_ = false;
        }
    } else {
        if (trimmed > 0)
            trimSelection(trimmed);
        if (scrollOffset_ > 0) {
            const int added = qMax(0, history - previousHistory + trimmed);
            scrollOffset_ += added;
        }
    }
    const bool historyChanged = history != previousHistory;
    lastHistorySize_ = history;
    scrollOffset_ = qBound(0, scrollOffset_, maxScrollOffset());
    clearHoveredLink();
    pressedLink_ = TerminalLinkMatch();
    scheduleSearchRefresh();
    updateScrollBar();
    if (scrollOffset_ == 0)
        resetCursorBlink(false);

    const bool needFull = delta.full || resetChanged || altChanged
        || (scrollOffset_ != 0
            && (delta.firstRow >= 0 || trimmed > 0 || historyChanged));
    if (needFull) {
        pendingFullFrame_ = true;
        pendingFrameRect_ = QRect();
    } else {
        if (delta.firstRow >= 0 && rows_ > 0 && cols_ > 0) {
            const int first = qBound(0, delta.firstRow, rows_ - 1);
            const int last = qBound(first, delta.lastRow, rows_ - 1);
            if (last >= first) {
                const qreal top = kPadTop + first * cellHeight_;
                const qreal bottom = kPadTop + (last + 1) * cellHeight_;
                const int y = qFloor(top);
                const QRect rowsRect(0, y, width(), qMax(1, qCeil(bottom) - y));
                const QRect clipped = rowsRect.intersected(rect());
                if (clipped.isValid())
                    pendingFrameRect_ = pendingFrameRect_.united(clipped);
            }
        }
        QRect cursorDirty = lastCursorPaintRect_;
        const QRect nextCursor = cursorCellRect();
        if (nextCursor.isValid())
            cursorDirty = cursorDirty.isValid() ? cursorDirty.united(nextCursor)
                                                : nextCursor;
        if (cursorDirty.isValid()) {
            cursorDirty = cursorDirty.intersected(rect());
            if (cursorDirty.isValid())
                pendingFrameRect_ = pendingFrameRect_.united(cursorDirty);
        }
    }

    if (emulator_->synchronizedOutput()) {
        if (frameTimer_)
            frameTimer_->stop();
        if (syncOutputTimer_ && !syncOutputTimer_->isActive())
            syncOutputTimer_->start();
    } else {
        if (syncOutputTimer_)
            syncOutputTimer_->stop();
        if (pendingFullFrame_ || pendingFrameRect_.isValid())
            scheduleFrameUpdate();
    }
}

void TerminalView::onEmulatorTitleChanged(const QString &title)
{
    terminalTitle_ = title;
    emit titleChanged(title);
}

void TerminalView::onBlinkTimeout()
{
    if (!emulator_ || emulator_->synchronizedOutput() || scrollOffset_ != 0
        || !emulator_->cursorVisible() || !imePreedit_.isEmpty()) {
        return;
    }
    blinkOn_ = !blinkOn_;
    const QRect cursorRect = cursorCellRect();
    if (cursorRect.isValid())
        update(cursorRect);
    else
        update();
}

void TerminalView::scheduleFrameUpdate()
{
    if (!pendingFullFrame_ && !pendingFrameRect_.isValid())
        return;
    if (!frameTimer_) {
        flushPendingFrameUpdate();
        return;
    }
    if (!frameTimer_->isActive())
        frameTimer_->start();
}

void TerminalView::flushPendingFrameUpdate()
{
    if (!pendingFullFrame_ && !pendingFrameRect_.isValid())
        return;
    const bool full = pendingFullFrame_;
    const QRect dirty = pendingFrameRect_;
    pendingFullFrame_ = false;
    pendingFrameRect_ = QRect();
    if (full)
        update();
    else
        update(dirty);
}

QRect TerminalView::cursorCellRect() const
{
    if (!emulator_ || !emulator_->cursorVisible() || scrollOffset_ != 0
        || !imePreedit_.isEmpty()) {
        return QRect();
    }
    const int cx = emulator_->cursorX();
    const int cy = emulator_->cursorY();
    if (cx < 0 || cx >= cols_ || cy < 0 || cy >= rows_)
        return QRect();
    int widthCells = 1;
    if (const Row *line = lineForViewportRow(cy)) {
        if (cx < line->cells.size() && line->cells.at(cx).width == 2)
            widthCells = 2;
    }
    const QRectF area(kPadLeft + cx * cellWidth_, kPadTop + cy * cellHeight_,
                      widthCells * cellWidth_, cellHeight_);
    return area.toAlignedRect().adjusted(-2, -2, 2, 2).intersected(rect());
}

void TerminalView::onScrollBarValueChanged(int value)
{
    if (updatingScrollBar_)
        return;
    const int history = emulator_->historySize();
    const int offset = qBound(0, history - value, maxScrollOffset());
    if (offset == scrollOffset_)
        return;
    scrollOffset_ = offset;
    clearHoveredLink();
    pressedLink_ = TerminalLinkMatch();
    resetCursorBlink();
    update();
}

int TerminalView::maxScrollOffset() const
{
    return emulator_->isAlternateScreen() ? 0 : emulator_->historySize();
}

void TerminalView::setScrollOffset(int offset)
{
    offset = qBound(0, offset, maxScrollOffset());
    if (offset == scrollOffset_)
        return;
    scrollOffset_ = offset;
    clearHoveredLink();
    pressedLink_ = TerminalLinkMatch();
    resetCursorBlink();
    updateScrollBar();
    update();
}

void TerminalView::scrollToBottom()
{
    if (scrollOffset_ != 0)
        setScrollOffset(0);
}

void TerminalView::updateScrollBar()
{
    if (!scrollBar_)
        return;
    const int history = emulator_->historySize();
    const bool alt = emulator_->isAlternateScreen();
    if (alt)
        scrollOffset_ = 0;
    scrollOffset_ = qBound(0, scrollOffset_, maxScrollOffset());
    updatingScrollBar_ = true;
    scrollBar_->setRange(0, history);
    scrollBar_->setPageStep(qMax(1, rows_));
    scrollBar_->setValue(history - scrollOffset_);
    updatingScrollBar_ = false;
    scrollBar_->setVisible(geometryReady_ && history > 0 && !alt);
}

void TerminalView::updateScrollBarGeometry()
{
    if (!scrollBar_)
        return;
    if (!geometryReady_) {
        scrollBar_->setGeometry(0, 0, 0, 0);
        return;
    }
    const int barWidth = 10;
    const int x = qMax(0, width() - static_cast<int>(kScrollGutter) - barWidth + 3);
    const int y = static_cast<int>(kPadTop);
    const int rowHeight = qMax(0, static_cast<int>(std::floor(rows_ * cellHeight_)));
    scrollBar_->setGeometry(x, y, barWidth, rowHeight);
}

void TerminalView::updateBlinkState()
{
    if (!blinkTimer_)
        return;
    bool blink = appearance_.cursorBlink;
    if (emulator_->cursorBlinkSetByApp())
        blink = emulator_->applicationCursorBlink();
    const bool shouldBlink = (state_ == State::Running || state_ == State::Unknown)
        && blink && hasFocus()
        && emulator_->cursorVisible();
    blinkOn_ = true;
    if (shouldBlink) {
        if (!blinkTimer_->isActive())
            blinkTimer_->start();
    } else {
        blinkTimer_->stop();
    }
}

void TerminalView::resetCursorBlink(bool repaint)
{
    blinkOn_ = true;
    updateBlinkState();
    if (blinkTimer_ && blinkTimer_->isActive())
        blinkTimer_->start();
    if (repaint)
        update();
}

void TerminalView::recalcGrid()
{
    if (width() <= 0 || height() <= 0)
        return;
    const int availableWidth = qMax(1, width() - static_cast<int>(kPadLeft)
                                           - static_cast<int>(kPadRight)
                                           - static_cast<int>(kScrollGutter));
    const int availableHeight = qMax(1, height() - static_cast<int>(kPadTop)
                                            - static_cast<int>(kPadBottom));
    const int newCols = qMax(1, static_cast<int>(std::floor(availableWidth / cellWidth_)));
    const int newRows = qMax(1, static_cast<int>(std::floor(availableHeight / cellHeight_)));
    if (newCols == cols_ && newRows == rows_) {
        updateScrollBarGeometry();
        return;
    }
    cols_ = newCols;
    rows_ = newRows;
    emulator_->resize(cols_, rows_);
    scheduleSearchRefresh();
    emit gridResized(cols_, rows_);
    if (ITerminalTransport *transport = activeTransport())
        transport->resizeTransport(cols_, rows_);
    scrollOffset_ = qBound(0, scrollOffset_, maxScrollOffset());
    lastHistorySize_ = emulator_->historySize();
    lastHistoryTrimmed_ = emulator_->historyTrimmedCount();
    lastContentReset_ = emulator_->contentResetCount();
    lastAltScreen_ = emulator_->isAlternateScreen();
    clearSelection();
    clearHoveredLink();
    pressedLink_ = TerminalLinkMatch();
    mouseReportButton_ = -1;
    updateScrollBarGeometry();
    updateScrollBar();
    update();
}

const Row *TerminalView::lineForViewportRow(int row) const
{
    if (row < 0 || row >= rows_)
        return nullptr;
    return lineForGlobalRow(globalRowForViewportRow(row));
}

int TerminalView::globalRowForViewportRow(int row) const
{
    if (emulator_->isAlternateScreen())
        return row;
    const int history = emulator_->historySize();
    const int offset = qBound(0, scrollOffset_, history);
    return history - offset + row;
}

int TerminalView::viewportRowForGlobalRow(int row) const
{
    if (emulator_->isAlternateScreen())
        return row;
    const int history = emulator_->historySize();
    const int offset = qBound(0, scrollOffset_, history);
    return row - (history - offset);
}

const Row *TerminalView::lineForGlobalRow(int row) const
{
    if (emulator_->isAlternateScreen())
        return row >= 0 && row < rows_ ? &emulator_->screenRow(row) : nullptr;
    const int history = emulator_->historySize();
    if (row < 0)
        return nullptr;
    if (row < history)
        return &emulator_->historyRow(row);
    const int screenRow = row - history;
    if (screenRow >= 0 && screenRow < rows_)
        return &emulator_->screenRow(screenRow);
    return nullptr;
}

} // namespace zerminal
