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
#include "ui/ZDialog.h"

#include <QEasingCurve>
#include <QPointer>
#include <QSplitter>
#include <QStackedWidget>
#include <QTimer>
#include <QVariantAnimation>

namespace zerminal {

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

} // namespace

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
        if (titleBar_)
            titleBar_->setHostTreeOpen(false);
        hostTreeDrawer_->hide();
        hostTreeDrawer_->setAnimating(false, 0);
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
        if (titleBar_)
            titleBar_->setHostTreeOpen(false);
        hostTreeDrawer_->hide();
        unfreezeAllTerminalViews();
        return;
    }
    const int clampedStart = qBound(0, startWidth, liveTarget);
    hostTreeOpen_ = true;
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
        unfreezeAllTerminalViews();
        return;
    }
    hostTreeAnimationMode_ = HostTreeAnimationMode::Opening;
    hostTreeDrawer_->setAnimating(true, liveTarget);
    setHostTreeLayoutFrozen(true);
    bodySplitter_->setSizes(
        {clampedStart, qMax(1, total - handle - clampedStart)});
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
        if (titleBar_)
            titleBar_->setHostTreeOpen(false);
        hostTreeDrawer_->hide();
        hostTreeDrawer_->setAnimating(false, 0);
        bodySplitter_->setSizes({0, qMax(1, total - handle)});
        unfreezeAllTerminalViews();
        return;
    }
    const int layoutWidth = qMax(clampedStart, hostTreeTargetWidth() > 0
                                                  ? hostTreeTargetWidth()
                                                  : clampedStart);
    hostTreeOpen_ = false;
    if (titleBar_)
        titleBar_->setHostTreeOpen(false);
    hostTreeAnimationMode_ = HostTreeAnimationMode::Closing;
    hostTreeAnimStartWidth_ = clampedStart;
    hostTreeDrawer_->setAnimating(true, layoutWidth);
    setHostTreeLayoutFrozen(true);
    bodySplitter_->setSizes(
        {clampedStart, qMax(0, total - handle - clampedStart)});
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
        if (titleBar_)
            titleBar_->setHostTreeOpen(false);
        if (hostTreeDrawer_) {
            hostTreeDrawer_->hide();
            hostTreeDrawer_->setAnimating(false, 0);
        }
        if (bodySplitter_)
            bodySplitter_->setSizes({0, qMax(1, total - handle)});
        unfreezeAllTerminalViews();
        return;
    }
    const int liveTarget = hostTreeTargetWidth();
    if (liveTarget <= 0) {
        hostTreeOpen_ = false;
        if (titleBar_)
            titleBar_->setHostTreeOpen(false);
        if (hostTreeDrawer_) {
            hostTreeDrawer_->hide();
            hostTreeDrawer_->setAnimating(false, 0);
        }
        if (bodySplitter_)
            bodySplitter_->setSizes({0, qMax(1, total - handle)});
        unfreezeAllTerminalViews();
        return;
    }
    hostTreeOpen_ = true;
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
    unfreezeAllTerminalViews();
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
                               ConfigStore::profileGroupNames(data_.profiles));
    dialog.setCenterAnchor(this);
    if (dialog.exec() != QDialog::Accepted || !self)
        return;
    SshProfile profile = dialog.profile();
    if (profile.id.isEmpty())
        profile.id = ConfigStore::newId();
    if (!configRepository_.addProfile(profile)) {
        showError(QStringLiteral("无法新建 SSH 主机"),
                  QStringLiteral("SSH 主机配置无效或标识冲突。"));
        return;
    }
    scheduleSave();
}

void MainWindow::editProfile(const QString &profileId)
{
    const SshProfile *found = configRepository_.findProfile(profileId);
    if (!found) {
        showError(QStringLiteral("无法编辑 SSH 主机"),
                  QStringLiteral("该 SSH 主机配置已不存在。"));
        return;
    }
    const SshProfile current = *found;
    QPointer<MainWindow> self(this);
    ProfileEditorDialog dialog(current, data_.jumpHosts,
                               ConfigStore::profileGroupNames(data_.profiles));
    dialog.setCenterAnchor(this);
    if (dialog.exec() != QDialog::Accepted || !self)
        return;
    if (!configRepository_.updateProfile(profileId, dialog.profile())) {
        showError(QStringLiteral("无法保存 SSH 主机"),
                  QStringLiteral("SSH 主机配置无效或标识冲突。"));
        return;
    }
    scheduleSave();
}

void MainWindow::duplicateProfile(const QString &profileId)
{
    const SshProfile *found = configRepository_.findProfile(profileId);
    if (!found) {
        showError(QStringLiteral("无法复制 SSH 主机"),
                  QStringLiteral("该 SSH 主机配置已不存在。"));
        return;
    }
    SshProfile copy = *found;
    copy.id = ConfigStore::newId();
    const QString baseName = QStringLiteral("%1 (副本)")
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
        showError(QStringLiteral("无法复制 SSH 主机"),
                  QStringLiteral("SSH 主机配置无效。"));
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
        text = QStringLiteral(
            "SSH 主机“%1”正被 %2 条 SSH 隧道引用。删除主机会同时删除这些隧道%3；"
            "已经打开的会话不会立即断开，但重启后将不再恢复该主机的窗格。是否继续？")
                   .arg(profile.name)
                   .arg(referencedTunnels)
                   .arg(activeTunnels > 0
                            ? QStringLiteral("，其中 %1 条正在运行的隧道将在保存后停止")
                                  .arg(activeTunnels)
                            : QString());
    } else {
        text = QStringLiteral(
            "确定删除 SSH 主机“%1”吗？已经打开的会话不会立即断开，但重启后将不再恢复该主机的窗格。")
                   .arg(profile.name);
    }
    QPointer<MainWindow> self(this);
    if (!ZDialog::confirm(this, QStringLiteral("删除 SSH 主机"), text,
                          QStringLiteral("删除"))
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
    if (!requestProfileGroupName(QStringLiteral("重命名分组"), current,
                                 existing, current, &renamed, this)
        || !self) {
        return;
    }
    if (renamed == current)
        return;
    QString error;
    if (!configRepository_.renameProfileGroup(current, renamed, &error)) {
        if (!error.isEmpty())
            showError(QStringLiteral("无法重命名分组"), error);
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
        if (hostTreeSidebar_)
            hostTreeSidebar_->rebuild();
    }
    scheduleSave();
}

void MainWindow::openProfileTabWithProxy(const QString &profileId)
{
    const SshProfile *found = configRepository_.findProfile(profileId);
    if (!found) {
        showError(QStringLiteral("无法通过临时代理连接"),
                  QStringLiteral("该 SSH 主机配置已不存在。"));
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
        self->showError(QStringLiteral("无法通过临时代理连接"), error);
        return;
    }
    self->configRepository_.rememberRecentProfile(profileId);
    self->scheduleSave();
}

} // namespace zerminal
