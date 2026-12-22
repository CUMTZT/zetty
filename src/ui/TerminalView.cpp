#include "ui/TerminalView.h"
#include "core/QtCompat.h"

#include "core/BuiltinSshBackend.h"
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
#include <QRegularExpression>
#include <QScrollBar>
#include <QTimer>
#include <QWheelEvent>
#include <QtMath>

#include <algorithm>
#include <cmath>

namespace zerminal {

namespace {

constexpr qreal kPadLeft = 18.0;
constexpr qreal kPadRight = 6.0;
constexpr qreal kPadTop = 14.0;
constexpr qreal kPadBottom = 10.0;
constexpr qreal kScrollGutter = 14.0;
constexpr qreal kCornerRadius = 0.0;
constexpr int kLinesPerWheelNotch = 3;
constexpr qint64 kMaxPasteBytes = 4 * 1024 * 1024;
constexpr qint64 kMaxQueuedInputBytes = 8 * 1024 * 1024;
constexpr qint64 kMaxTerminalReplyBytes = 1 * 1024 * 1024;
constexpr qint64 kInputChunkBytes = 256 * 1024;

QPair<QPoint, QPoint> normalizedSelection(const QPoint &a, const QPoint &b)
{
    if (a.y() < b.y() || (a.y() == b.y() && a.x() <= b.x()))
        return qMakePair(a, b);
    return qMakePair(b, a);
}

QColor blendColor(const QColor &a, const QColor &b, qreal amount)
{
    QColor result;
    result.setRedF(a.redF() * (1.0 - amount) + b.redF() * amount);
    result.setGreenF(a.greenF() * (1.0 - amount) + b.greenF() * amount);
    result.setBlueF(a.blueF() * (1.0 - amount) + b.blueF() * amount);
    return result;
}

bool isWordCharacter(QChar ch)
{
    if (ch.isLetterOrNumber())
        return true;
    static const QString extra = QStringLiteral("_-./:@~?#%&+=");
    return extra.contains(ch);
}

bool terminalControlDown(Qt::KeyboardModifiers modifiers)
{
#ifdef Q_OS_MACOS
    // Qt maps the physical Control key to MetaModifier and the Command key
    // to ControlModifier on macOS.  Terminal input follows the physical key.
    return modifiers.testFlag(Qt::MetaModifier);
#else
    return modifiers.testFlag(Qt::ControlModifier);
#endif
}

bool terminalAltDown(Qt::KeyboardModifiers modifiers)
{
#ifdef Q_OS_MACOS
    return modifiers.testFlag(Qt::AltModifier);
#else
    return modifiers.testFlag(Qt::AltModifier) || modifiers.testFlag(Qt::MetaModifier);
#endif
}

bool terminalCommandDown(Qt::KeyboardModifiers modifiers)
{
#ifdef Q_OS_MACOS
    return modifiers.testFlag(Qt::ControlModifier);
#else
    Q_UNUSED(modifiers);
    return false;
#endif
}

int cellWordClass(const Cell &cell)
{
    if (cell.width == 0)
        return 2; // continuation of a wide glyph belongs to the same run
    QChar ch = cell.glyph.isEmpty() ? QLatin1Char(' ') : cell.glyph.at(0);
    if (ch.isSpace())
        return 0;
    if (isWordCharacter(ch))
        return 2;
    return 1;
}

bool utf8EncodedSizeExceeds(const QString &text, qint64 limit)
{
    qint64 total = 0;
    for (int i = 0; i < text.size(); ++i) {
        const ushort unit = text.at(i).unicode();
        int bytes = 1;
        if (unit >= 0xD800 && unit <= 0xDBFF && i + 1 < text.size()) {
            const ushort next = text.at(i + 1).unicode();
            if (next >= 0xDC00 && next <= 0xDFFF) {
                bytes = 4;
                ++i;
            } else {
                bytes = 3;
            }
        } else if (unit >= 0x800) {
            bytes = 3;
        } else if (unit >= 0x80) {
            bytes = 2;
        }
        total += bytes;
        if (total > limit)
            return true;
    }
    return false;
}

} // namespace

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

    sshReadyTimer_ = new QTimer(this);
    sshReadyTimer_->setInterval(80);
    connect(sshReadyTimer_, &QTimer::timeout,
            this, &TerminalView::checkOpenSshConnectionReady);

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
    if (pty_) {
        disconnect(pty_, nullptr, this, nullptr);
        pty_->stop();
    }
    if (builtin_) {
        disconnect(builtin_, nullptr, this, nullptr);
        builtin_->stop();
    }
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

    const QFontMetricsF metrics(baseFont_);
    cellWidth_ = metrics.horizontalAdvance(QLatin1Char('M'));
    if (cellWidth_ <= 1.0)
        cellWidth_ = qMax<qreal>(5.0, metrics.averageCharWidth());
    fontLineHeight_ = qMax<qreal>(1.0, metrics.height());
    fontAscent_ = metrics.ascent();
    fontDescent_ = metrics.descent();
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
    clearPendingInput();
    initialInput_.clear();
    if (initialInputTimer_)
        initialInputTimer_->stop();
    if (sshReadyTimer_)
        sshReadyTimer_->stop();
    connectionStatusText_.clear();
    monitoredControlPath_.clear();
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
                    monitoredControlPath_ = sharing.controlPath;
                    connectionStatusText_ = spec.jumpHostNames.isEmpty()
                        ? QStringLiteral("正在连接 SSH…")
                        : QStringLiteral("正在连接 SSH（%1 级跳板）…")
                              .arg(spec.jumpHostNames.size());
                    sshReadyTimer_->start();
                } else {
                    state_ = State::Unknown;
                    monitoredControlPath_.clear();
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
    return pty_ && pty_->hasForegroundJob();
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
    if (sshReadyTimer_)
        sshReadyTimer_->stop();
    connectionStatusText_.clear();
    monitoredControlPath_.clear();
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
    if (sshReadyTimer_)
        sshReadyTimer_->stop();
    connectionStatusText_.clear();
    monitoredControlPath_.clear();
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

void TerminalView::checkOpenSshConnectionReady()
{
    if (state_ != State::Starting || currentSpec_.isLocal
        || monitoredControlPath_.isEmpty() || !pty_) {
        if (sshReadyTimer_)
            sshReadyTimer_->stop();
        return;
    }
    if (!QFileInfo::exists(monitoredControlPath_))
        return;
    sshReadyTimer_->stop();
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
    const int history = emulator_->historySize();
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
    } else {
        if (trimmed > 0)
            trimSelection(trimmed);
        if (scrollOffset_ > 0) {
            const int added = qMax(0, history - lastHistorySize_ + trimmed);
            scrollOffset_ += added;
        }
    }
    lastHistorySize_ = history;
    scrollOffset_ = qBound(0, scrollOffset_, maxScrollOffset());
    clearHoveredLink();
    pressedLink_ = TerminalLinkMatch();
    scheduleSearchRefresh();
    updateScrollBar();
    if (scrollOffset_ == 0)
        resetCursorBlink();
    update();
}

void TerminalView::onEmulatorTitleChanged(const QString &title)
{
    terminalTitle_ = title;
    emit titleChanged(title);
}

void TerminalView::onBlinkTimeout()
{
    blinkOn_ = !blinkOn_;
    update();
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

void TerminalView::resetCursorBlink()
{
    blinkOn_ = true;
    updateBlinkState();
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
    if (pty_)
        pty_->resize(cols_, rows_);
    if (builtin_)
        builtin_->resize(cols_, rows_);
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

QColor TerminalView::indexedColor(int index) const
{
    const Theme &t = theme();
    index = qBound(0, index, 255);
    if (index < 16)
        return t.terminalPalette[static_cast<size_t>(index)];
    if (index < 232) {
        static const int levels[] = {0, 95, 135, 175, 215, 255};
        const int cube = index - 16;
        const int r = cube / 36;
        const int g = (cube % 36) / 6;
        const int b = cube % 6;
        return QColor(levels[r], levels[g], levels[b]);
    }
    const int gray = 8 + (index - 232) * 10;
    return QColor(gray, gray, gray);
}

QColor TerminalView::effectiveForeground(const Cell &cell) const
{
    QColor fg;
    QColor bg;
    visibleColors(cell, &fg, &bg);
    return fg;
}

QColor TerminalView::effectiveBackground(const Cell &cell) const
{
    QColor fg;
    QColor bg;
    visibleColors(cell, &fg, &bg);
    return bg;
}

void TerminalView::visibleColors(const Cell &cell, QColor *fg, QColor *bg) const
{
    const Theme &t = theme();
    QColor foreground;
    if (cell.fg.isDefault()) {
        foreground = t.terminalFg;
    } else if (cell.fg.kind == TermColor::Rgb) {
        foreground = QColor((cell.fg.value >> 16) & 0xff, (cell.fg.value >> 8) & 0xff,
                            cell.fg.value & 0xff);
    } else {
        int index = static_cast<int>(cell.fg.value & 0xff);
        if (cell.attrs.bold && index < 8)
            index += 8;
        foreground = indexedColor(index);
    }
    QColor background;
    if (cell.bg.isDefault()) {
        background = t.terminalBg;
    } else if (cell.bg.kind == TermColor::Rgb) {
        background = QColor((cell.bg.value >> 16) & 0xff, (cell.bg.value >> 8) & 0xff,
                            cell.bg.value & 0xff);
    } else {
        background = indexedColor(static_cast<int>(cell.bg.value & 0xff));
    }
    if (cell.attrs.dim)
        foreground = blendColor(foreground, background, 0.35);
    if (cell.attrs.reverse)
        std::swap(foreground, background);
    if (fg)
        *fg = foreground;
    if (bg)
        *bg = background;
}

bool TerminalView::selectionContains(int globalRow, int col) const
{
    if (!hasSelection_)
        return false;
    const auto range = normalizedSelection(selectionAnchor_, selectionHead_);
    const QPoint &start = range.first;
    const QPoint &end = range.second;
    if (globalRow < start.y() || globalRow > end.y())
        return false;
    if (globalRow == start.y() && col < start.x())
        return false;
    if (globalRow == end.y() && col > end.x())
        return false;
    return true;
}

void TerminalView::clearSelection()
{
    selecting_ = false;
    const bool changed = hasSelection_;
    hasSelection_ = false;
    selectionAnchor_ = QPoint();
    selectionHead_ = QPoint();
    if (changed)
        update();
}

void TerminalView::trimSelection(int rows)
{
    if (rows <= 0 || (!hasSelection_ && !selecting_))
        return;
    const auto range = normalizedSelection(selectionAnchor_, selectionHead_);
    QPoint start = range.first;
    QPoint end = range.second;
    end.setY(end.y() - rows);
    if (end.y() < 0) {
        clearSelection();
        return;
    }
    start.setY(start.y() - rows);
    if (start.y() < 0)
        start = QPoint(0, 0);
    selectionAnchor_ = start;
    selectionHead_ = end;
    hasSelection_ = (selectionAnchor_ != selectionHead_);
    update();
}

QPoint TerminalView::cellAt(const QPointF &pos) const
{
    if (cols_ < 1 || rows_ < 1)
        return QPoint(0, 0);
    const int col = static_cast<int>(std::floor((pos.x() - kPadLeft) / cellWidth_));
    const int row = static_cast<int>(std::floor((pos.y() - kPadTop) / cellHeight_));
    return QPoint(qBound(0, col, cols_ - 1), qBound(0, row, rows_ - 1));
}

void TerminalView::updateHoveredLink(const QPointF &pos)
{
    TerminalLinkMatch link;
    if (pos.x() >= kPadLeft && pos.y() >= kPadTop
        && pos.x() < kPadLeft + cols_ * cellWidth_
        && pos.y() < kPadTop + rows_ * cellHeight_) {
        const QPoint cell = cellAt(pos);
        link = terminalLinkAt(*emulator_, globalRowForViewportRow(cell.y()), cell.x());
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
    if (hoveredLink_.url.isEmpty())
        return;
    hoveredLink_ = TerminalLinkMatch();
    setCursor(Qt::IBeamCursor);
    update();
}

void TerminalView::updateSelectionTo(const QPoint &cell)
{
    if (!selecting_)
        return;
    selectionHead_ = QPoint(cell.x(), globalRowForViewportRow(cell.y()));
    hasSelection_ = (selectionHead_ != selectionAnchor_);
    update();
}

void TerminalView::selectWordAt(const QPoint &cell)
{
    const Row *line = lineForViewportRow(cell.y());
    if (!line || cell.x() < 0 || cell.x() >= cols_ || line->cells.size() != cols_)
        return;
    const int cls = cellWordClass(line->cells.at(cell.x()));
    int left = cell.x();
    int right = cell.x();
    if (cls == 2) {
        while (left > 0 && cellWordClass(line->cells.at(left - 1)) == 2)
            --left;
        while (right + 1 < cols_ && cellWordClass(line->cells.at(right + 1)) == 2)
            ++right;
    }
    const int selectionRow = globalRowForViewportRow(cell.y());
    selectionAnchor_ = QPoint(left, selectionRow);
    selectionHead_ = QPoint(right, selectionRow);
    hasSelection_ = true;
    selecting_ = false;
    update();
}

QString TerminalView::selectionText() const
{
    if (!hasSelection_)
        return QString();
    const auto range = normalizedSelection(selectionAnchor_, selectionHead_);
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
        for (int col = from; col <= to && col < line->cells.size(); ++col) {
            const Cell &cell = line->cells.at(col);
            if (cell.width == 0)
                continue;
            lineText.append(cell.glyph);
        }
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
    if (!hasSelection_)
        return false;
    const auto range = normalizedSelection(selectionAnchor_, selectionHead_);
    const QPoint start = range.first;
    const QPoint end = range.second;
    for (int row = start.y(); row <= end.y(); ++row) {
        const Row *line = lineForGlobalRow(row);
        if (!line || line->cells.isEmpty())
            continue;
        const int from = row == start.y() ? qBound(0, start.x(), cols_ - 1) : 0;
        const int to = row == end.y() ? qBound(0, end.x(), cols_ - 1) : cols_ - 1;
        for (int col = from; col <= to && col < line->cells.size(); ++col) {
            const Cell &cell = line->cells.at(col);
            if (cell.width == 0)
                continue;
            for (const QChar ch : cell.glyph) {
                if (!ch.isSpace())
                    return true;
            }
        }
    }
    return false;
}

void TerminalView::copySelection()
{
    if (!hasSelection_)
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
    selectionAnchor_ = QPoint(0, globalRowForViewportRow(0));
    selectionHead_ = QPoint(cols_ - 1, globalRowForViewportRow(rows_ - 1));
    hasSelection_ = true;
    selecting_ = false;
    update();
}

void TerminalView::clearScrollback()
{
    emulator_->clearScrollback();
    setScrollOffset(0);
    clearSelection();
}

void TerminalView::setSearchText(const QString &text, bool caseSensitive, bool useRegex)
{
    searchText_ = text;
    searchCaseSensitive_ = caseSensitive;
    searchRegex_ = useRegex;
    searchDirty_ = false;
    if (searchRefreshTimer_)
        searchRefreshTimer_->stop();
    if (searchText_.isEmpty()) {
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

void TerminalView::refreshSearchMatches(bool initial, bool reveal)
{
    if (searchText_.isEmpty()) {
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
    const int oldIndex = currentSearchMatch_;
    const int oldCount = static_cast<int>(searchMatches_.size());
    TerminalSearchMatch previous;
    if (oldIndex >= 0 && oldIndex < oldCount)
        previous = searchMatches_.at(oldIndex);

    QString error;
    searchMatches_ =
        findTerminalMatches(*emulator_, searchText_, searchCaseSensitive_, searchRegex_, &error);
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

void TerminalView::sendPasted(const QString &text)
{
    if (text.isEmpty() || !isSessionActive())
        return;
    // CRLF normalization can shrink the string by at most half, so anything
    // above 2x the byte budget is guaranteed to be rejected; avoid copying huge
    // clipboard contents before checking.
    if (static_cast<qint64>(text.size()) > kMaxPasteBytes * 2) {
        emit inputRejected(
            QStringLiteral("粘贴内容超过 4 MiB，已取消本次粘贴。请分块粘贴，或改用文件传输。"));
        return;
    }
    QString normalized = text;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\r"));
    normalized.replace(QLatin1Char('\n'), QLatin1Char('\r'));
    const bool bracketed = emulator_->bracketedPasteMode();
    const qint64 wrapperBytes = bracketed ? 12 : 0;
    if (utf8EncodedSizeExceeds(normalized, kMaxPasteBytes - wrapperBytes)) {
        emit inputRejected(
            QStringLiteral("粘贴内容超过 4 MiB，已取消本次粘贴。请分块粘贴，或改用文件传输。"));
        return;
    }
    QByteArray bytes;
    if (bracketed) {
        bytes.append("\x1b[200~");
        bytes.append(normalized.toUtf8());
        bytes.append("\x1b[201~");
    } else {
        bytes = normalized.toUtf8();
    }
    if (bytes.size() > kMaxPasteBytes) {
        emit inputRejected(
            QStringLiteral("粘贴内容超过 4 MiB，已取消本次粘贴。请分块粘贴，或改用文件传输。"));
        return;
    }
    if (pendingInputBytes() + bytes.size() > kMaxQueuedInputBytes) {
        emit inputRejected(
            QStringLiteral("终端当前输入积压较多，已取消本次粘贴。请稍后重试。"));
        return;
    }
    scrollToBottom();
    clearSelection();
    resetCursorBlink();
    writeRaw(bytes);
}

void TerminalView::pasteClipboard()
{
    if (!isSessionActive())
        return;
    QClipboard *clipboard = QApplication::clipboard();
    if (!clipboard)
        return;
    const QString text = clipboard->text(QClipboard::Clipboard);
    if (!text.isEmpty())
        sendPasted(text);
}

bool TerminalView::canChangeRemoteDirectoryInPlace() const
{
    return isSessionActive() && state_ != State::Starting && !isAlternateScreen()
        && (pty_ || builtin_);
}

bool TerminalView::changeRemoteDirectory(const QString &remoteDirectory)
{
    if (!isValidSessionRemoteDirectory(remoteDirectory)
        || !canChangeRemoteDirectoryInPlace()) {
        return false;
    }
    QByteArray bytes = remoteCdCommand(remoteDirectory).toUtf8();
    bytes.replace('\n', '\r');
    scrollToBottom();
    clearSelection();
    resetCursorBlink();
    writeRaw(bytes);
    return true;
}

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
        for (const Cell &cell : line.cells) {
            if (cell.width == 0)
                continue;
            text.append(cell.glyph.isEmpty() ? QStringLiteral(" ") : cell.glyph);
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

QString extractPromptDirectory(const QString &line, bool allowHeaderOnly)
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

} // namespace

QString TerminalView::promptDirectory() const
{
    if (!emulator_ || emulator_->isAlternateScreen() || emulator_->rows() <= 0)
        return QString();
    int startRow = -1;
    const QString currentLine =
        logicalScreenRowText(*emulator_, emulator_->cursorY(), &startRow);
    const QString direct = extractPromptDirectory(currentLine, false);
    if (!direct.isEmpty())
        return direct;
    static const QRegularExpression barePromptLine(
        QStringLiteral("^(?:\\([^()\\r\\n]{1,64}\\)\\s+)?[#$%\\x{276F}>](?:\\s|$)"));
    if (startRow > 0 && barePromptLine.match(currentLine.trimmed()).hasMatch()) {
        const QString headerLine = logicalScreenRowText(*emulator_, startRow - 1, nullptr);
        return extractPromptDirectory(headerLine, true);
    }
    return QString();
}

void TerminalView::focusTerminal()
{
    setFocus(Qt::OtherFocusReason);
}

void TerminalView::writeRaw(const QByteArray &data, bool terminalReply)
{
    if (data.isEmpty() || (!pty_ && !builtin_))
        return;
    if (!terminalReply && !sendingInitialInput_ && !initialInput_.isEmpty()) {
        if (initialInputTimer_)
            initialInputTimer_->stop();
        initialInput_.clear();
    }
    const qint64 queued = pendingInputBytes();
    if (terminalReply) {
        if (queued + data.size() > kMaxQueuedInputBytes + kMaxTerminalReplyBytes)
            return;
    } else if (queued + data.size() > kMaxQueuedInputBytes) {
        notifyInputQueueFull();
        return;
    }
    if (pendingInputOffset_ > 0
        && (pendingInputOffset_ >= 256 * 1024
            || pendingInputOffset_ * 2 >= pendingInput_.size())) {
        pendingInput_.remove(0, pendingInputOffset_);
        pendingInputOffset_ = 0;
    }
    pendingInput_.append(data);
    flushPendingInput();
}

void TerminalView::consumePendingInput(int bytes)
{
    if (bytes <= 0)
        return;
    const int remaining =
        qMax(0, pendingInput_.size() - pendingInputOffset_);
    pendingInputOffset_ += qMin(bytes, remaining);
    if (pendingInputOffset_ >= pendingInput_.size()) {
        pendingInput_.clear();
        pendingInputOffset_ = 0;
    } else if (pendingInputOffset_ >= 256 * 1024
               && pendingInputOffset_ * 2 >= pendingInput_.size()) {
        pendingInput_.remove(0, pendingInputOffset_);
        pendingInputOffset_ = 0;
    }
}

void TerminalView::flushPendingInput()
{
    if (flushingInput_ || pendingInputBytes() <= 0 || (!pty_ && !builtin_))
        return;
    flushingInput_ = true;
    if (pty_) {
        while (pendingInputBytes() > 0) {
            const qint64 capacity = pty_->writeCapacity();
            if (capacity <= 0)
                break;
            const qint64 size = qMin<qint64>(
                kInputChunkBytes, qMin<qint64>(capacity, pendingInputBytes()));
            if (size <= 0)
                break;
            const QByteArray chunk =
                pendingInput_.mid(pendingInputOffset_, static_cast<int>(size));
            if (!pty_->write(chunk))
                break;
            consumePendingInput(chunk.size());
        }
    } else if (builtin_ && inFlightInputBytes_ == 0) {
        const qint64 capacity =
            BuiltinSshBackend::maxInputBufferBytes() - builtinInputPending_;
        if (capacity > 0) {
            const qint64 size = qMin<qint64>(
                kInputChunkBytes, qMin<qint64>(capacity, pendingInputBytes()));
            if (size > 0) {
                const QByteArray chunk =
                    pendingInput_.mid(pendingInputOffset_, static_cast<int>(size));
                inFlightInputBytes_ = size;
                builtin_->write(chunk);
            }
        }
    }
    flushingInput_ = false;
}

void TerminalView::clearPendingInput()
{
    pendingInput_.clear();
    pendingInputOffset_ = 0;
    inFlightInputBytes_ = 0;
    builtinInputPending_ = 0;
    flushingInput_ = false;
}

void TerminalView::notifyInputQueueFull()
{
    if (inputRejectCooldown_.isValid() && inputRejectCooldown_.elapsed() < 2000)
        return;
    inputRejectCooldown_.restart();
    emit inputRejected(
        QStringLiteral("终端输入积压过多，新增输入未发送。请等待当前输入处理后再试。"));
}

void TerminalView::onBuiltinInputBufferChanged(qint64 pendingBytes, qint64 acceptedBytes)
{
    builtinInputPending_ = qMax<qint64>(0, pendingBytes);
    if (acceptedBytes > 0 && inFlightInputBytes_ > 0) {
        const qint64 consume = qMin(acceptedBytes, inFlightInputBytes_);
        const qint64 removable = qMin<qint64>(consume, pendingInputBytes());
        if (removable > 0)
            consumePendingInput(static_cast<int>(removable));
        inFlightInputBytes_ -= consume;
        if (inFlightInputBytes_ < 0)
            inFlightInputBytes_ = 0;
    }
    flushPendingInput();
}

void TerminalView::onBuiltinInputRejected()
{
    inFlightInputBytes_ = 0;
    flushPendingInput();
}

int TerminalView::xtermModifierParam(Qt::KeyboardModifiers modifiers) const
{
    int param = 1;
    if (modifiers & Qt::ShiftModifier)
        param += 1;
    if (terminalAltDown(modifiers))
        param += 2;
    if (terminalControlDown(modifiers))
        param += 4;
    return param;
}

QByteArray TerminalView::encodeKey(QKeyEvent *event) const
{
    const int key = event->key();
    const Qt::KeyboardModifiers modifiers = event->modifiers();
    const bool ctrl = terminalControlDown(modifiers);
    const bool alt = terminalAltDown(modifiers);
    const bool shift = modifiers.testFlag(Qt::ShiftModifier);
    const bool command = terminalCommandDown(modifiers);
    const bool groupSwitch = modifiers.testFlag(Qt::GroupSwitchModifier);
    const QString text = event->text();
    if (command)
        return QByteArray();
    const bool appCursor = emulator_->applicationCursorKeys();
    const int param = xtermModifierParam(modifiers);

    auto csiFinal = [&](char final) -> QByteArray {
        return QByteArray("\x1b[") + QByteArray(1, final);
    };
    auto cursorKey = [&](char finalChar) -> QByteArray {
        if (param == 1) {
            if (appCursor)
                return QByteArray("\x1bO") + QByteArray(1, finalChar);
            return QByteArray("\x1b[") + QByteArray(1, finalChar);
        }
        return QByteArray("\x1b[1;") + QByteArray::number(param) + QByteArray(1, finalChar);
    };
    auto tildeKey = [&](int code) -> QByteArray {
        if (param == 1)
            return QByteArray("\x1b[") + QByteArray::number(code) + "~";
        return QByteArray("\x1b[") + QByteArray::number(code) + ";" + QByteArray::number(param)
            + "~";
    };
    auto withAlt = [&](const QByteArray &sequence) -> QByteArray {
        if (alt && !ctrl)
            return QByteArray("\x1b") + sequence;
        return sequence;
    };

    if (groupSwitch && !text.isEmpty())
        return text.toUtf8();
    if (ctrl && alt && !text.isEmpty() && text.at(0).unicode() > 0x7f)
        return text.toUtf8();

    switch (key) {
    case Qt::Key_Return:
    case Qt::Key_Enter:
        return withAlt(QByteArrayLiteral("\r"));
    case Qt::Key_Tab:
        if (shift)
            return QByteArrayLiteral("\x1b[Z");
        return withAlt(QByteArrayLiteral("\t"));
    case Qt::Key_Backtab:
        return QByteArrayLiteral("\x1b[Z");
    case Qt::Key_Backspace:
        if (ctrl)
            return alt ? QByteArrayLiteral("\x1b\x08") : QByteArrayLiteral("\x08");
        return alt ? QByteArrayLiteral("\x1b\x7f") : QByteArrayLiteral("\x7f");
    case Qt::Key_Escape:
        return QByteArrayLiteral("\x1b");
    case Qt::Key_Up:
        return cursorKey('A');
    case Qt::Key_Down:
        return cursorKey('B');
    case Qt::Key_Right:
        return cursorKey('C');
    case Qt::Key_Left:
        return cursorKey('D');
    case Qt::Key_Home:
        if (param == 1) {
            if (appCursor)
                return QByteArrayLiteral("\x1bOH");
            return csiFinal('H');
        }
        return QByteArray("\x1b[1;") + QByteArray::number(param) + "H";
    case Qt::Key_End:
        if (param == 1) {
            if (appCursor)
                return QByteArrayLiteral("\x1bOF");
            return csiFinal('F');
        }
        return QByteArray("\x1b[1;") + QByteArray::number(param) + "F";
    case Qt::Key_Insert:
        return tildeKey(2);
    case Qt::Key_Delete:
        return tildeKey(3);
    case Qt::Key_PageUp:
        return tildeKey(5);
    case Qt::Key_PageDown:
        return tildeKey(6);
    case Qt::Key_F1:
        return param == 1 ? QByteArrayLiteral("\x1bOP")
                          : QByteArray("\x1b[1;") + QByteArray::number(param) + "P";
    case Qt::Key_F2:
        return param == 1 ? QByteArrayLiteral("\x1bOQ")
                          : QByteArray("\x1b[1;") + QByteArray::number(param) + "Q";
    case Qt::Key_F3:
        return param == 1 ? QByteArrayLiteral("\x1bOR")
                          : QByteArray("\x1b[1;") + QByteArray::number(param) + "R";
    case Qt::Key_F4:
        return param == 1 ? QByteArrayLiteral("\x1bOS")
                          : QByteArray("\x1b[1;") + QByteArray::number(param) + "S";
    case Qt::Key_F5:
        return tildeKey(15);
    case Qt::Key_F6:
        return tildeKey(17);
    case Qt::Key_F7:
        return tildeKey(18);
    case Qt::Key_F8:
        return tildeKey(19);
    case Qt::Key_F9:
        return tildeKey(20);
    case Qt::Key_F10:
        return tildeKey(21);
    case Qt::Key_F11:
        return tildeKey(23);
    case Qt::Key_F12:
        return tildeKey(24);
    default:
        break;
    }

    if (ctrl && key >= Qt::Key_A && key <= Qt::Key_Z) {
        QByteArray out(1, static_cast<char>(key - Qt::Key_A + 1));
        if (alt)
            out.prepend('\x1b');
        return out;
    }
    if (ctrl) {
        int code = -1;
        switch (key) {
        case Qt::Key_Space:
        case Qt::Key_At:
            code = 0x00;
            break;
        case Qt::Key_BracketLeft:
            code = 0x1b;
            break;
        case Qt::Key_Backslash:
            code = 0x1c;
            break;
        case Qt::Key_BracketRight:
            code = 0x1d;
            break;
        case Qt::Key_AsciiCircum:
            code = 0x1e;
            break;
        case Qt::Key_Underscore:
        case Qt::Key_Slash:
            code = 0x1f;
            break;
        case Qt::Key_Question:
            code = 0x7f;
            break;
        default:
            break;
        }
        if (code >= 0) {
            QByteArray out(1, static_cast<char>(code));
            if (alt)
                out.prepend('\x1b');
            return out;
        }
    }

    if (text.isEmpty())
        return QByteArray();
    const QChar first = text.at(0);
    if (first.unicode() < 0x20 || first.unicode() == 0x7f)
        return QByteArray();
    if (ctrl)
        return QByteArray();
    if (alt)
        return QByteArray("\x1b") + text.toUtf8();
    return text.toUtf8();
}

bool TerminalView::handleClipboardShortcut(QKeyEvent *event)
{
    const Qt::KeyboardModifiers modifiers = event->modifiers();
    const QKeySequence eventSequence(int(modifiers) | event->key());
    QKeySequence copySequence(effectiveShortcutKeys(QStringLiteral("copy"), shortcuts_.value(QStringLiteral("copy"))).value(0));
    QKeySequence pasteSequence(effectiveShortcutKeys(QStringLiteral("paste"), shortcuts_.value(QStringLiteral("paste"))).value(0));
    if (!copySequence.isEmpty() && eventSequence == copySequence) {
        if (hasSelection_)
            copySelection();
        event->accept();
        return true;
    }
    if (!pasteSequence.isEmpty() && eventSequence == pasteSequence) {
        pasteClipboard();
        event->accept();
        return true;
    }
    const bool ctrl = modifiers.testFlag(Qt::ControlModifier);
    const bool shift = modifiers.testFlag(Qt::ShiftModifier);
    if (ctrl && event->key() == Qt::Key_Insert) {
        if (hasSelection_)
            copySelection();
        event->accept();
        return true;
    }
    if (shift && event->key() == Qt::Key_Insert) {
        pasteClipboard();
        event->accept();
        return true;
    }
    return false;
}

void TerminalView::setShortcutConfig(const QMap<QString, ShortcutState> &shortcuts)
{
    shortcuts_ = shortcuts;
}

void TerminalView::handleKeyPress(QKeyEvent *event)
{
    if (!isSessionActive()) {
        event->ignore();
        return;
    }
    const QByteArray encoded = encodeKey(event);
    if (encoded.isEmpty()) {
        event->ignore();
        return;
    }
    scrollToBottom();
    clearSelection();
    resetCursorBlink();
    writeRaw(encoded);
    event->accept();
}

void TerminalView::keyPressEvent(QKeyEvent *event)
{
    if (handleClipboardShortcut(event))
        return;
    handleKeyPress(event);
}

bool TerminalView::focusNextPrevChild(bool next)
{
    Q_UNUSED(next);
    return false;
}

void TerminalView::focusInEvent(QFocusEvent *event)
{
    QWidget::focusInEvent(event);
    resetCursorBlink();
    if (emulator_->focusEventsMode() && isSessionActive())
        writeRaw(QByteArrayLiteral("\x1b[I"));
    emit focusGainedTerminal();
    update();
}

void TerminalView::focusOutEvent(QFocusEvent *event)
{
    QWidget::focusOutEvent(event);
    if (emulator_->focusEventsMode() && isSessionActive())
        writeRaw(QByteArrayLiteral("\x1b[O"));
    updateBlinkState();
    update();
}

bool TerminalView::looksLikeAppMouse(Qt::KeyboardModifiers modifiers) const
{
    return emulator_->mouseTrackingMode() != 0
        && !modifiers.testFlag(Qt::ShiftModifier) && scrollOffset_ == 0
        && isSessionActive();
}

void TerminalView::mousePressEvent(QMouseEvent *event)
{
    setFocus(Qt::MouseFocusReason);
    pressedLink_ = TerminalLinkMatch();
    if (event->button() == Qt::RightButton) {
        event->ignore();
        return;
    }
    const QPointF pos = mouseLocalPosition(event);
    const QPoint cell = cellAt(pos);
    const bool shift = event->modifiers().testFlag(Qt::ShiftModifier);
    if (event->button() == Qt::LeftButton && !shift
        && pos.x() >= kPadLeft && pos.y() >= kPadTop
        && pos.x() < kPadLeft + cols_ * cellWidth_
        && pos.y() < kPadTop + rows_ * cellHeight_) {
        pressedLink_ =
            terminalLinkAt(*emulator_, globalRowForViewportRow(cell.y()), cell.x());
    }
    const bool linkPress = !pressedLink_.url.isEmpty();
    if (looksLikeAppMouse(event->modifiers()) && !linkPress
        && (event->button() == Qt::LeftButton || event->button() == Qt::MiddleButton)) {
        lastMouseCell_ = cell;
        updateAppMouse(pos, event->buttons(), event->button(), true, false, event->modifiers());
        event->accept();
        return;
    }
    if (event->button() == Qt::MiddleButton) {
        QClipboard *clipboard = QApplication::clipboard();
        if (clipboard && isSessionActive()) {
            const QString selection = clipboard->text(QClipboard::Selection);
            if (!selection.isEmpty())
                sendPasted(selection);
        }
        event->accept();
        return;
    }
    if (event->button() != Qt::LeftButton) {
        event->ignore();
        return;
    }

    const int selectionRow = globalRowForViewportRow(cell.y());
    if (terminalSettings_.copyOnSelect && hasSelection_ && !shift && !linkPress
        && selectionContains(selectionRow, cell.x())) {
        copySelection();
        clearSelection();
        update();
        event->accept();
        return;
    }
    if (shift && hasSelection_) {
        selectionHead_ = QPoint(cell.x(), selectionRow);
        selecting_ = true;
        update();
    } else {
        selectionAnchor_ = QPoint(cell.x(), selectionRow);
        selectionHead_ = selectionAnchor_;
        hasSelection_ = false;
        selecting_ = true;
        update();
    }
    event->accept();
}

void TerminalView::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton) {
        event->ignore();
        return;
    }
    const QPointF pos = mouseLocalPosition(event);
    if (looksLikeAppMouse(event->modifiers())) {
        updateAppMouse(pos, event->buttons(), Qt::LeftButton, true, false, event->modifiers());
        event->accept();
        return;
    }
    const QPoint cell = cellAt(pos);
    selectWordAt(cell);
    event->accept();
}

void TerminalView::updateAppMouse(const QPointF &pos, Qt::MouseButtons buttons,
                                  Qt::MouseButton button, bool press, bool release,
                                  Qt::KeyboardModifiers modifiers)
{
    Q_UNUSED(buttons);
    const int mode = emulator_->mouseTrackingMode();
    if (mode == 0 || !isSessionActive())
        return;
    const QPoint cell = cellAt(pos);
    auto buttonIndex = [](Qt::MouseButton b) {
        switch (b) {
        case Qt::LeftButton: return 0;
        case Qt::MiddleButton: return 1;
        case Qt::RightButton: return 2;
        default: return -1;
        }
    };
    if (press) {
        const int idx = buttonIndex(button);
        if (idx < 0)
            return;
        mouseReportButton_ = idx;
        const QByteArray encoded = encodeMouse(idx, cell.x(), cell.y(), true, false, modifiers);
        if (!encoded.isEmpty())
            writeRaw(encoded);
    } else if (release) {
        if (mouseReportButton_ < 0 || buttonIndex(button) != mouseReportButton_)
            return;
        const QByteArray encoded =
            encodeMouse(mouseReportButton_, cell.x(), cell.y(), false, false, modifiers);
        if (!encoded.isEmpty())
            writeRaw(encoded);
        mouseReportButton_ = -1;
    } else {
        if (mouseReportButton_ >= 0 && (mode == 1002 || mode == 1003)) {
            const QByteArray encoded = encodeMouse(mouseReportButton_ + 32, cell.x(), cell.y(),
                                                   true, true, modifiers);
            if (!encoded.isEmpty())
                writeRaw(encoded);
        } else if (mouseReportButton_ < 0 && mode == 1003) {
            const QByteArray encoded = encodeMouse(35, cell.x(), cell.y(), true, true, modifiers);
            if (!encoded.isEmpty())
                writeRaw(encoded);
        }
    }
}

QByteArray TerminalView::encodeMouse(int button, int col, int row, bool press, bool motion,
                                     Qt::KeyboardModifiers modifiers) const
{
    int modBits = 0;
    if (modifiers.testFlag(Qt::ShiftModifier))
        modBits |= 4;
    if (terminalAltDown(modifiers))
        modBits |= 8;
    if (terminalControlDown(modifiers))
        modBits |= 16;
    col = qBound(0, col, cols_ - 1);
    row = qBound(0, row, rows_ - 1);
    if (emulator_->sgrMouseMode()) {
        QByteArray out = "\x1b[<";
        out.append(QByteArray::number(button + modBits));
        out.append(';');
        out.append(QByteArray::number(col + 1));
        out.append(';');
        out.append(QByteArray::number(row + 1));
        out.append((press || motion) ? 'M' : 'm');
        return out;
    }
    int encodedButton = button;
    if (!press && !motion)
        encodedButton = 3;
    const int cb = 32 + encodedButton + modBits;
    const int cx = 32 + col + 1;
    const int cy = 32 + row + 1;
    if (cb > 255 || cx > 255 || cy > 255)
        return QByteArray();
    QByteArray out;
    out.reserve(6);
    out.append("\x1b[M");
    out.append(static_cast<char>(cb));
    out.append(static_cast<char>(cx));
    out.append(static_cast<char>(cy));
    return out;
}

void TerminalView::mouseMoveEvent(QMouseEvent *event)
{
    const QPointF pos = mouseLocalPosition(event);
    if (event->buttons() == Qt::NoButton)
        updateHoveredLink(pos);
    else
        clearHoveredLink();
    const int mode = emulator_->mouseTrackingMode();
    if (looksLikeAppMouse(event->modifiers())) {
        const bool buttonHeld = mouseReportButton_ >= 0;
        if ((buttonHeld && (mode == 1002 || mode == 1003)) || (!buttonHeld && mode == 1003)) {
            const QPoint cell = cellAt(pos);
            if (cell != lastMouseCell_) {
                lastMouseCell_ = cell;
                updateAppMouse(pos, event->buttons(), Qt::NoButton, false, false,
                               event->modifiers());
            }
        }
        event->accept();
        return;
    }
    if (selecting_ && event->buttons().testFlag(Qt::LeftButton)) {
        updateSelectionTo(cellAt(pos));
        event->accept();
        return;
    }
    event->ignore();
}

void TerminalView::mouseReleaseEvent(QMouseEvent *event)
{
    const TerminalLinkMatch pressedLink = pressedLink_;
    pressedLink_ = TerminalLinkMatch();
    if (mouseReportButton_ >= 0
        && (event->button() == Qt::LeftButton || event->button() == Qt::MiddleButton)) {
        updateAppMouse(mouseLocalPosition(event), event->buttons(), event->button(), false, true,
                       event->modifiers());
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && selecting_) {
        selecting_ = false;
        if (!hasSelection_) {
            selectionAnchor_ = QPoint();
            selectionHead_ = QPoint();
            if (!pressedLink.url.isEmpty()) {
                update();
                emit urlActivated(pressedLink.url);
                event->accept();
                return;
            }
        }
        update();
        event->accept();
        return;
    }
    event->ignore();
}

void TerminalView::wheelEvent(QWheelEvent *event)
{
    const int delta = event->angleDelta().y();
    if (delta == 0) {
        event->ignore();
        return;
    }
    if (looksLikeAppMouse(event->modifiers()) && !terminalControlDown(event->modifiers())) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        const QPoint cell = cellAt(event->position());
#else
        const QPoint cell = cellAt(event->posF());
#endif
        const int button = delta > 0 ? 64 : 65;
        const QByteArray encoded = encodeMouse(button, cell.x(), cell.y(), true, false,
                                               event->modifiers());
        if (!encoded.isEmpty())
            writeRaw(encoded);
        event->accept();
        return;
    }
    if (emulator_->isAlternateScreen()) {
        event->accept();
        return;
    }
    wheelRemainder_ += delta;
    const int notches = wheelRemainder_ / 120;
    wheelRemainder_ -= notches * 120;
    if (notches == 0) {
        event->accept();
        return;
    }
    setScrollOffset(scrollOffset_ + notches * kLinesPerWheelNotch);
    event->accept();
}

void TerminalView::leaveEvent(QEvent *event)
{
    clearHoveredLink();
    pressedLink_ = TerminalLinkMatch();
    QWidget::leaveEvent(event);
}

void TerminalView::contextMenuEvent(QContextMenuEvent *event)
{
    if (terminalSettings_.rightClickPaste && isSessionActive()
        && event->reason() == QContextMenuEvent::Mouse
        && !event->modifiers().testFlag(Qt::ShiftModifier)) {
        setFocus(Qt::MouseFocusReason);
        pasteClipboard();
        event->accept();
        return;
    }

    const Theme &t = theme();
    QPointer<TerminalView> self(this);
    QMenu menu;
    const QPoint linkCell = cellAt(QPointF(event->pos()));
    const QUrl linkUrl =
        terminalUrlAt(*emulator_, globalRowForViewportRow(linkCell.y()), linkCell.x());
    QAction *openLink = nullptr;
    if (!linkUrl.isEmpty()) {
        openLink = menu.addAction(makeIcon(IconType::Link, t.textSecondary, 16),
                                  QStringLiteral("打开链接"));
        menu.addSeparator();
    }
  QAction *copy = menu.addAction(makeIcon(IconType::Copy, t.textSecondary, 16),
                                    QStringLiteral("复制"));
    copy->setShortcut(QKeySequence(shortcutTexts(QStringLiteral("copy"), shortcuts_).value(0)));
    copy->setEnabled(hasSelection_ && hasNonWhitespaceSelection());
    QAction *paste = menu.addAction(makeIcon(IconType::Paste, t.textSecondary, 16),
                                     QStringLiteral("粘贴"));
    paste->setShortcut(QKeySequence(shortcutTexts(QStringLiteral("paste"), shortcuts_).value(0)));
    const QClipboard *clipboard = QApplication::clipboard();
    const QMimeData *clipboardMime =
        clipboard ? clipboard->mimeData(QClipboard::Clipboard) : nullptr;
    const bool canPaste = isSessionActive() && clipboardMime && clipboardMime->hasText();
    paste->setEnabled(canPaste);
    QAction *find = menu.addAction(makeIcon(IconType::Search, t.textSecondary, 16),
                                   QStringLiteral("查找…"));
    find->setShortcut(QKeySequence(shortcutTexts(QStringLiteral("find"), shortcuts_).value(0)));
    QAction *selectAllAction = menu.addAction(QStringLiteral("全选"));
    selectAllAction->setEnabled(rows_ > 0 && cols_ > 0);
    QAction *clear = menu.addAction(makeIcon(IconType::Trash, t.textSecondary, 16),
                                     QStringLiteral("清空回滚缓冲区"));
    clear->setEnabled(emulator_->historySize() > 0);
    menu.addSeparator();
    QAction *splitRight = menu.addAction(makeIcon(IconType::SplitRight, t.textSecondary, 16),
                                          QStringLiteral("向右分割"));
    splitRight->setShortcut(QKeySequence(shortcutTexts(QStringLiteral("split-right"), shortcuts_).value(0)));
    QAction *splitDown = menu.addAction(makeIcon(IconType::SplitDown, t.textSecondary, 16),
                                         QStringLiteral("向下分割"));
    splitDown->setShortcut(QKeySequence(shortcutTexts(QStringLiteral("split-down"), shortcuts_).value(0)));
    QAction *openSftp = nullptr;
    if (!currentSpec_.isLocal) {
        openSftp = menu.addAction(makeIcon(IconType::FolderOpen, t.textSecondary, 16),
                                  QStringLiteral("在 SFTP 中打开"));
        openSftp->setEnabled(currentSpec_.hasSshSnapshot);
    }
    menu.addSeparator();
    QAction *reconnect = menu.addAction(makeIcon(IconType::Reconnect, t.textSecondary, 16),
                                         QStringLiteral("重新连接"));
    QAction *close = menu.addAction(makeIcon(IconType::Close, t.textSecondary, 16),
                                     QStringLiteral("关闭窗格"));
    close->setShortcut(QKeySequence(shortcutTexts(QStringLiteral("close-pane"), shortcuts_).value(0)));

    QAction *chosen = menu.exec(event->globalPos());
    if (!self || !chosen)
        return;
    if (chosen == openLink)
        emit urlActivated(linkUrl);
    else if (chosen == copy)
        copySelection();
    else if (chosen == paste)
        pasteClipboard();
    else if (chosen == find)
        emit searchRequested();
    else if (chosen == selectAllAction)
        selectAll();
    else if (chosen == clear)
        clearScrollback();
    else if (chosen == splitRight)
        emit splitRequested(Qt::Horizontal);
    else if (chosen == splitDown)
        emit splitRequested(Qt::Vertical);
    else if (openSftp && chosen == openSftp)
        emit sftpRequested();
    else if (chosen == reconnect)
        emit reconnectRequested();
    else if (chosen == close)
        emit closePaneRequested();
}

void TerminalView::dragEnterEvent(QDragEnterEvent *event)
{
    const QStringList files = localFilesFromDrop(event->mimeData());
    if (currentSpec_.isLocal || !currentSpec_.hasSshSnapshot || files.isEmpty()
        || !acceptLocalFileCopy(event)) {
        event->ignore();
    }
}

void TerminalView::dragMoveEvent(QDragMoveEvent *event)
{
    const QStringList files = localFilesFromDrop(event->mimeData());
    if (currentSpec_.isLocal || !currentSpec_.hasSshSnapshot || files.isEmpty()
        || !acceptLocalFileCopy(event)) {
        event->ignore();
    }
}

void TerminalView::dropEvent(QDropEvent *event)
{
    const QStringList files = localFilesFromDrop(event->mimeData());
    if (currentSpec_.isLocal || !currentSpec_.hasSshSnapshot || files.isEmpty()) {
        event->ignore();
        return;
    }
    if (!acceptLocalFileCopy(event)) {
        event->ignore();
        return;
    }
    emit localFilesDropped(files);
}

void TerminalView::inputMethodEvent(QInputMethodEvent *event)
{
    if (!event->commitString().isEmpty() && isSessionActive()) {
        const QString commit = event->commitString();
        imePreedit_.clear();
        scrollToBottom();
        clearSelection();
        resetCursorBlink();
        writeRaw(commit.toUtf8());
        event->accept();
        update();
        return;
    }
    imePreedit_ = event->preeditString();
    update();
    event->accept();
}

QVariant TerminalView::inputMethodQuery(Qt::InputMethodQuery query) const
{
    switch (query) {
    case Qt::ImEnabled:
        return true;
    case Qt::ImCursorRectangle: {
        const int x = static_cast<int>(kPadLeft + emulator_->cursorX() * cellWidth_);
        const int y = static_cast<int>(kPadTop + emulator_->cursorY() * cellHeight_);
        return QRectF(x, y, cellWidth_, cellHeight_);
    }
    case Qt::ImFont:
        return baseFont_;
    case Qt::ImCursorPosition:
    case Qt::ImAnchorPosition:
        return 0;
    default:
        return QWidget::inputMethodQuery(query);
    }
}

void TerminalView::paintEvent(QPaintEvent *)
{
    const Theme &t = theme();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const qreal w = width();
    const qreal h = height();
    const qreal radius = qMin<qreal>(kCornerRadius, qMin(w, h) / 2.0);
    QPainterPath shape;
    shape.moveTo(0, 0);
    shape.lineTo(w, 0);
    shape.lineTo(w, h - radius);
    shape.quadTo(w, h, w - radius, h);
    shape.lineTo(radius, h);
    shape.quadTo(0, h, 0, h - radius);
    shape.closeSubpath();
    painter.setClipPath(shape);
    painter.fillRect(rect(), t.terminalBg);

    if (cols_ < 1 || rows_ < 1)
        return;

    const qreal lineOffset = (cellHeight_ - fontLineHeight_) / 2.0 + fontAscent_;
    const auto range = normalizedSelection(selectionAnchor_, selectionHead_);
    const QPoint selStart = range.first;
    const QPoint selEnd = range.second;
    const int selStartViewport = viewportRowForGlobalRow(selStart.y());
    const int selEndViewport = viewportRowForGlobalRow(selEnd.y());
    const QColor selectionColor = [&]() {
        QColor c = t.selection;
        c.setAlpha(t.light ? 70 : 88);
        return c;
    }();

    for (int row = 0; row < rows_; ++row) {
        const Row *line = lineForViewportRow(row);
        if (!line)
            continue;
        const qreal top = kPadTop + row * cellHeight_;
        const qreal baseline = top + lineOffset;

        // 1. Background colors, grouped into runs.
        painter.setRenderHint(QPainter::Antialiasing, false);
        int col = 0;
        while (col < cols_) {
            const QColor background = effectiveBackground(line->cells.at(col));
            const int start = col;
            while (col + 1 < cols_
                   && effectiveBackground(line->cells.at(col + 1)) == background) {
                ++col;
            }
            if (background != t.terminalBg) {
                painter.fillRect(QRectF(kPadLeft + start * cellWidth_, top,
                                        (col - start + 1) * cellWidth_, cellHeight_),
                                 background);
            }
            ++col;
        }

        // 2. Selection overlay.
        if (hasSelection_ && row >= selStartViewport && row <= selEndViewport) {
            const int from =
                row == selStartViewport ? qBound(0, selStart.x(), cols_ - 1) : 0;
            const int to =
                row == selEndViewport ? qBound(0, selEnd.x(), cols_ - 1) : cols_ - 1;
            if (to >= from) {
                painter.fillRect(QRectF(kPadLeft + from * cellWidth_, top,
                                        (to - from + 1) * cellWidth_, cellHeight_),
                                 selectionColor);
            }
        }
        if (!searchSegments_.isEmpty()) {
            const int globalRow = globalRowForViewportRow(row);
            const auto first = std::lower_bound(
                searchSegments_.cbegin(), searchSegments_.cend(), globalRow,
                [](const SearchSegment &segment, int targetRow) {
                    return segment.row < targetRow;
                });
            for (auto it = first; it != searchSegments_.cend() && it->row == globalRow;
                 ++it) {
                const int from = qBound(0, it->startColumn, cols_);
                const int to = qBound(0, it->endColumn, cols_);
                if (to <= from)
                    continue;
                QColor color = t.accent;
                color.setAlpha(it->matchIndex == currentSearchMatch_
                                   ? (t.light ? 130 : 175)
                                   : (t.light ? 55 : 80));
                painter.fillRect(QRectF(kPadLeft + from * cellWidth_, top,
                                        (to - from) * cellWidth_, cellHeight_),
                                 color);
            }
        }
        painter.setRenderHint(QPainter::Antialiasing, true);

        // 3. Glyphs.
        col = 0;
        while (col < cols_) {
            const Cell &cell = line->cells.at(col);
            if (cell.attrs.hidden) {
                col += qMax(1, cell.width);
                continue;
            }
            if (cell.width == 0) {
                ++col;
                continue;
            }
            if (cell.width == 2) {
                const QColor fg = effectiveForeground(cell);
                const bool cjk = isCjkGlyph(cell.glyph);
                const QFont &font = cjk
                    ? (cell.attrs.bold
                           ? (cell.attrs.italic ? cjkBoldItalicFont_ : cjkBoldFont_)
                           : (cell.attrs.italic ? cjkItalicFont_ : cjkFont_))
                    : (cell.attrs.bold
                           ? (cell.attrs.italic ? boldItalicFont_ : boldFont_)
                           : (cell.attrs.italic ? italicFont_ : baseFont_));
                painter.setFont(font);
                painter.setPen(fg);
                const QFontMetricsF fm(font);
                const qreal textWidth = fm.horizontalAdvance(cell.glyph);
                const qreal x = kPadLeft + col * cellWidth_
                    + qMax<qreal>(0.0, (2.0 * cellWidth_ - textWidth) / 2.0);
                painter.drawText(QPointF(x, baseline), cell.glyph);
                if (cell.attrs.underline || cell.attrs.strikethrough) {
                    QPen pen(fg, 1.0);
                    painter.setPen(pen);
                    if (cell.attrs.underline) {
                        const qreal y = qMin(top + cellHeight_ - 1.5, baseline + 1.5);
                        painter.drawLine(QPointF(kPadLeft + col * cellWidth_, y),
                                         QPointF(kPadLeft + (col + 2) * cellWidth_ - 0.5, y));
                    }
                    if (cell.attrs.strikethrough) {
                        const qreal y = baseline - fontAscent_ * 0.35;
                        painter.drawLine(QPointF(kPadLeft + col * cellWidth_, y),
                                         QPointF(kPadLeft + (col + 2) * cellWidth_ - 0.5, y));
                    }
                }
                col += 2;
                continue;
            }

            // Width-1 run: group same foreground and font attributes to let
            // shaping/ligatures work across cells (JetBrains Mono, Fira Code, ...).
            const QColor fg = effectiveForeground(cell);
            const CellAttributes attrs = cell.attrs;
            const int start = col;
            QString run;
            while (col < cols_) {
                const Cell &next = line->cells.at(col);
                if (next.width != 1 || next.attrs.hidden)
                    break;
                if (next.attrs.bold != attrs.bold || next.attrs.italic != attrs.italic
                    || next.attrs.underline != attrs.underline
                    || next.attrs.strikethrough != attrs.strikethrough
                    || next.attrs.dim != attrs.dim) {
                    break;
                }
                if (effectiveForeground(next) != fg)
                    break;
                run.append(next.glyph);
                ++col;
            }
            if (run.isEmpty()) {
                ++col;
                continue;
            }
            const QFont font = attrs.bold
                ? (attrs.italic ? boldItalicFont_ : boldFont_)
                : (attrs.italic ? italicFont_ : baseFont_);
            painter.setFont(font);
            painter.setPen(fg);
            const qreal x = kPadLeft + start * cellWidth_;
            painter.drawText(QPointF(x, baseline), run);
            if (attrs.underline || attrs.strikethrough) {
                QPen pen(fg, 1.0);
                painter.setPen(pen);
                const qreal x1 = x;
                const qreal x2 = x + (col - start) * cellWidth_ - 0.5;
                if (attrs.underline) {
                    const qreal y = qMin(top + cellHeight_ - 1.5, baseline + 1.5);
                    painter.drawLine(QPointF(x1, y), QPointF(x2, y));
                }
                if (attrs.strikethrough) {
                    const qreal y = baseline - fontAscent_ * 0.35;
                    painter.drawLine(QPointF(x1, y), QPointF(x2, y));
                }
            }
        }
        if (!hoveredLink_.url.isEmpty()) {
            const int linkStartViewport =
                viewportRowForGlobalRow(hoveredLink_.startRow);
            const int linkEndViewport =
                viewportRowForGlobalRow(hoveredLink_.endRow);
            if (row >= linkStartViewport && row <= linkEndViewport) {
                const int from =
                    row == linkStartViewport ? hoveredLink_.startColumn : 0;
                const int to =
                    row == linkEndViewport ? hoveredLink_.endColumn : cols_;
                const int clippedFrom = qBound(0, from, cols_);
                const int clippedTo = qBound(0, to, cols_);
                if (clippedTo > clippedFrom) {
                    const qreal y = qMin(top + cellHeight_ - 1.5, baseline + 1.5);
                    QPen pen(t.terminalFg, 1.0);
                    painter.setPen(pen);
                    painter.drawLine(
                        QPointF(kPadLeft + clippedFrom * cellWidth_, y),
                        QPointF(kPadLeft + clippedTo * cellWidth_ - 0.5, y));
                }
            }
        }
    }

    // 4. Cursor.
    const bool showCursor = (state_ == State::Running || state_ == State::Unknown)
        && emulator_->cursorVisible()
        && scrollOffset_ == 0 && imePreedit_.isEmpty()
        && emulator_->cursorX() >= 0 && emulator_->cursorX() < cols_
        && emulator_->cursorY() >= 0 && emulator_->cursorY() < rows_;
    if (showCursor) {
        CursorStyle cursorStyle = appearance_.cursorStyle;
        if (emulator_->hasApplicationCursorStyle())
            cursorStyle = emulator_->applicationCursorStyle();
        bool blink = appearance_.cursorBlink;
        if (emulator_->cursorBlinkSetByApp())
            blink = emulator_->applicationCursorBlink();
        const bool focused = hasFocus();
        const bool cursorVisibleNow = !focused || !blink || blinkOn_;
        if (cursorVisibleNow) {
            const int cx = emulator_->cursorX();
            const int cy = emulator_->cursorY();
            const Row *line = lineForViewportRow(cy);
            const Cell *cell = (line && cx < line->cells.size()) ? &line->cells.at(cx) : nullptr;
            const qreal x = kPadLeft + cx * cellWidth_;
            const qreal top = kPadTop + cy * cellHeight_;
            const qreal baseline = top + lineOffset;
            const QColor cursorColor = t.terminalCursor;
            if (!focused) {
                QPen pen(cursorColor);
                pen.setWidthF(1.4);
                painter.setPen(pen);
                painter.setBrush(Qt::NoBrush);
                painter.drawRoundedRect(QRectF(x + 0.5, top + 0.5, cellWidth_ - 1.0,
                                               cellHeight_ - 1.0),
                                        2.0, 2.0);
            } else if (cursorStyle == CursorStyle::Bar) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(cursorColor);
                const qreal barWidth = qMax<qreal>(2.0, cellWidth_ * 0.2);
                painter.drawRoundedRect(QRectF(x, top, barWidth, cellHeight_), 1.0, 1.0);
            } else if (cursorStyle == CursorStyle::Underline) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(cursorColor);
                painter.drawRoundedRect(QRectF(x, top + cellHeight_ - 2.5, cellWidth_, 2.5),
                                        1.0, 1.0);
            } else {
                const qreal cursorWidth = (cell && cell->width == 2) ? 2.0 * cellWidth_
                                                                    : cellWidth_;
                painter.setPen(Qt::NoPen);
                painter.setBrush(cursorColor);
                painter.drawRoundedRect(QRectF(x, top, cursorWidth, cellHeight_), 1.5, 1.5);
                if (cell && cell->width != 0 && !cell->attrs.hidden
                    && !cell->glyph.trimmed().isEmpty()) {
                    const bool cjk = cell->width == 2 && isCjkGlyph(cell->glyph);
                    const QFont font = cjk
                        ? (cell->attrs.bold
                               ? (cell->attrs.italic ? cjkBoldItalicFont_ : cjkBoldFont_)
                               : (cell->attrs.italic ? cjkItalicFont_ : cjkFont_))
                        : (cell->attrs.bold
                               ? (cell->attrs.italic ? boldItalicFont_ : boldFont_)
                               : (cell->attrs.italic ? italicFont_ : baseFont_));
                    const QFontMetricsF fm(font);
                    painter.setFont(font);
                    painter.setPen(t.terminalBg);
                    qreal textX = x;
                    if (cell->width == 2) {
                        const qreal textWidth = fm.horizontalAdvance(cell->glyph);
                        textX = x + qMax<qreal>(0.0, (2.0 * cellWidth_ - textWidth) / 2.0);
                    }
                    painter.drawText(QPointF(textX, baseline), cell->glyph);
                }
            }
        }
    }

    // 5. In-progress IME composition.
    if (!imePreedit_.isEmpty() && isSessionActive()) {
        const qreal x = kPadLeft + emulator_->cursorX() * cellWidth_;
        const qreal top = kPadTop + emulator_->cursorY() * cellHeight_;
        const qreal baseline = top + lineOffset;
        painter.setFont(baseFont_);
        painter.setPen(t.accent);
        painter.drawText(QPointF(x, baseline), imePreedit_);
        const qreal width = QFontMetricsF(baseFont_).horizontalAdvance(imePreedit_);
        painter.setPen(QPen(t.accent, 1.2));
        painter.drawLine(QPointF(x, baseline + 2.0), QPointF(x + width, baseline + 2.0));
    }
}

void TerminalView::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    geometryReady_ = true;
    if (layoutFrozen_)
        return;
    recalcGrid();
    updateScrollBarGeometry();
    updateScrollBar();
    update();
}

void TerminalView::setLayoutFrozen(bool frozen)
{
    if (layoutFrozen_ == frozen)
        return;
    layoutFrozen_ = frozen;
    if (!layoutFrozen_) {
        recalcGrid();
        updateScrollBarGeometry();
        updateScrollBar();
        update();
    }
}

} // namespace zerminal
