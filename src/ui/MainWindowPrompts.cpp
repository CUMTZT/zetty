#include "ui/MainWindow.h"

#include "Version.h"
#include "core/ConfigStore.h"
#include "core/Logging.h"
#include "core/SecureMemory.h"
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
#include <QScopeGuard>
#include <QStackedWidget>
#include <QTextEdit>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace zerminal {

void MainWindow::showError(const QString &title, const QString &message)
{
    ZDialog::warning(this, title, message);
}

void MainWindow::showAbout()
{
    ZDialog::about(
        this, QStringLiteral("关于 Zerminal"),
        QStringLiteral("Zerminal %1\n\nQt 5 / Qt 6 现代终端：自定义 VT 终端渲染、"
                       "嵌套分屏、双 SSH 后端、SFTP 与加密密码保险库。")
            .arg(QStringLiteral(ZERMINAL_VERSION_STRING)));
}

void MainWindow::showSettings(const QString &page)
{
    QPointer<MainWindow> self(this);
    SettingsDialog dialog(data_, &vault_, configDir_, nullptr, page,
                          [self](const SshPromptRequest &request,
                                 SshPromptResponseCallback callback,
                                 SshPromptCancelledCallback isCancelled) {
                              if (self) {
                                  self->handleSshPromptAsync(request, std::move(callback),
                                                             std::move(isCancelled));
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
}

void MainWindow::showProfilesMenu()
{
    QPointer<MainWindow> self(this);
    ProfileSelectorDialog *dialog =
        new ProfileSelectorDialog(data_.profiles, data_.recentProfileIds, nullptr);
    dialog->setAnchorWidget(this);
    const int result = dialog->exec();
    Q_UNUSED(result)
    if (!self) {
        delete dialog;
        return;
    }
    const ProfileSelectorDialog::Choice choice = dialog->choice();
    const QString profileId = dialog->profileId();
    delete dialog;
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
        self->data_.recentProfileIds.clear();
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
        self->showError(QStringLiteral("无法快速连接"), error);
    }
}

AppConfigData MainWindow::launchConfig() const
{
    return configRepository_.launchConfig();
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
        [self]() -> AppConfigData * { return self ? &self->data_ : nullptr; },
        tunnelManager_,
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
    configRepository_.applySettings(data);
    tunnelCoordinator_.stopRemovedTunnels();
    if (!data_.session.autoReconnectOnDisconnect)
        cancelAllAutoReconnects(true);
    if (auto *dialog =
            qobject_cast<TunnelManagerDialog *>(tunnelManagerWindow_.data())) {
        dialog->refresh();
    }
    ThemeManager::instance().setTheme(data_.appearance.themeId);
    for (TabPage *tab : tabs_) {
        tab->applySettings(data_.appearance, data_.terminal);
        for (Pane *pane : tab->panes()) {
            pane->applySftpSettings(data_.sftp);
            pane->setSftpReconnectPolicy(
                data_.session.autoReconnectOnDisconnect,
                data_.session.reconnectAttempts,
                qBound(1, data_.session.reconnectInterval, 60) * 1000);
        }
    }
    refreshShortcutBindings();
    saveNow(true);
}

void MainWindow::createProfile()
{
    SshProfile fresh;
    QPointer<MainWindow> self(this);
    ProfileEditorDialog dialog(fresh, data_.jumpHosts,
                               ConfigStore::profileGroupNames(data_.profiles));
    dialog.setCenterAnchor(this);
    if (dialog.exec() != QDialog::Accepted || !self)
        return;
    SshProfile profile = dialog.profile();
    if (profile.id.isEmpty())
        profile.id = ConfigStore::newId();
    data_.profiles.append(profile);
    ConfigStore::normalize(&data_);
    scheduleSave();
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
    return promptBroker_.handleSync(request);
}

void MainWindow::handleSshPromptAsync(const SshPromptRequest &request,
                                      SshPromptResponseCallback callback,
                                      SshPromptCancelledCallback isCancelled)
{
    promptBroker_.handleAsync(request, std::move(callback), std::move(isCancelled));
}

SshPromptResponse MainWindow::runSshPromptDialog(const SshPromptRequest &request,
                                                 SshPromptCancelledCallback isCancelled)
{
    if (exitPromptsBlocked_ || closing_ || (isCancelled && isCancelled()))
        return SshPromptResponse();
    QPointer<MainWindow> self(this);
    if (!self)
        return SshPromptResponse();
    const auto cancelled = [self, isCancelled]() {
        return !self || self->exitPromptsBlocked_ || self->closing_
            || (isCancelled && isCancelled());
    };

    if (request.type == SshPromptRequest::Type::HostKeyUnknown) {
        HostKeyPromptDialog dialog(request);
        dialog.setCenterAnchor(this);
        activePromptDialog_ = &dialog;
        const bool accepted = dialog.exec() == QDialog::Accepted;
        if (self && activePromptDialog_.data() == &dialog)
            activePromptDialog_.clear();
        if (cancelled())
            return SshPromptResponse();
        if (accepted) {
            SshPromptResponse response = dialog.response();
            cleanseString(&response.secret);
            return response;
        }
        return SshPromptResponse();
    }

    const bool passwordLike = request.type == SshPromptRequest::Type::Password
        || request.type == SshPromptRequest::Type::Passphrase
        || request.type == SshPromptRequest::Type::SocksPassword;
    if (!request.vaultKey.isEmpty()) {
        if (cancelled())
            return SshPromptResponse();
        if (self->vault_.exists() && !self->vault_.isUnlocked()) {
            VaultPasswordDialog unlock(VaultPasswordDialog::Mode::Unlock, &self->vault_);
            unlock.setCenterAnchor(this);
            activePromptDialog_ = &unlock;
            unlock.exec();
            if (self && activePromptDialog_.data() == &unlock)
                activePromptDialog_.clear();
            if (cancelled())
                return SshPromptResponse();
        }
        if (cancelled())
            return SshPromptResponse();
        if (self->vault_.isUnlocked() && self->vault_.contains(request.vaultKey)
            && passwordLike) {
            SshPromptResponse response;
            response.accepted = true;
            response.secret = self->vault_.secret(request.vaultKey);
            return response;
        }
    }

    if (cancelled())
        return SshPromptResponse();
    SecretPromptDialog dialog(request);
    dialog.setCenterAnchor(this);
    activePromptDialog_ = &dialog;
    const bool accepted = dialog.exec() == QDialog::Accepted;
    if (self && activePromptDialog_.data() == &dialog)
        activePromptDialog_.clear();
    if (cancelled())
        return SshPromptResponse();
    if (!accepted)
        return SshPromptResponse();
    SshPromptResponse response = dialog.takeResponse();
    if (response.remember && !request.vaultKey.isEmpty()) {
        if (cancelled()) {
            cleanseString(&response.secret);
            return SshPromptResponse();
        }
        self->saveVaultSecret(request.vaultKey, response.secret, isCancelled);
        if (cancelled()) {
            cleanseString(&response.secret);
            return SshPromptResponse();
        }
    }
    return response;
}

bool MainWindow::saveVaultSecret(const QString &key, const QString &secret,
                                 SshPromptCancelledCallback isCancelled)
{
    QPointer<MainWindow> self(this);
    if (!self || exitPromptsBlocked_ || closing_ || (isCancelled && isCancelled()))
        return false;
    const auto cancelled = [self, isCancelled]() {
        return !self || self->exitPromptsBlocked_ || self->closing_
            || (isCancelled && isCancelled());
    };
    const auto activateDialog = [self](QDialog *dialog) {
        if (self)
            self->activePromptDialog_ = dialog;
        return qScopeGuard([self, dialog]() {
            if (self && self->activePromptDialog_.data() == dialog)
                self->activePromptDialog_.clear();
        });
    };
    if (!vault_.exists()) {
        if (cancelled())
            return false;
        VaultPasswordDialog create(VaultPasswordDialog::Mode::Create, &self->vault_);
        create.setCenterAnchor(this);
        bool accepted = false;
        {
            const auto guard = activateDialog(&create);
            accepted = create.exec() == QDialog::Accepted;
        }
        if (cancelled() || !accepted)
            return false;
    }
    if (cancelled())
        return false;
    if (!self->vault_.isUnlocked()) {
        VaultPasswordDialog unlock(VaultPasswordDialog::Mode::Unlock, &self->vault_);
        unlock.setCenterAnchor(this);
        bool accepted = false;
        {
            const auto guard = activateDialog(&unlock);
            accepted = unlock.exec() == QDialog::Accepted;
        }
        if (cancelled() || !accepted)
            return false;
    }
    if (cancelled())
        return false;
    QString error;
    const bool ok = self->vault_.setSecret(key, secret, &error);
    if (!ok && !error.isEmpty() && !cancelled()) {
        self->showError(QStringLiteral("无法保存到密码保险库"), error);
    }
    return ok;
}

} // namespace zerminal
