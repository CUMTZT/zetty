#include "ui/MainWindow.h"

#include "core/ConfigStore.h"
#include "core/SshTunnelManager.h"
#include "ui/Editors.h"
#include "ui/HomePage.h"
#include "ui/HostTreeDrawer.h"
#include "ui/HostTreeSidebar.h"
#include "ui/ProfileGroupState.h"
#include "ui/TemporaryProxyDialog.h"
#include "ui/TitleBar.h"
#include "ui/WorkspaceStatusBar.h"
#include "ui/ZDialog.h"

#include <QEasingCurve>
#include <QPointer>
#include <QSplitter>
#include <QStackedWidget>
#include <QTimer>
#include <QVariantAnimation>
#include <QCoreApplication>

namespace zetty {

namespace {

constexpr int kHostTreeMinimumWidth = 240;
constexpr int kHostTreeMaximumPreferredWidth = 340;
constexpr int kHostTreeCompactMinimumWidth = 200;
constexpr int kHostTreeRightReserveWidth = 420;

QStringList profileGroupPathsWithParents(const QVector<SshProfile> &profiles)
{
    QStringList paths;
    for (const QString &group : ConfigStore::profileGroupNames(profiles)) {
        const QStringList segments = ConfigStore::profileGroupSegments(group);
        QString path;
        for (const QString &segment : segments) {
            path = path.isEmpty() ? segment : path + QLatin1Char('/') + segment;
            if (!paths.contains(path, Qt::CaseInsensitive))
                paths.append(path);
        }
    }
    return paths;
}

QString proxyBadgeText(const ProxyConfig &proxy)
{
    QString type;
    switch (proxy.type) {
    case ProxyType::Socks5:
        type = QStringLiteral("SOCKS5");
        break;
    case ProxyType::Http:
        type = QStringLiteral("HTTP");
        break;
    case ProxyType::None:
    default:
        break;
    }
    if (type.isEmpty())
        return QString();
    return QStringLiteral("%1 %2:%3")
        .arg(type, proxy.host)
        .arg(proxy.port);
}

} // namespace

void MainWindow::initializeHostTreeState()
{
    QSet<QString> &collapsed = sessionCollapsedProfileGroups();
    collapsed.clear();
    for (const QString &rawKey : data_.window.collapsedProfileGroups) {
        const QString normalized = ConfigStore::normalizedProfileGroup(rawKey);
        if (normalized.isEmpty())
            continue;
        QStringList folded;
        for (const QString &segment : ConfigStore::profileGroupSegments(normalized))
            folded.append(segment.toCaseFolded());
        const QString key = folded.join(QLatin1Char('/'));
        if (!key.isEmpty())
            collapsed.insert(key);
    }
    hostTreeWidth_ = qBound(kHostTreeWidthMin, data_.window.hostTreeWidth,
                            kHostTreeWidthMax);
    hostTreeInitialStateApplied_ = false;
    hostTreeSuppressedByNarrow_ = false;
}

void MainWindow::applyInitialHostTreeState()
{
    hostTreeInitialStateApplied_ = true;
    hostTreeSuppressedByNarrow_ = false;
    if (!bodySplitter_ || !hostTreeDrawer_ || !hostTreeSidebar_)
        return;
    if (!data_.window.hostTreeOpen) {
        hostTreeOpen_ = false;
        if (titleBar_)
            titleBar_->setHostTreeOpen(false);
        hostTreeDrawer_->hide();
        hostTreeDrawer_->setAnimating(false, 0);
        return;
    }
    const int targetWidth = hostTreeTargetWidth();
    if (targetWidth <= 0) {
        hostTreeSuppressedByNarrow_ = true;
        hostTreeOpen_ = false;
        if (titleBar_)
            titleBar_->setHostTreeOpen(false);
        hostTreeDrawer_->hide();
        hostTreeDrawer_->setAnimating(false, 0);
        return;
    }
    hostTreeOpen_ = true;
    if (titleBar_)
        titleBar_->setHostTreeOpen(true);
    hostTreeDrawer_->show();
    hostTreeSidebar_->show();
    hostTreeDrawer_->setAnimating(false, targetWidth);
    const int total =
        bodySplitter_->width() > 0 ? bodySplitter_->width() : width();
    const int handle = bodySplitter_->handleWidth();
    bodySplitter_->setSizes(
        {targetWidth, qMax(1, total - handle - targetWidth)});
    syncTitleBarTabOffset(targetWidth);
}

void MainWindow::syncHostTreeStateToData(bool includeOpen)
{
    if (includeOpen && hostTreeInitialStateApplied_ && !hostTreeSuppressedByNarrow_)
        data_.window.hostTreeOpen = hostTreeOpen_;
    data_.window.hostTreeWidth =
        qBound(kHostTreeWidthMin, hostTreeWidth_, kHostTreeWidthMax);
    data_.window.collapsedProfileGroups = collapsedProfileGroupKeys();
}

QStringList MainWindow::collapsedProfileGroupKeys() const
{
    QStringList keys;
    for (const QString &key : sessionCollapsedProfileGroups())
        keys.append(key);
    keys.sort();
    return keys;
}

void MainWindow::persistHostTreeOpen(bool open)
{
    hostTreeSuppressedByNarrow_ = false;
    if (data_.window.hostTreeOpen == open)
        return;
    data_.window.hostTreeOpen = open;
    scheduleSave();
}

void MainWindow::persistHostTreeWidth()
{
    const int width = qBound(kHostTreeWidthMin, hostTreeWidth_, kHostTreeWidthMax);
    if (data_.window.hostTreeWidth == width)
        return;
    data_.window.hostTreeWidth = width;
    scheduleSave();
}

void MainWindow::persistCollapsedProfileGroups()
{
    const QStringList keys = collapsedProfileGroupKeys();
    if (data_.window.collapsedProfileGroups == keys)
        return;
    data_.window.collapsedProfileGroups = keys;
    scheduleSave();
}

void MainWindow::refreshWorkspaceStatusBar()
{
    if (!workspaceStatusBar_)
        return;
    const int activeTunnels =
        tunnelManager_ ? tunnelManager_->activeTunnelIds().size() : 0;
    TabPage *tab = currentTab();
    Pane *pane = tab ? tab->activePane() : nullptr;
    TerminalView *view = pane ? pane->view() : nullptr;
    const bool vaultVisible = data_.vault.showStatusBarIndicator;
    const bool vaultExists = vault_.exists();
    const bool vaultUnlocked = vault_.isUnlocked();
    if (!pane || !view) {
        workspaceStatusBar_->setReady(data_.profiles.size(), activeTunnels,
                                      vaultVisible, vaultExists, vaultUnlocked);
        return;
    }

    WorkspaceStatusBar::SessionInfo info;
    info.activeTunnels = activeTunnels;
    info.vaultVisible = vaultVisible;
    info.vaultExists = vaultExists;
    info.vaultUnlocked = vaultUnlocked;
    info.columns = view->columns();
    info.rows = view->rows();
    info.zoomPercent = zoomPercent();
    switch (view->state()) {
    case TerminalView::State::Running:
        info.stateText = QCoreApplication::translate("zetty", "已连接");
        break;
    case TerminalView::State::Starting:
    case TerminalView::State::Unknown:
        info.stateText = QCoreApplication::translate("zetty", "连接中");
        break;
    case TerminalView::State::Disconnected:
        info.stateText = QCoreApplication::translate("zetty", "已断开");
        info.canReconnect = true;
        break;
    case TerminalView::State::Exited:
        info.stateText = QCoreApplication::translate("zetty", "已退出");
        info.canReconnect = true;
        break;
    case TerminalView::State::Idle:
    default:
        info.stateText = QCoreApplication::translate("zetty", "未连接");
        info.canReconnect = true;
        break;
    }
    info.status = pane->tabStatus();
    if (info.canReconnect)
        info.status = TabInfo::Status::Exited;

    const SessionRequest request = pane->request();
    const SshProfile *repoProfile = request.isLocal
        ? nullptr
        : configRepository_.findProfile(request.profileId);
    const LaunchSpec &launch = view->launchSpec();
    SshProfile effectiveProfile;
    bool hasProfile = false;
    if (repoProfile) {
        effectiveProfile = *repoProfile;
        hasProfile = true;
    } else if (!request.isLocal && launch.hasSshSnapshot) {
        effectiveProfile = launch.sshProfile;
        hasProfile = true;
    }

    if (request.isLocal) {
        info.sessionText = pane->displayName().trimmed();
        if (info.sessionText.isEmpty())
            info.sessionText = QCoreApplication::translate("zetty", "本地终端");
    } else {
        const QString host = effectiveProfile.host.trimmed();
        const QString user = effectiveProfile.user.trimmed();
        if (!host.isEmpty()) {
            info.sessionText = user.isEmpty() ? host : user + QLatin1Char('@') + host;
            if (effectiveProfile.port > 0 && effectiveProfile.port != 22)
                info.sessionText += QLatin1Char(':') + QString::number(effectiveProfile.port);
        } else {
            info.sessionText = pane->displayName();
        }
        info.backendText = (hasProfile && effectiveProfile.backend == SshBackend::Builtin)
            ? QCoreApplication::translate("zetty", "内置 SSH")
            : QStringLiteral("OpenSSH");
        info.profileId = request.profileId;
        info.backendEditable = false;
        if (!request.profileId.isEmpty()) {
            for (const SshProfile &profile : data_.profiles) {
                if (profile.id == request.profileId) {
                    info.backendEditable = true;
                    break;
                }
            }
        }
    }

    bool proxyOverride = false;
    ProxyConfig activeProxy;
    if (request.hasProxyOverride && request.proxyOverride.isEnabled()) {
        activeProxy = request.proxyOverride;
        proxyOverride = true;
    } else if (!request.isLocal && effectiveProfile.proxy.isEnabled()) {
        activeProxy = effectiveProfile.proxy;
    }
    if (activeProxy.isEnabled()) {
        info.proxyText = proxyBadgeText(activeProxy);
        info.proxyTooltip = proxyOverride
            ? QCoreApplication::translate("zetty", "临时代理覆盖 · 点击打开临时代理重连")
            : QCoreApplication::translate("zetty", "主机代理 · 点击打开临时代理重连");
    }
    workspaceStatusBar_->setSession(info);
}

int MainWindow::hostTreeTargetWidth() const
{
    if (!bodySplitter_)
        return 0;
    const int total = bodySplitter_->width() > 0 ? bodySplitter_->width() : width();
    const int handle = bodySplitter_->handleWidth();
    const int maxAllowed = total - handle - kHostTreeRightReserveWidth;
    if (maxAllowed < kHostTreeCompactMinimumWidth)
        return 0;
    const int desired = hostTreeWidth_ > 0
        ? hostTreeWidth_
        : qBound(kHostTreeMinimumWidth, qRound(total * 0.22),
                 kHostTreeMaximumPreferredWidth);
    return qMin(desired, maxAllowed);
}

void MainWindow::ensureHostTreeAnimation()
{
    if (hostTreeAnimation_)
        return;
    hostTreeAnimation_ = new QVariantAnimation(this);
    hostTreeAnimation_->setEasingCurve(QEasingCurve::OutCubic);
    hostTreeAnimation_->setStartValue(0.0);
    hostTreeAnimation_->setEndValue(1.0);
    connect(hostTreeAnimation_, &QVariantAnimation::valueChanged, this,
            [this](const QVariant &value) {
                if (hostTreeAnimationMode_ == HostTreeAnimationMode::None
                    || !bodySplitter_ || !hostTreeDrawer_) {
                    return;
                }
                const int total =
                    bodySplitter_->width() > 0 ? bodySplitter_->width() : width();
                const int handle = bodySplitter_->handleWidth();
                const int maxAllowed = qMax(0, total - handle - kHostTreeRightReserveWidth);
                const qreal progress = value.toReal();
                int currentWidth = 0;
                if (hostTreeAnimationMode_ == HostTreeAnimationMode::Opening) {
                    const int liveTarget = hostTreeTargetWidth();
                    const int boundedTarget = qBound(0, liveTarget, maxAllowed);
                    currentWidth = qRound(
                        hostTreeAnimStartWidth_
                        + (boundedTarget - hostTreeAnimStartWidth_) * progress);
                    currentWidth = qBound(0, currentWidth, maxAllowed);
                    hostTreeDrawer_->updateTargetWidth(qMax(1, boundedTarget));
                } else {
                    currentWidth = qRound(hostTreeAnimStartWidth_ * (1.0 - progress));
                    currentWidth = qBound(0, currentWidth, maxAllowed);
                }
                bodySplitter_->setSizes(
                    {currentWidth, qMax(0, total - handle - currentWidth)});
                syncTitleBarTabOffset(currentWidth);
            });
    connect(hostTreeAnimation_, &QVariantAnimation::finished, this,
            [this]() { finishHostTreeAnimation(); });
}

void MainWindow::setHostTreeLayoutFrozen(bool frozen)
{
    if (frozen) {
        TabPage *tab = currentTab();
        if (!tab)
            return;
        for (Pane *pane : tab->panes()) {
            if (pane && pane->view())
                pane->view()->setLayoutFrozen(true);
        }
        return;
    }
    unfreezeAllTerminalViews();
}

void MainWindow::unfreezeAllTerminalViews()
{
    for (TabPage *tab : tabs_) {
        if (!tab)
            continue;
        for (Pane *pane : tab->panes()) {
            if (pane && pane->view())
                pane->view()->setLayoutFrozen(false);
        }
    }
}

void MainWindow::showHostTreeSidebar(bool focusSearch)
{
    if (!bodySplitter_ || !hostTreeDrawer_)
        return;
    const int targetWidth = hostTreeTargetWidth();
    if (targetWidth <= 0) {
        if (hostTreeAnimation_)
            hostTreeAnimation_->stop();
        hostTreeAnimationMode_ = HostTreeAnimationMode::None;
        hostTreeOpen_ = false;
        if (titleBar_)
            titleBar_->setHostTreeOpen(false);
        hostTreeDrawer_->hide();
        hostTreeDrawer_->setAnimating(false, 0);
        syncTitleBarTabOffset(0);
        unfreezeAllTerminalViews();
        return;
    }
    if (hostTreeOpen_ && hostTreeAnimationMode_ != HostTreeAnimationMode::Closing) {
        if (focusSearch && hostTreeSidebar_)
            hostTreeSidebar_->focusSearch();
        return;
    }
    int startWidth = 0;
    if (hostTreeDrawer_->isVisible()) {
        const QList<int> sizes = bodySplitter_->sizes();
        if (sizes.size() >= 2)
            startWidth = qMax(0, sizes.at(0));
        else
            startWidth = qMax(0, hostTreeDrawer_->width());
    } else {
        hostTreeDrawer_->show();
        if (hostTreeSidebar_)
            hostTreeSidebar_->show();
        hostTreeDrawer_->resize(0, bodySplitter_->height());
    }
    startHostTreeOpenAnimation(startWidth, targetWidth);
    if (hostTreeOpen_ && focusSearch && hostTreeSidebar_)
        hostTreeSidebar_->focusSearch();
}

void MainWindow::closeHostTreeSidebar(bool animate)
{
    if (!hostTreeDrawer_
        || (!hostTreeOpen_
            && hostTreeAnimationMode_ == HostTreeAnimationMode::None)) {
        return;
    }
    if (hostTreeAnimationMode_ == HostTreeAnimationMode::Closing)
        return;
    if (!animate || !isVisible() || !hostTreeDrawer_->isVisible()
        || hostTreeDrawer_->width() <= 0) {
        if (hostTreeAnimation_)
            hostTreeAnimation_->stop();
        hostTreeAnimationMode_ = HostTreeAnimationMode::None;
        hostTreeOpen_ = false;
        persistHostTreeOpen(false);
        if (titleBar_)
            titleBar_->setHostTreeOpen(false);
        hostTreeDrawer_->hide();
        hostTreeDrawer_->setAnimating(false, 0);
        syncTitleBarTabOffset(0);
        if (bodySplitter_) {
            const int total =
                bodySplitter_->width() > 0 ? bodySplitter_->width() : width();
            bodySplitter_->setSizes(
                {0, qMax(1, total - bodySplitter_->handleWidth())});
        }
        unfreezeAllTerminalViews();
        return;
    }
    const QList<int> sizes = bodySplitter_->sizes();
    const int startWidth = sizes.size() >= 2
        ? qMax(0, sizes.at(0))
        : qMax(0, hostTreeDrawer_->width());
    startHostTreeCloseAnimation(startWidth);
}

void MainWindow::toggleHostTreeSidebar()
{
    if (hostTreeOpen_ && hostTreeAnimationMode_ != HostTreeAnimationMode::Closing)
        closeHostTreeSidebar(true);
    else
        showHostTreeSidebar(true);
}

void MainWindow::startHostTreeOpenAnimation(int startWidth, int targetWidth)
{
    if (!bodySplitter_ || !hostTreeDrawer_)
        return;
    if (hostTreeAnimation_)
        hostTreeAnimation_->stop();
    const int total = bodySplitter_->width() > 0 ? bodySplitter_->width() : width();
    const int handle = bodySplitter_->handleWidth();
    const int maxAllowed = qMax(0, total - handle - kHostTreeRightReserveWidth);
    const int liveTarget = qMin(targetWidth, maxAllowed);
    if (liveTarget <= 0) {
        hostTreeOpen_ = false;
        persistHostTreeOpen(false);
        if (titleBar_)
            titleBar_->setHostTreeOpen(false);
        hostTreeDrawer_->hide();
        syncTitleBarTabOffset(0);
        unfreezeAllTerminalViews();
        return;
    }
    const int clampedStart = qBound(0, startWidth, liveTarget);
    hostTreeOpen_ = true;
    persistHostTreeOpen(true);
    if (titleBar_)
        titleBar_->setHostTreeOpen(true);
    hostTreeAnimStartWidth_ = clampedStart;
    hostTreeDrawer_->show();
    if (hostTreeSidebar_)
        hostTreeSidebar_->show();
    if (!isVisible() || clampedStart >= liveTarget) {
        hostTreeAnimationMode_ = HostTreeAnimationMode::None;
        hostTreeDrawer_->setAnimating(false, liveTarget);
        bodySplitter_->setSizes(
            {liveTarget, qMax(1, total - handle - liveTarget)});
        syncTitleBarTabOffset(liveTarget);
        unfreezeAllTerminalViews();
        return;
    }
    hostTreeAnimationMode_ = HostTreeAnimationMode::Opening;
    hostTreeDrawer_->setAnimating(true, liveTarget);
    setHostTreeLayoutFrozen(true);
    bodySplitter_->setSizes(
        {clampedStart, qMax(1, total - handle - clampedStart)});
    syncTitleBarTabOffset(clampedStart);
    const qreal remaining =
        static_cast<qreal>(liveTarget - clampedStart) / liveTarget;
    ensureHostTreeAnimation();
    hostTreeAnimation_->setDuration(qBound(90, qRound(220.0 * remaining), 220));
    hostTreeAnimation_->start();
}

void MainWindow::startHostTreeCloseAnimation(int startWidth)
{
    if (!bodySplitter_ || !hostTreeDrawer_)
        return;
    if (hostTreeAnimation_)
        hostTreeAnimation_->stop();
    const int total = bodySplitter_->width() > 0 ? bodySplitter_->width() : width();
    const int handle = bodySplitter_->handleWidth();
    const int clampedStart = qBound(0, startWidth, qMax(0, total - handle));
    if (clampedStart <= 0 || !isVisible()) {
        hostTreeAnimationMode_ = HostTreeAnimationMode::None;
        hostTreeOpen_ = false;
        persistHostTreeOpen(false);
        if (titleBar_)
            titleBar_->setHostTreeOpen(false);
        hostTreeDrawer_->hide();
        hostTreeDrawer_->setAnimating(false, 0);
        bodySplitter_->setSizes({0, qMax(1, total - handle)});
        syncTitleBarTabOffset(0);
        unfreezeAllTerminalViews();
        return;
    }
    const int layoutWidth = qMax(clampedStart, hostTreeTargetWidth() > 0
                                                  ? hostTreeTargetWidth()
                                                  : clampedStart);
    hostTreeOpen_ = false;
    persistHostTreeOpen(false);
    if (titleBar_)
        titleBar_->setHostTreeOpen(false);
    hostTreeAnimationMode_ = HostTreeAnimationMode::Closing;
    hostTreeAnimStartWidth_ = clampedStart;
    hostTreeDrawer_->setAnimating(true, layoutWidth);
    setHostTreeLayoutFrozen(true);
    bodySplitter_->setSizes(
        {clampedStart, qMax(0, total - handle - clampedStart)});
    syncTitleBarTabOffset(clampedStart);
    const qreal remaining = layoutWidth > 0
        ? qBound(0.0, static_cast<qreal>(clampedStart) / layoutWidth, 1.0)
        : 1.0;
    ensureHostTreeAnimation();
    hostTreeAnimation_->setDuration(qBound(80, qRound(180.0 * remaining), 180));
    hostTreeAnimation_->start();
}

void MainWindow::finishHostTreeAnimation()
{
    const HostTreeAnimationMode mode = hostTreeAnimationMode_;
    if (mode == HostTreeAnimationMode::None)
        return;
    hostTreeAnimationMode_ = HostTreeAnimationMode::None;
    const int total = bodySplitter_
        ? (bodySplitter_->width() > 0 ? bodySplitter_->width() : width())
        : width();
    const int handle = bodySplitter_ ? bodySplitter_->handleWidth() : 0;
    if (mode == HostTreeAnimationMode::Closing) {
        hostTreeOpen_ = false;
        persistHostTreeOpen(false);
        if (titleBar_)
            titleBar_->setHostTreeOpen(false);
        if (hostTreeDrawer_) {
            hostTreeDrawer_->hide();
            hostTreeDrawer_->setAnimating(false, 0);
        }
        if (bodySplitter_)
            bodySplitter_->setSizes({0, qMax(1, total - handle)});
        syncTitleBarTabOffset(0);
        unfreezeAllTerminalViews();
        return;
    }
    const int liveTarget = hostTreeTargetWidth();
    if (liveTarget <= 0) {
        hostTreeOpen_ = false;
        persistHostTreeOpen(false);
        if (titleBar_)
            titleBar_->setHostTreeOpen(false);
        if (hostTreeDrawer_) {
            hostTreeDrawer_->hide();
            hostTreeDrawer_->setAnimating(false, 0);
        }
        if (bodySplitter_)
            bodySplitter_->setSizes({0, qMax(1, total - handle)});
        syncTitleBarTabOffset(0);
        unfreezeAllTerminalViews();
        return;
    }
    hostTreeOpen_ = true;
    persistHostTreeOpen(true);
    if (titleBar_)
        titleBar_->setHostTreeOpen(true);
    if (hostTreeDrawer_) {
        hostTreeDrawer_->setAnimating(false, liveTarget);
        hostTreeDrawer_->show();
    }
    if (hostTreeSidebar_)
        hostTreeSidebar_->show();
    if (bodySplitter_)
        bodySplitter_->setSizes(
            {liveTarget, qMax(0, total - handle - liveTarget)});
    syncTitleBarTabOffset(liveTarget);
    unfreezeAllTerminalViews();
}

void MainWindow::syncTitleBarTabOffset(int sidebarWidth)
{
    if (!titleBar_)
        return;
    // Align ZTabBar's left edge straight onto HostTreeSidebar's 1px right
    // border (x = sidebarWidth - 1) so the vertical divider runs continuously.
    titleBar_->setTabBarLeftX(sidebarWidth > 0 ? qMax(1, sidebarWidth - 1) : 0);
}

void MainWindow::stopHostTreeAnimation()
{
    if (hostTreeAnimation_)
        hostTreeAnimation_->stop();
    hostTreeAnimationMode_ = HostTreeAnimationMode::None;
    unfreezeAllTerminalViews();
}

void MainWindow::focusCurrentPane()
{
    if (TabPage *tab = currentTab()) {
        if (Pane *pane = tab->activePane())
            pane->focusTerminal();
        return;
    }
    if (homePage_ && stack_ && stack_->currentWidget() == homePage_)
        homePage_->focusDefaultAction();
}

void MainWindow::createProfile(const QString &initialGroup)
{
    SshProfile fresh;
    fresh.group = ConfigStore::normalizedProfileGroup(initialGroup);
    QPointer<MainWindow> self(this);
    ProfileEditorDialog dialog(fresh, data_.jumpHosts,
                               ConfigStore::profileGroupNames(data_.profiles),
                               nullptr, data_.credentialIdentities);
    dialog.setCenterAnchor(this);
    if (dialog.exec() != QDialog::Accepted || !self)
        return;
    SshProfile profile = dialog.profile();
    if (profile.id.isEmpty())
        profile.id = ConfigStore::newId();
    if (!configRepository_.addProfile(profile)) {
        showError(QCoreApplication::translate("zetty", "无法新建 SSH 主机"),
                  QCoreApplication::translate("zetty", "SSH 主机配置无效或标识冲突。"));
        return;
    }
    scheduleSave();
}

void MainWindow::editProfile(const QString &profileId)
{
    const SshProfile *found = configRepository_.findProfile(profileId);
    if (!found) {
        showError(QCoreApplication::translate("zetty", "无法编辑 SSH 主机"),
                  QCoreApplication::translate("zetty", "该 SSH 主机配置已不存在。"));
        return;
    }
    const SshProfile current = *found;
    QPointer<MainWindow> self(this);
    ProfileEditorDialog dialog(current, data_.jumpHosts,
                               ConfigStore::profileGroupNames(data_.profiles),
                               nullptr, data_.credentialIdentities);
    dialog.setCenterAnchor(this);
    if (dialog.exec() != QDialog::Accepted || !self)
        return;
    if (!configRepository_.updateProfile(profileId, dialog.profile())) {
        showError(QCoreApplication::translate("zetty", "无法保存 SSH 主机"),
                  QCoreApplication::translate("zetty", "SSH 主机配置无效或标识冲突。"));
        return;
    }
    scheduleSave();
}

void MainWindow::duplicateProfile(const QString &profileId)
{
    const SshProfile *found = configRepository_.findProfile(profileId);
    if (!found) {
        showError(QCoreApplication::translate("zetty", "无法复制 SSH 主机"),
                  QCoreApplication::translate("zetty", "该 SSH 主机配置已不存在。"));
        return;
    }
    SshProfile copy = *found;
    copy.id = ConfigStore::newId();
    const QString baseName = QCoreApplication::translate("zetty", "%1 (副本)")
                                 .arg(copy.name.isEmpty() ? copy.host : copy.name);
    QString name = baseName;
    int suffix = 2;
    for (;;) {
        bool exists = false;
        for (const SshProfile &profile : data_.profiles) {
            if (profile.name.compare(name, Qt::CaseInsensitive) == 0) {
                exists = true;
                break;
            }
        }
        if (!exists)
            break;
        name = QStringLiteral("%1 %2").arg(baseName).arg(suffix++);
    }
    copy.name = name;
    if (!configRepository_.addProfile(copy)) {
        showError(QCoreApplication::translate("zetty", "无法复制 SSH 主机"),
                  QCoreApplication::translate("zetty", "SSH 主机配置无效。"));
        return;
    }
    scheduleSave();
}

void MainWindow::deleteProfile(const QString &profileId)
{
    const SshProfile *found = configRepository_.findProfile(profileId);
    if (!found)
        return;
    const SshProfile profile = *found;
    int referencedTunnels = 0;
    int activeTunnels = 0;
    for (const SshTunnel &tunnel : data_.tunnels) {
        if (tunnel.profileId != profile.id)
            continue;
        ++referencedTunnels;
        if (tunnelManager_ && tunnelManager_->isActive(tunnel.id))
            ++activeTunnels;
    }
    QString text;
    if (referencedTunnels > 0) {
        text = QCoreApplication::translate("zetty",
            "SSH 主机“%1”正被 %2 条 SSH 隧道引用。删除主机会同时删除这些隧道%3；"
            "已经打开的会话不会立即断开，但重启后将不再恢复该主机的窗格。是否继续？")
                   .arg(profile.name)
                   .arg(referencedTunnels)
                   .arg(activeTunnels > 0
                            ? QCoreApplication::translate("zetty", "，其中 %1 条正在运行的隧道将在保存后停止")
                                  .arg(activeTunnels)
                            : QString());
    } else {
        text = QCoreApplication::translate("zetty",
            "确定删除 SSH 主机“%1”吗？已经打开的会话不会立即断开，但重启后将不再恢复该主机的窗格。")
                   .arg(profile.name);
    }
    QPointer<MainWindow> self(this);
    if (!ZDialog::confirm(this, QCoreApplication::translate("zetty", "删除 SSH 主机"), text,
                          QCoreApplication::translate("zetty", "删除"))
        || !self) {
        return;
    }
    if (!configRepository_.removeProfile(profileId))
        return;
    tunnelCoordinator_.stopRemovedTunnels();
    scheduleSave();
}

void MainWindow::renameProfileGroup(const QString &group)
{
    const QString current = ConfigStore::normalizedProfileGroup(group);
    if (current.isEmpty())
        return;
    const QStringList existing = profileGroupPathsWithParents(data_.profiles);
    QPointer<MainWindow> self(this);
    QString renamed;
    if (!requestProfileGroupName(QCoreApplication::translate("zetty", "重命名分组"), current,
                                 existing, current, &renamed, this)
        || !self) {
        return;
    }
    if (renamed == current)
        return;
    QString error;
    if (!configRepository_.renameProfileGroup(current, renamed, &error)) {
        if (!error.isEmpty())
            showError(QCoreApplication::translate("zetty", "无法重命名分组"), error);
        return;
    }

    const QStringList fromSegments = ConfigStore::profileGroupSegments(current);
    const QStringList toSegments = ConfigStore::profileGroupSegments(renamed);
    auto foldedKey = [](const QStringList &segments) {
        QStringList folded;
        folded.reserve(segments.size());
        for (const QString &segment : segments)
            folded.append(segment.toCaseFolded());
        return folded.join(QLatin1Char('/'));
    };
    const QString fromKey = foldedKey(fromSegments);
    const QString toKey = foldedKey(toSegments);
    if (!fromKey.isEmpty() && !toKey.isEmpty() && fromKey != toKey) {
        QSet<QString> &collapsed = sessionCollapsedProfileGroups();
        QSet<QString> migrated;
        for (const QString &key : collapsed) {
            if (key == fromKey) {
                migrated.insert(toKey);
            } else if (key.startsWith(fromKey + QLatin1Char('/'))) {
                migrated.insert(toKey + key.mid(fromKey.size()));
            } else {
                migrated.insert(key);
            }
        }
        collapsed = migrated;
        persistCollapsedProfileGroups();
        if (hostTreeSidebar_)
            hostTreeSidebar_->rebuild();
    }
    scheduleSave();
}

void MainWindow::openProfileTabWithProxy(const QString &profileId)
{
    const SshProfile *found = configRepository_.findProfile(profileId);
    if (!found) {
        showError(QCoreApplication::translate("zetty", "无法通过临时代理连接"),
                  QCoreApplication::translate("zetty", "该 SSH 主机配置已不存在。"));
        return;
    }
    const SshProfile profile = *found;
    ProxyConfig initial;
    if (profile.proxy.isEnabled()) {
        initial = profile.proxy;
    } else {
        initial.type = data_.terminal.localProxyType != ProxyType::None
            ? data_.terminal.localProxyType
            : ProxyType::Socks5;
        initial.host = data_.terminal.localProxyHost.isEmpty()
            ? QStringLiteral("127.0.0.1")
            : data_.terminal.localProxyHost;
        initial.port = data_.terminal.localProxyPort > 0
            ? data_.terminal.localProxyPort
            : (initial.type == ProxyType::Http ? 17891 : 1080);
    }
    QPointer<MainWindow> self(this);
    TemporaryProxyDialog dialog(false, initial);
    dialog.setCenterAnchor(this);
    if (dialog.exec() != QDialog::Accepted || !self)
        return;
    SessionRequest request = SessionRequest::ssh(profileId);
    request.hasProxyOverride = true;
    request.proxyOverride = dialog.proxy();
    QString error;
    if (!self->openNewTab(request, &error)) {
        self->showError(QCoreApplication::translate("zetty", "无法通过临时代理连接"), error);
        return;
    }
    self->configRepository_.rememberRecentProfile(profileId);
    self->scheduleSave();
}

} // namespace zetty
