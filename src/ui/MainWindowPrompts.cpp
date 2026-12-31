#include "ui/MainWindow.h"

#include "Version.h"
#include "core/ConfigStore.h"
#include "core/Logging.h"
#include "core/SessionLauncher.h"
#include "core/SftpClient.h"
#include "core/ShortcutModel.h"
#include "core/SplitTreeModel.h"
#include "core/SshEndpointKey.h"
#include "core/SshTunnelManager.h"
#include "ui/Editors.h"
#include "ui/FramedWindow.h"
#include "ui/HomePage.h"
#include "ui/IconPainter.h"
#include "ui/ProfileSelectorDialog.h"
#include "ui/SettingsDialog.h"
#include "ui/ShortcutUtils.h"
#include "ui/Theme.h"
#include "ui/TitleBar.h"
#include "ui/TunnelDialogs.h"
#include "ui/ZDialog.h"
#include "ui/ZTabBar.h"

#include <QAction>
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStackedWidget>
#include <QTextEdit>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace zetty {

void MainWindow::showError(const QString &title, const QString &message)
{
    ZDialog::warning(this, title, message);
}

void MainWindow::showAbout()
{
    ZDialog::about(
        this, QCoreApplication::translate("zetty", "关于 Zetty"),
        QCoreApplication::translate("zetty", "Zetty %1\n\nQt 5 / Qt 6 现代终端：自定义 VT 终端渲染、"
                       "嵌套分屏、双 SSH 后端、SFTP 与加密密码保险库。")
            .arg(QStringLiteral(ZETTY_VERSION_STRING)));
}

void MainWindow::showSettings(const QString &page)
{
    QPointer<MainWindow> self(this);
    SettingsDialog dialog(data_, &vault_, configDir_, nullptr, page,
                          [self](const SshPromptRequest &request,
                                 SshPromptResponseCallback callback,
                                 SshPromptCancelledCallback isCancelled) {
                              if (self) {
                                  self->promptService_.handleAsync(
                                      request, std::move(callback), std::move(isCancelled));
                              } else if (callback) {
                                  callback(SshPromptResponse());
                              }
                          },
                          tunnelManager_);
    dialog.setCenterAnchor(this);
    settingsDialog_ = &dialog;
    const int result = dialog.exec();
    if (!self)
        return;
    if (self->settingsDialog_.data() == &dialog)
        self->settingsDialog_.clear();
    if (result == QDialog::Accepted)
        self->applySettingsData(dialog.data());
    else
        self->refreshWorkspaceStatusBar();
}

void MainWindow::showProfilesMenu()
{
    QPointer<MainWindow> self(this);
    // The selector uses its owner for the backdrop and window bounds. The
    // nested event loop may destroy both widgets before exec() returns.
    QPointer<ProfileSelectorDialog> dialog =
        new ProfileSelectorDialog(data_.profiles, data_.recentProfileIds, this);
    dialog->exec();
    if (!dialog)
        return;
    const ProfileSelectorDialog::Choice choice = dialog->choice();
    const QString profileId = dialog->profileId();
    delete dialog.data();
    if (!self)
        return;
    self->persistCollapsedProfileGroups();
    switch (choice) {
    case ProfileSelectorDialog::Choice::Profile:
        self->openProfileTab(profileId);
        break;
    case ProfileSelectorDialog::Choice::QuickConnect:
        self->quickConnect();
        break;
    case ProfileSelectorDialog::Choice::Tunnels:
        self->showTunnelManager();
        break;
    case ProfileSelectorDialog::Choice::CreateProfile:
        self->createProfile();
        break;
    case ProfileSelectorDialog::Choice::ManageProfiles:
        self->showSettings(QStringLiteral("hosts"));
        break;
    case ProfileSelectorDialog::Choice::ClearRecent:
        self->configRepository_.clearRecentProfiles();
        self->scheduleSave();
        break;
    case ProfileSelectorDialog::Choice::None:
        break;
    }
}

void MainWindow::quickConnect()
{
    QPointer<MainWindow> self(this);
    QuickConnectDialog dialog;
    dialog.setCenterAnchor(this);
    if (dialog.exec() != QDialog::Accepted || !self)
        return;
    SshProfile profile = dialog.profile();
    if (profile.id.isEmpty())
        profile.id = ConfigStore::newId();
    configRepository_.registerEphemeralProfile(profile);
    QString error;
    if (!self->openNewTab(SessionRequest::ssh(profile.id), &error)) {
        self->configRepository_.removeEphemeralProfile(profile.id);
        self->showError(QCoreApplication::translate("zetty", "无法快速连接"), error);
    }
}

void MainWindow::showTunnelManager()
{
    if (!tunnelManager_)
        return;
    if (tunnelManagerWindow_) {
        tunnelManagerWindow_->show();
        tunnelManagerWindow_->raise();
        tunnelManagerWindow_->activateWindow();
        return;
    }
    const QPointer<MainWindow> self(this);
    auto *dialog = new TunnelManagerDialog(
        &configRepository_, tunnelManager_,
        [self]() {
            if (self && !self->closing_)
                self->saveNow(false);
        },
        this);
    tunnelManagerWindow_ = dialog;
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

void MainWindow::startAutoStartTunnels()
{
    tunnelCoordinator_.startAutoStartTunnels();
}

void MainWindow::onTunnelStateChanged(const QString &tunnelId)
{
    tunnelCoordinator_.handleTunnelStateChanged(tunnelId);
    refreshWorkspaceStatusBar();
}

void MainWindow::retryPendingTunnelsForProfile(const QString &profileId)
{
    tunnelCoordinator_.retryPendingForProfile(profileId);
}

bool MainWindow::profileHasStartingTerminal(const QString &profileId) const
{
    if (profileId.isEmpty())
        return false;
    for (TabPage *tab : tabs_) {
        for (Pane *pane : tab->panes()) {
            if (!pane || pane->request().profileId != profileId)
                continue;
            if (pane->view() && pane->view()->state() == TerminalView::State::Starting)
                return true;
        }
    }
    return false;
}

bool MainWindow::profileHasActiveTerminal(const QString &profileId) const
{
    if (profileId.isEmpty())
        return false;
    for (TabPage *tab : tabs_) {
        for (Pane *pane : tab->panes()) {
            if (!pane || pane->request().profileId != profileId)
                continue;
            const TerminalView::State state =
                pane->view() ? pane->view()->state() : TerminalView::State::Idle;
            if (state == TerminalView::State::Starting
                || state == TerminalView::State::Running
                || state == TerminalView::State::Unknown) {
                return true;
            }
        }
    }
    return false;
}

void MainWindow::clearTunnelAuthTracking()
{
    tunnelCoordinator_.clearTracking();
}

QString MainWindow::activeTerminalControlPath(const SshProfile &profile,
                                              const QVector<JumpHost> &jumps) const
{
    for (TabPage *tab : tabs_) {
        for (Pane *pane : tab->panes()) {
            TerminalView *view = pane ? pane->view() : nullptr;
            if (!view || view->state() != TerminalView::State::Running)
                continue;
            const LaunchSpec &spec = view->launchSpec();
            if (!spec.hasSshSnapshot || spec.isLocal
                || spec.backend != LaunchBackend::Process) {
                continue;
            }
            if (spec.sshControlPath.isEmpty()
                || !QFileInfo::exists(spec.sshControlPath)) {
                continue;
            }
            if (!SshEndpointKey::sameConnection(spec.sshProfile, profile)
                || !SshEndpointKey::sameJumpChain(spec.sshJumpHosts, jumps)) {
                continue;
            }
            return spec.sshControlPath;
        }
    }
    return QString();
}

void MainWindow::applySettingsData(const AppConfigData &data)
{
    const int previousBaseFontSize = data_.appearance.fontSize;
    const QString previousLanguage = data_.appearance.language;
    configRepository_.applySettings(data);
    if (data_.appearance.fontSize != previousBaseFontSize)
        zoomDelta_ = 0;
    tunnelCoordinator_.stopRemovedTunnels();
    if (!data_.session.autoReconnectOnDisconnect)
        cancelAllAutoReconnects(true);
    if (auto *dialog =
            qobject_cast<TunnelManagerDialog *>(tunnelManagerWindow_.data())) {
        dialog->refresh();
    }
    ThemeManager::instance().setTheme(data_.appearance.themeId);
    const AppearanceSettings appearance = displayAppearance();
    for (TabPage *tab : tabs_) {
        tab->applySettings(appearance, data_.terminal);
        for (Pane *pane : tab->panes()) {
            pane->applySftpSettings(data_.sftp);
            pane->setSftpReconnectPolicy(
                data_.session.autoReconnectOnDisconnect,
                data_.session.reconnectAttempts,
                qBound(1, data_.session.reconnectInterval, 60) * 1000);
        }
    }
    applyChromeVisibility();
    refreshShortcutBindings();
    refreshWorkspaceStatusBar();
    saveNow(true);
    if (data_.appearance.language != previousLanguage) {
        ZDialog::information(
            this, QCoreApplication::translate("zetty", "语言设置已保存"),
            QCoreApplication::translate("zetty", "新的界面语言将在重启 Zetty 后生效。"));
    }
}

void MainWindow::pruneEphemeralProfiles()
{
    if (!configRepository_.hasEphemeralProfiles())
        return;
    QSet<QString> keep;
    for (TabPage *tab : tabs_) {
        if (!tab)
            continue;
        for (Pane *pane : tab->panes()) {
            if (pane && !pane->request().profileId.isEmpty())
                keep.insert(pane->request().profileId);
        }
    }
    for (const ClosedTab &closed : closedTabs_) {
        QVector<SessionRequest> requests;
        collectLeafRequests(closed.layout, &requests);
        for (const SessionRequest &request : requests) {
            if (!request.profileId.isEmpty())
                keep.insert(request.profileId);
        }
    }
    configRepository_.pruneEphemeralProfiles(keep);
}

SshPromptResponse MainWindow::handleSshPrompt(const SshPromptRequest &request)
{
    return promptService_.handleSync(request);
}

} // namespace zetty
