#include "ui/Pane.h"
#include "core/QtCompat.h"
#include "core/TerminalLink.h"

#include "ui/PaneBanner.h"
#include "ui/PaneStatusBar.h"
#include "ui/IconButton.h"
#include "ui/ShortcutUtils.h"
#include "ui/SftpPanel.h"
#include "ui/TerminalSearchBar.h"
#include "ui/Theme.h"
#include "ui/ZDialog.h"

#include <QApplication>
#include <QDesktopServices>
#include <QDir>
#include <QEasingCurve>
#include <QFileInfo>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QSplitter>
#include <QSysInfo>
#include <QTimer>
#include <QVariantAnimation>
#include <QVBoxLayout>

namespace zetty {

/// Clipping wrapper used inside the pane splitter so the SFTP panel can slide
/// open at its final width without squishing its toolbars or thrashing layouts.
class SftpDrawer : public QWidget {
public:
    explicit SftpDrawer(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setContentsMargins(0, 0, 0, 0);
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    }

    void setPanel(SftpPanel *panel)
    {
        panel_ = panel;
        if (panel_) {
            panel_->setParent(this);
            panel_->setMinimumWidth(0);
            layoutPanel();
        }
    }

    void setAnimating(bool animating, int targetWidth)
    {
        animating_ = animating;
        targetWidth_ = qMax(0, targetWidth);
        setMinimumWidth(animating_ ? 0 : qMin(380, targetWidth_));
        updateGeometry();
        layoutPanel();
    }

    void updateTargetWidth(int targetWidth)
    {
        targetWidth_ = qMax(0, targetWidth);
        if (animating_)
            layoutPanel();
    }

    QSize sizeHint() const override
    {
        if (animating_)
            return QSize(targetWidth_, panel_ ? panel_->sizeHint().height() : 0);
        return panel_ ? panel_->sizeHint() : QWidget::sizeHint();
    }

    QSize minimumSizeHint() const override
    {
        if (animating_)
            return QSize(0, 0);
        return QSize(qMin(380, qMax(0, targetWidth_)),
                     panel_ ? panel_->minimumSizeHint().height() : 0);
    }

protected:
    void resizeEvent(QResizeEvent *event) override
    {
        QWidget::resizeEvent(event);
        layoutPanel();
    }

private:
    void layoutPanel()
    {
        if (!panel_)
            return;
        const int panelWidth = animating_ ? qMax(targetWidth_, width()) : width();
        panel_->setGeometry(0, 0, qMax(0, panelWidth), qMax(0, height()));
    }

    SftpPanel *panel_ = nullptr;
    bool animating_ = false;
    int targetWidth_ = 0;
};

namespace {

QString localConnectionLabel()
{
    QString user = qEnvironmentVariable("USER");
    if (user.isEmpty())
        user = qEnvironmentVariable("USERNAME");
    if (user.isEmpty())
        user = QFileInfo(QDir::homePath()).fileName();
    const QString host = QSysInfo::machineHostName();
    if (user.isEmpty() || host.isEmpty())
        return QString();
    return user + QLatin1Char('@') + host;
}

} // namespace

Pane::Pane(const SessionRequest &request, QWidget *parent)
    : QWidget(parent)
    , request_(request)
{
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setMinimumSize(240, 150);
    setAttribute(Qt::WA_StyledBackground, false);
    local_ = request.isLocal;
    displayName_ = local_ ? QCoreApplication::translate("zetty", "本地终端") : QCoreApplication::translate("zetty", "SSH 会话");

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(1, 1, 1, 1);
    layout->setSpacing(0);
    statusBar_ = new PaneStatusBar(this);
    statusBar_->setOpenFolderAvailable(local_);
    statusBar_->setOpenFolderEnabled(false);
    searchBar_ = new TerminalSearchBar(this);
    searchBar_->hide();
    contentSplitter_ = new QSplitter(Qt::Horizontal, this);
    contentSplitter_->setObjectName(QStringLiteral("paneContentSplitter"));
    contentSplitter_->setChildrenCollapsible(false);
    contentSplitter_->setHandleWidth(4);
    contentSplitter_->setOpaqueResize(true);
    view_ = new TerminalView(contentSplitter_);
    contentSplitter_->addWidget(view_);
    connect(contentSplitter_, &QSplitter::splitterMoved, this,
            [this]() { layoutBanner(); });
    layout->addWidget(statusBar_);
    layout->addWidget(searchBar_);
    layout->addWidget(contentSplitter_, 1);
    connect(view_, &TerminalView::gridResized, statusBar_, &PaneStatusBar::setGridSize);

    banner_ = new PaneBanner(this);
    banner_->hide();

    connect(statusBar_, &PaneStatusBar::activated, this, &Pane::activatePane);
    connect(statusBar_, &PaneStatusBar::reconnectRequested, this,
            [this]() { emit reconnectRequested(this); });
    connect(statusBar_, &PaneStatusBar::openFolderRequested, this, [this]() {
        if (!local_ || !view_ || !view_->isSessionActive())
            return;
        const QString directory = view_->localWorkingDirectory();
        if (!directory.isEmpty())
            emit openLocalDirectoryRequested(directory);
    });
    connect(statusBar_, &PaneStatusBar::dragStarted, this,
            [this](const QPoint &globalPos) { emit paneDragStarted(this, globalPos); });
    connect(statusBar_, &PaneStatusBar::dragMoved, this,
            [this](const QPoint &globalPos) { emit paneDragMoved(this, globalPos); });
    connect(statusBar_, &PaneStatusBar::dragFinished, this,
            [this](const QPoint &globalPos) { emit paneDragFinished(this, globalPos); });
    connect(statusBar_, &PaneStatusBar::sftpRequested, this, [this]() {
        if (sftpPanel_ && sftpAnimationMode_ != SftpAnimationMode::Closing) {
            if (sftpPanel_->hasPendingEdits()
                && !ZDialog::confirm(
                    this, QCoreApplication::translate("zetty", "关闭 SFTP"),
                    QCoreApplication::translate("zetty", "仍有 %1 个文件的本地修改尚未上传完成。\n"
                                   "关闭侧栏后将停止自动上传并清理临时文件。\n\n继续关闭？")
                        .arg(sftpPanel_->pendingEditCount()),
                    QCoreApplication::translate("zetty", "继续关闭"))) {
                return;
            }
            closeSftpPanel(true);
        } else {
            emit sftpRequested(this);
        }
    });
    connect(statusBar_, &PaneStatusBar::splitRightRequested, this, [this]() {
        emit splitRequested(this, Qt::Horizontal, request_);
    });
    connect(statusBar_, &PaneStatusBar::splitDownRequested, this, [this]() {
        emit splitRequested(this, Qt::Vertical, request_);
    });
    connect(statusBar_, &PaneStatusBar::maximizeRequested, this,
            [this]() { emit maximizeRequested(this); });
    connect(statusBar_, &PaneStatusBar::closeRequested, this,
            [this]() { emit closeRequested(this); });
    connect(view_, &TerminalView::stateChanged, this, &Pane::onViewStateChanged);
    connect(view_, &TerminalView::sessionEstablished, this, [this]() {
        if (!hasPendingSftpSpec_)
            return;
        const SftpLaunchSpec pending = pendingSftpSpec_;
        hasPendingSftpSpec_ = false;
        pendingSftpSpec_ = SftpLaunchSpec();
        if (!sftpPanel_)
            return;
        sftpSpec_ = pending;
        sftpPanel_->updateLaunchSpec(pending);
    });
    connect(view_, &TerminalView::inputRejected, this, [this](const QString &message) {
        QPointer<Pane> guard(this);
        QTimer::singleShot(0, this, [guard, message]() {
            if (guard)
                ZDialog::warning(guard.data(), QCoreApplication::translate("zetty", "终端输入"), message);
        });
    });
    connect(view_, &TerminalView::connectionStatusChanged, this,
            [this]() {
                updateStatusBar();
                updateConnectionBanner();
            });
    connect(view_, &TerminalView::titleChanged, this, &Pane::onViewTitleChanged);
    connect(view_, &TerminalView::splitRequested, this,
            [this](Qt::Orientation orientation) {
                emit splitRequested(this, orientation, request_);
            });
    connect(view_, &TerminalView::sftpRequested, this,
            [this]() {
                if (!local_)
                    emit sftpRequested(this);
            });
    connect(view_, &TerminalView::closePaneRequested, this,
            [this]() { emit closeRequested(this); });
    connect(view_, &TerminalView::reconnectRequested, this,
            [this]() { emit reconnectRequested(this); });
    connect(view_, &TerminalView::reconnectWithProxyRequested, this,
            [this]() { emit reconnectWithProxyRequested(this); });
    connect(view_, &TerminalView::reconnectWithoutProxyRequested, this,
            [this]() { emit reconnectWithoutProxyRequested(this); });
    connect(view_, &TerminalView::localFilesDropped, this, &Pane::uploadLocalFiles);
    connect(view_, &TerminalView::openLocalDirectoryRequested, this,
            [this](const QString &directory) {
                if (local_ && !directory.isEmpty())
                    emit openLocalDirectoryRequested(directory);
            });
    connect(view_, &TerminalView::urlActivated, this, [](const QUrl &url) {
        if (isAllowedTerminalLinkScheme(url))
            QDesktopServices::openUrl(url);
    });
    connect(view_, &TerminalView::focusGainedTerminal, this,
            [this]() { emit activated(this); });
    connect(view_, &TerminalView::searchRequested, this, &Pane::openSearch);
    connect(searchBar_, &TerminalSearchBar::searchTextChanged, this,
            [this](const QString &text, bool caseSensitive, bool regexMode) {
                view_->setSearchText(text, caseSensitive, regexMode);
            });
    connect(searchBar_, &TerminalSearchBar::findNextRequested, view_,
            &TerminalView::findNextMatch);
    connect(searchBar_, &TerminalSearchBar::findPreviousRequested, view_,
            &TerminalView::findPreviousMatch);
    connect(searchBar_, &TerminalSearchBar::closeRequested, this, &Pane::closeSearch);
    connect(view_, &TerminalView::searchResultsChanged, searchBar_,
            &TerminalSearchBar::setSearchStatus);
    connect(view_, &TerminalView::searchErrorChanged, searchBar_,
            &TerminalSearchBar::setSearchError);
    connect(banner_->reconnectButton(), &QPushButton::clicked, this,
            [this]() { emit reconnectRequested(this); });
    connect(banner_->closeButton(), &QPushButton::clicked, this,
            [this]() { emit closeRequested(this); });
    connect(qApp, &QApplication::focusChanged, this,
            [this](QWidget *, QWidget *now) {
                if (!now)
                    return;
                if ((sftpPanel_
                     && (now == sftpPanel_ || sftpPanel_->isAncestorOf(now)))
                    || (searchBar_
                        && (now == searchBar_ || searchBar_->isAncestorOf(now)))) {
                    activatePane();
                }
            });
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            [this]() { update(); });

    updateStatusBar();
}

Pane::~Pane()
{
    // The focus tracker above is application-wide; make sure it cannot fire
    // while children are being torn down.
    QObject::disconnect(qApp, nullptr, this, nullptr);
}

void Pane::setPromptHandler(TerminalView::PromptHandler handler)
{
    promptHandler_ = handler;
    view_->setPromptHandler(std::move(handler));
}

void Pane::setSftpPanelOpenState(bool open)
{
    if (statusBar_)
        statusBar_->setSftpOpen(open);
    if (sftpPanelOpenState_ == open)
        return;
    sftpPanelOpenState_ = open;
    emit sftpOpenChanged(open);
}

void Pane::openSearch()
{
    if (!searchBar_)
        return;
    activatePane();
    searchBar_->show();
    if (!searchBar_->searchText().isEmpty()) {
        view_->setSearchText(searchBar_->searchText(), searchBar_->caseSensitive(),
                             searchBar_->regexMode());
    }
    searchBar_->focusSearch();
    QTimer::singleShot(0, this, [this]() { layoutBanner(); });
}

void Pane::closeSearch()
{
    if (!searchBar_)
        return;
    searchBar_->hide();
    view_->clearSearch();
    view_->focusTerminal();
    QTimer::singleShot(0, this, [this]() { layoutBanner(); });
}

void Pane::openSftpPanel(const SftpLaunchSpec &spec, bool navigateIfOpen)
{
    if (local_)
        return;
    sftpSpec_ = spec;
    if (sftpPanel_) {
        const bool wasClosing = (sftpAnimationMode_ == SftpAnimationMode::Closing);
        sftpPanel_->setEnabled(true);
        setSftpPanelOpenState(true);
        sftpPanel_->updateLaunchSpec(spec);
        if (navigateIfOpen)
            sftpPanel_->openRemoteDirectory(spec.initialDirectory);
        if (sftpDrawer_)
            sftpDrawer_->show();
        sftpPanel_->show();
        if (wasClosing && sftpDrawer_) {
            if (!isVisible()) {
                finishSftpAnimation();
            } else {
                startSftpOpenAnimation(sftpDrawer_->width(), sftpSidebarTargetWidth());
            }
        }
        return;
    }

    // QSplitter may first shrink the view to its minimum before setSizes().
    // Keep terminal grid recalculation frozen until the slide finishes so we
    // send only the final PTY resize to the remote shell.
    view_->setLayoutFrozen(true);
    setSftpPanelOpenState(true);
    sftpDrawer_ = new SftpDrawer(contentSplitter_);
    sftpPanel_ = new SftpPanel(spec, promptHandler_, sftpDrawer_);
    sftpPanel_->applySftpSettings(sftpSettings_);
    connect(sftpPanel_, &SftpPanel::closed, this, [this]() { closeSftpPanel(true); });
    connect(sftpPanel_, &SftpPanel::settingsChanged, this,
            [this](const SftpSettings &settings) {
                sftpSettings_ = settings;
                emit sftpSettingsChanged(settings);
            });
    connect(sftpPanel_, &SftpPanel::switchTerminalDirectoryRequested, this,
            [this](const QString &remoteDirectory) {
                if (view_ && view_->changeRemoteDirectory(remoteDirectory)) {
                    view_->focusTerminal();
                    return;
                }
                emit openRemoteTerminalRequested(this, remoteDirectory);
            });
    connect(sftpPanel_, &SftpPanel::openTerminalRequested, this,
            [this](const QString &remoteDirectory) {
                emit openRemoteTerminalRequested(this, remoteDirectory);
            });
    sftpDrawer_->setPanel(sftpPanel_);
    contentSplitter_->addWidget(sftpDrawer_);
    contentSplitter_->setStretchFactor(0, 1);
    contentSplitter_->setStretchFactor(1, 0);
    view_->setMinimumWidth(220);

    const int total = contentSplitter_->width() > 0 ? contentSplitter_->width() : width();
    const int handle = contentSplitter_->handleWidth();
    const int target = sftpSidebarTargetWidth();
    if (!isVisible() || target <= 0) {
        sftpDrawer_->setAnimating(false, target);
        sftpDrawer_->show();
        sftpPanel_->show();
        contentSplitter_->setSizes({qMax(1, total - handle - target), target});
        view_->setLayoutFrozen(false);
        layoutBanner();
        QTimer::singleShot(0, this, [this]() { layoutBanner(); });
        return;
    }

    sftpDrawer_->resize(0, contentSplitter_->height());
    sftpDrawer_->show();
    sftpPanel_->show();
    startSftpOpenAnimation(0, target);
}

void Pane::ensureSftpAnimation()
{
    if (sftpAnimation_)
        return;
    sftpAnimation_ = new QVariantAnimation(this);
    sftpAnimation_->setEasingCurve(QEasingCurve::OutCubic);
    sftpAnimation_->setStartValue(0.0);
    sftpAnimation_->setEndValue(1.0);
    connect(sftpAnimation_, &QVariantAnimation::valueChanged, this,
            [this](const QVariant &value) {
                if (sftpAnimationMode_ == SftpAnimationMode::None
                    || !sftpDrawer_ || !sftpPanel_) {
                    return;
                }
                const int liveTotal =
                    contentSplitter_->width() > 0 ? contentSplitter_->width() : width();
                const int liveHandle = contentSplitter_->handleWidth();
                const qreal progress = value.toReal();
                int currentWidth = 0;
                if (sftpAnimationMode_ == SftpAnimationMode::Opening) {
                    const int liveTarget = sftpSidebarTargetWidth();
                    currentWidth = qBound(
                        0,
                        qRound(sftpAnimStartWidth_
                               + (liveTarget - sftpAnimStartWidth_) * progress),
                        liveTarget);
                    sftpDrawer_->updateTargetWidth(liveTarget);
                } else {
                    currentWidth = qBound(
                        0, qRound(sftpAnimStartWidth_ * (1.0 - progress)),
                        sftpAnimStartWidth_);
                }
                contentSplitter_->setSizes(
                    {qMax(1, liveTotal - liveHandle - currentWidth), currentWidth});
                layoutBanner();
            });
    connect(sftpAnimation_, &QVariantAnimation::finished, this,
            [this]() { finishSftpAnimation(); });
}

void Pane::startSftpOpenAnimation(int startWidth, int targetWidth)
{
    if (!sftpDrawer_ || !sftpPanel_)
        return;
    if (sftpAnimation_)
        sftpAnimation_->stop();
    const int total = contentSplitter_->width() > 0 ? contentSplitter_->width() : width();
    const int handle = contentSplitter_->handleWidth();
    const int clampedStart = qBound(0, startWidth, qMax(0, targetWidth));
    if (targetWidth <= 0 || clampedStart >= targetWidth) {
        sftpDrawer_->setAnimating(false, targetWidth);
        contentSplitter_->setSizes({qMax(1, total - handle - targetWidth), targetWidth});
        if (sftpAnimationMode_ != SftpAnimationMode::None) {
            sftpAnimationMode_ = SftpAnimationMode::None;
            if (view_)
                view_->setLayoutFrozen(false);
        } else if (view_) {
            view_->setLayoutFrozen(false);
        }
        layoutBanner();
        QTimer::singleShot(0, this, [this]() { layoutBanner(); });
        return;
    }
    sftpAnimStartWidth_ = clampedStart;
    sftpAnimationMode_ = SftpAnimationMode::Opening;
    sftpDrawer_->setAnimating(true, targetWidth);
    contentSplitter_->setSizes({qMax(1, total - handle - clampedStart), clampedStart});
    const qreal remaining = static_cast<qreal>(targetWidth - clampedStart) / targetWidth;
    ensureSftpAnimation();
    sftpAnimation_->setDuration(qBound(90, qRound(220.0 * remaining), 220));
    sftpAnimation_->start();
}

void Pane::startSftpCloseAnimation(int startWidth)
{
    if (!sftpDrawer_ || !sftpPanel_ || startWidth <= 0) {
        destroySftpPanelNow();
        return;
    }
    if (sftpAnimation_)
        sftpAnimation_->stop();
    const int total = contentSplitter_->width() > 0 ? contentSplitter_->width() : width();
    const int handle = contentSplitter_->handleWidth();
    const int panelWidth = qMax(sftpSidebarTargetWidth(), startWidth);
    if (sftpAnimationMode_ == SftpAnimationMode::None && view_)
        view_->setLayoutFrozen(true);
    sftpAnimStartWidth_ = startWidth;
    sftpAnimationMode_ = SftpAnimationMode::Closing;
    sftpPanel_->setEnabled(false);
    setSftpPanelOpenState(false);
    sftpDrawer_->setAnimating(true, panelWidth);
    contentSplitter_->setSizes({qMax(1, total - handle - startWidth), startWidth});
    const qreal remaining =
        panelWidth > 0 ? qBound(0.0, static_cast<qreal>(startWidth) / panelWidth, 1.0) : 1.0;
    ensureSftpAnimation();
    sftpAnimation_->setDuration(qBound(80, qRound(180.0 * remaining), 180));
    sftpAnimation_->start();
}

int Pane::sftpSidebarTargetWidth() const
{
    const int total = contentSplitter_ && contentSplitter_->width() > 0
        ? contentSplitter_->width()
        : width();
    const int handle = contentSplitter_ ? contentSplitter_->handleWidth() : 0;
    const int desired = qBound(380, qRound(total * 0.38), 560);
    return qMax(0, qMin(desired, total - handle - 220));
}

void Pane::finishSftpAnimation()
{
    const SftpAnimationMode mode = sftpAnimationMode_;
    if (mode == SftpAnimationMode::None)
        return;
    if (mode == SftpAnimationMode::Closing) {
        destroySftpPanelNow();
        return;
    }
    sftpAnimationMode_ = SftpAnimationMode::None;
    if (sftpDrawer_ && sftpPanel_) {
        const int liveTotal =
            contentSplitter_->width() > 0 ? contentSplitter_->width() : width();
        const int liveHandle = contentSplitter_->handleWidth();
        const int liveTarget = sftpSidebarTargetWidth();
        sftpDrawer_->setAnimating(false, liveTarget);
        contentSplitter_->setSizes(
            {qMax(1, liveTotal - liveHandle - liveTarget), liveTarget});
    }
    if (view_)
        view_->setLayoutFrozen(false);
    layoutBanner();
    QTimer::singleShot(0, this, [this]() { layoutBanner(); });
}

void Pane::closeSftpPanel(bool animate)
{
    if (!sftpPanel_ && !sftpDrawer_)
        return;
    if (!animate || !isVisible() || !sftpDrawer_ || !sftpPanel_) {
        destroySftpPanelNow();
        return;
    }
    if (sftpAnimationMode_ == SftpAnimationMode::Closing)
        return;
    startSftpCloseAnimation(sftpDrawer_->width());
}

void Pane::destroySftpPanelNow()
{
    if (sftpAnimation_)
        sftpAnimation_->stop();
    if (sftpAnimationMode_ != SftpAnimationMode::None) {
        sftpAnimationMode_ = SftpAnimationMode::None;
        if (view_)
            view_->setLayoutFrozen(false);
    }
    if (!sftpPanel_ && !sftpDrawer_)
        return;
    hasPendingSftpSpec_ = false;
    pendingSftpSpec_ = SftpLaunchSpec();
    sftpSpec_ = SftpLaunchSpec();
    setSftpPanelOpenState(false);
    SftpPanel *panel = sftpPanel_;
    SftpDrawer *drawer = sftpDrawer_;
    sftpPanel_ = nullptr;
    sftpDrawer_ = nullptr;
    if (panel) {
        panel->shutdown();
        panel->hide();
        panel->setParent(nullptr);
        panel->deleteLater();
    }
    if (drawer) {
        drawer->hide();
        drawer->setParent(nullptr);
        drawer->deleteLater();
    }
    view_->setMinimumWidth(120);
    layoutBanner();
    QTimer::singleShot(0, this, [this]() { layoutBanner(); });
    if (view_ && isVisible() && (!searchBar_ || !searchBar_->isVisible()))
        view_->focusTerminal();
}

void Pane::shutdownSftpPanel()
{
    if (sftpPanel_ || sftpDrawer_)
        closeSftpPanel(false);
}

bool Pane::hasPendingSftpEdits() const
{
    return sftpPanel_ && sftpPanel_->hasPendingEdits();
}

void Pane::uploadLocalFiles(const QStringList &files)
{
    if (local_ || files.isEmpty())
        return;
    const LaunchSpec launch = view_->launchSpec();
    if (!launch.hasSshSnapshot)
        return;
    const QString targetDirectory = currentDirectory();
    SftpLaunchSpec spec = sftpLaunchSpecForSession(launch, targetDirectory);
    spec.autoReconnect = sftpAutoReconnect_;
    spec.reconnectMaxAttempts = sftpReconnectMaxAttempts_;
    spec.reconnectIntervalMs = sftpReconnectIntervalMs_;
    openSftpPanel(spec);
    if (sftpPanel_)
        sftpPanel_->uploadLocalFilesToDirectory(files, targetDirectory);
}

void Pane::updateMetadata(const LaunchSpec &spec)
{
    displayName_ = spec.displayName.trimmed();
    if (displayName_.isEmpty())
        displayName_ = spec.isLocal ? QCoreApplication::translate("zetty", "本地终端") : QCoreApplication::translate("zetty", "SSH 会话");
    detail_ = spec.detail;
    if (spec.isLocal) {
        connectionLabel_ = spec.request.wslDistribution.isEmpty() ? localConnectionLabel() : displayName_;
        if (connectionLabel_.isEmpty())
            connectionLabel_ = displayName_;
    } else {
        connectionLabel_ = spec.detail;
        const int jumpSeparator = connectionLabel_.indexOf(QStringLiteral("  ·  "));
        if (jumpSeparator >= 0)
            connectionLabel_.truncate(jumpSeparator);
        if (connectionLabel_.isEmpty()
            || connectionLabel_.startsWith(QCoreApplication::translate("zetty", "会话恢复失败"))) {
            connectionLabel_ = displayName_;
        }
    }
    if (spec.request.hasProxyOverride && spec.request.proxyOverride.isEnabled())
        connectionLabel_ += QCoreApplication::translate("zetty", "  ·  临时代理");
    jumpNames_ = spec.jumpHostNames;
    builtinSsh_ = (spec.backend == LaunchBackend::BuiltinSsh);
    local_ = spec.isLocal;
    request_ = spec.request;
    statusBar_->setSftpAvailable(!local_);
    statusBar_->setOpenFolderAvailable(local_);
}

QString Pane::connectionBadge() const
{
    if (local_)
        return QString();
    const QString jump = jumpNames_.isEmpty()
        ? QString()
        : QCoreApplication::translate("zetty", "跳板 ×%1").arg(jumpNames_.size());
    if (builtinSsh_) {
        if (!jump.isEmpty())
            return QCoreApplication::translate("zetty", "内置 · %1").arg(jump);
        return QCoreApplication::translate("zetty", "内置 SSH");
    }
    return jump;
}

void Pane::updateStatusBar()
{
    statusBar_->setStatus(tabStatus());
    statusBar_->setActive(active_);
    statusBar_->setBadge(connectionBadge());
    statusBar_->setOpenFolderEnabled(
        local_ && view_->isSessionActive() && !view_->localWorkingDirectory().isEmpty());
    const TerminalView::State terminalState = view_->state();
    QString connectionProgress = view_->autoReconnectStatus();
    if (connectionProgress.isEmpty()
        && (terminalState == TerminalView::State::Starting
            || terminalState == TerminalView::State::Unknown)) {
        connectionProgress = view_->connectionStatusText();
    }
    statusBar_->setConnectionLabel(connectionProgress.isEmpty()
                                       ? connectionLabel_
                                       : connectionProgress);
    QString tip = displayName_;
    if (!detail_.isEmpty())
        tip += QLatin1Char('\n') + detail_;
    const QString terminalTitle = view_->terminalTitle().trimmed();
    if (!terminalTitle.isEmpty() && terminalTitle != displayName_)
        tip += QCoreApplication::translate("zetty", "\n终端标题：") + terminalTitle;
    if (!connectionProgress.isEmpty())
        tip += QCoreApplication::translate("zetty", "\n连接状态：") + connectionProgress;
    statusBar_->setToolTip(tip);
}

void Pane::updateConnectionBanner()
{
    const TerminalView::State state = view_->state();
    if (state == TerminalView::State::Exited) {
        const QString reconnect = view_->autoReconnectStatus();
        if (!reconnect.isEmpty()) {
            banner_->setMessage(reconnect);
        } else {
            const QString message = view_->lastExitMessage();
            banner_->setMessage(message.isEmpty() ? QCoreApplication::translate("zetty", "会话已结束")
                                                  : QCoreApplication::translate("zetty", "会话已结束 · ") + message);
        }
        banner_->show();
        layoutBanner();
        banner_->raise();
    } else if (state == TerminalView::State::Disconnected) {
        const QString message = view_->lastExitMessage();
        banner_->setMessage(message.isEmpty() ? QCoreApplication::translate("zetty", "会话未自动重连")
                                              : message);
        banner_->show();
        layoutBanner();
        banner_->raise();
    } else {
        banner_->hide();
    }
}

void Pane::layoutBanner()
{
    if (!banner_ || !view_)
        return;
    const QRect viewRect(view_->mapTo(this, QPoint(0, 0)), view_->size());
    const int width = qMax(160, qMin(620, viewRect.width() - 32));
    const int height = banner_->height() > 0 ? banner_->height() : 40;
    const int x = viewRect.x() + (viewRect.width() - width) / 2;
    const int y = viewRect.y() + qMax(8, viewRect.height() - height - 12);
    banner_->setGeometry(x, y, width, height);
}

bool Pane::startSession(const LaunchSpec &spec)
{
    // Reconnecting can change the SSH endpoint.  Keep the sidebar only when
    // the new session still targets the same host, jump chain and backend;
    // otherwise never leave it attached to the previous target.
    if (sftpPanel_ && sftpAnimationMode_ == SftpAnimationMode::Closing)
        destroySftpPanelNow();
    if (sftpPanel_) {
        SftpLaunchSpec candidate =
            sftpLaunchSpecForSession(spec, sftpPanel_->remoteDirectory());
        candidate.autoReconnect = sftpSpec_.autoReconnect;
        candidate.reconnectMaxAttempts = sftpSpec_.reconnectMaxAttempts;
        candidate.reconnectIntervalMs = sftpSpec_.reconnectIntervalMs;
        if (sftpPanel_->canReuseEndpoint(candidate)) {
            pendingSftpSpec_ = candidate;
            hasPendingSftpSpec_ = true;
        } else {
            closeSftpPanel(false);
        }
    } else {
        hasPendingSftpSpec_ = false;
        pendingSftpSpec_ = SftpLaunchSpec();
    }
    request_ = spec.request;
    updateMetadata(spec);
    const bool started = view_->startSession(spec);
    updateStatusBar();
    updateConnectionBanner();
    // The view emits stateChanged while starting; emit titleChanged so the tab
    // picks up the new profile name even if the terminal title stayed empty.
    emit titleChanged(this);
    return started;
}

void Pane::showDisconnected(const LaunchSpec &spec, const QString &reason)
{
    updateMetadata(spec);
    view_->showDisconnected(spec, reason);
    updateStatusBar();
    updateConnectionBanner();
}

void Pane::applySettings(const AppearanceSettings &appearance, const TerminalSettings &terminal)
{
    view_->applyAppearance(appearance);
    view_->applyTerminalSettings(terminal);
}

void Pane::applyShortcutSettings(const QMap<QString, ShortcutState> &shortcuts)
{
    shortcuts_ = shortcuts;
    view_->setShortcutConfig(shortcuts);
    if (statusBar_)
        statusBar_->setShortcutConfig(shortcuts);
}

void Pane::applySftpSettings(const SftpSettings &settings)
{
    sftpSettings_ = settings;
    if (sftpPanel_)
        sftpPanel_->applySftpSettings(settings);
}

void Pane::setSftpReconnectPolicy(bool enabled, int maxAttempts, int intervalMs)
{
    sftpAutoReconnect_ = enabled;
    sftpReconnectMaxAttempts_ = qBound(1, maxAttempts, 10);
    sftpReconnectIntervalMs_ = qMax(1, intervalMs);
    sftpSpec_.autoReconnect = sftpAutoReconnect_;
    sftpSpec_.reconnectMaxAttempts = sftpReconnectMaxAttempts_;
    sftpSpec_.reconnectIntervalMs = sftpReconnectIntervalMs_;
    if (hasPendingSftpSpec_) {
        pendingSftpSpec_.autoReconnect = sftpAutoReconnect_;
        pendingSftpSpec_.reconnectMaxAttempts = sftpReconnectMaxAttempts_;
        pendingSftpSpec_.reconnectIntervalMs = sftpReconnectIntervalMs_;
    }
    if (sftpPanel_)
        sftpPanel_->setReconnectPolicy(sftpAutoReconnect_, sftpReconnectMaxAttempts_,
                                       sftpReconnectIntervalMs_);
}

void Pane::setActive(bool active)
{
    if (active_ == active)
        return;
    active_ = active;
    statusBar_->setActive(active);
    update();
}

void Pane::setFramed(bool framed)
{
    if (framed_ == framed)
        return;
    framed_ = framed;
    if (statusBar_)
        statusBar_->setFramed(framed);
    update();
}

void Pane::setDragHandleVisible(bool visible)
{
    if (statusBar_)
        statusBar_->setDragHandleVisible(visible);
}

void Pane::setMaximizeVisible(bool visible)
{
    if (statusBar_)
        statusBar_->setMaximizeVisible(visible);
}

void Pane::setPaneMaximized(bool maximized)
{
    if (statusBar_)
        statusBar_->setMaximized(maximized);
}

void Pane::focusTerminal()
{
    view_->focusTerminal();
}

QString Pane::tabTitle() const
{
    if (!request_.wslDistribution.isEmpty())
        return displayName_;
    const QString title = view_->terminalTitle().trimmed();
    if (!title.isEmpty())
        return title;
    if (!displayName_.isEmpty())
        return displayName_;
    return QCoreApplication::translate("zetty", "终端");
}

QString Pane::lastExitMessage() const
{
    return view_->lastExitMessage();
}

TabInfo::Kind Pane::tabKind() const
{
    if (request_.isLocal)
        return TabInfo::Kind::Local;
    return jumpNames_.isEmpty() ? TabInfo::Kind::Ssh : TabInfo::Kind::SshWithJumps;
}

TabInfo::Status Pane::tabStatus() const
{
    switch (view_->state()) {
    case TerminalView::State::Starting:
        return TabInfo::Status::Starting;
    case TerminalView::State::Unknown:
        return TabInfo::Status::Unknown;
    case TerminalView::State::Running:
        return TabInfo::Status::Running;
    default:
        return TabInfo::Status::Exited;
    }
}

void Pane::onViewStateChanged()
{
    updateStatusBar();
    updateConnectionBanner();
    emit stateChanged(this);
}

void Pane::onViewTitleChanged()
{
    updateStatusBar();
    emit titleChanged(this);
}

void Pane::activatePane()
{
    emit activated(this);
}

void Pane::paintEvent(QPaintEvent *)
{
    const Theme &t = theme();
    QPainter painter(this);
    painter.fillRect(rect(), t.terminalBg);
    if (!framed_)
        return;
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QRectF outer = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    QPen pen(t.border);
    pen.setWidthF(1.0);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(outer);
}

void Pane::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    layoutBanner();
}

} // namespace zetty
