#include "app/TunnelCoordinator.h"

#include "app/ConfigRepository.h"
#include "core/ConfigStore.h"
#include "core/SshTunnelManager.h"

namespace zerminal {

TunnelCoordinator::TunnelCoordinator(ConfigRepository *configRepo,
                                     SshTunnelManager *tunnelManager,
                                     QObject *parent)
    : QObject(parent)
    , configRepo_(configRepo)
    , tunnelManager_(tunnelManager)
{
}

void TunnelCoordinator::setCallbacks(Callbacks callbacks)
{
    callbacks_ = std::move(callbacks);
}

void TunnelCoordinator::setTunnelManager(SshTunnelManager *tunnelManager)
{
    tunnelManager_ = tunnelManager;
}

void TunnelCoordinator::startAutoStartTunnels()
{
    if (!configRepo_ || !tunnelManager_ || isBlocked())
        return;
    const AppConfigData &data = configRepo_->data();
    for (const SshTunnel &tunnel : data.tunnels) {
        if (!tunnel.autoStart || tunnelManager_->isActive(tunnel.id))
            continue;
        tunnelManager_->startTunnel(tunnel, data);
    }
}

void TunnelCoordinator::handleTunnelStateChanged(const QString &tunnelId)
{
    if (!configRepo_ || !tunnelManager_ || isClosing())
        return;
    const SshTunnelManager::State state = tunnelManager_->state(tunnelId);
    if (state == SshTunnelManager::State::Starting) {
        if (!autoRetryingTunnelIds_.contains(tunnelId)) {
            pendingAuthRetries_.remove(tunnelId);
            autoOpenedAuth_.remove(tunnelId);
        }
        return;
    }
    if (state == SshTunnelManager::State::Running
        || state == SshTunnelManager::State::Stopped) {
        pendingAuthRetries_.remove(tunnelId);
        autoOpenedAuth_.remove(tunnelId);
        return;
    }
    if (state != SshTunnelManager::State::Failed)
        return;
    if (!tunnelManager_->needsInteractiveAuthentication(tunnelId)) {
        pendingAuthRetries_.remove(tunnelId);
        return;
    }
    if (autoOpenedAuth_.contains(tunnelId))
        return;

    const AppConfigData &data = configRepo_->data();
    const SshTunnel *tunnel = nullptr;
    for (const SshTunnel &candidate : data.tunnels) {
        if (candidate.id == tunnelId) {
            tunnel = &candidate;
            break;
        }
    }
    if (!tunnel)
        return;
    const SshProfile *profile = nullptr;
    for (const SshProfile &candidate : data.profiles) {
        if (candidate.id == tunnel->profileId) {
            profile = &candidate;
            break;
        }
    }
    if (!profile
        || ConfigStore::normalizedSshBackend(profile->backend)
               != QLatin1String("openssh")) {
        return;
    }

    autoOpenedAuth_.insert(tunnelId);
    pendingAuthRetries_.insert(tunnelId);
    if (callbacks_.hasStartingTerminal
        && callbacks_.hasStartingTerminal(profile->id)) {
        return;
    }
    if (callbacks_.hasActiveTerminal
        && callbacks_.hasActiveTerminal(profile->id)) {
        pendingAuthRetries_.remove(tunnelId);
        autoOpenedAuth_.remove(tunnelId);
        return;
    }
    if (callbacks_.openProfileTab)
        callbacks_.openProfileTab(profile->id);
}

void TunnelCoordinator::retryPendingForProfile(const QString &profileId)
{
    if (profileId.isEmpty() || !configRepo_ || !tunnelManager_ || isBlocked())
        return;
    const AppConfigData &data = configRepo_->data();
    const QSet<QString> pending = pendingAuthRetries_;
    for (const QString &tunnelId : pending) {
        const SshTunnel *tunnel = nullptr;
        for (const SshTunnel &candidate : data.tunnels) {
            if (candidate.id == tunnelId) {
                tunnel = &candidate;
                break;
            }
        }
        if (!tunnel) {
            pendingAuthRetries_.remove(tunnelId);
            autoOpenedAuth_.remove(tunnelId);
            continue;
        }
        if (tunnel->profileId != profileId)
            continue;
        pendingAuthRetries_.remove(tunnelId);
        if (tunnelManager_->isActive(tunnelId))
            continue;
        autoRetryingTunnelIds_.insert(tunnelId);
        tunnelManager_->startTunnel(*tunnel, data);
        autoRetryingTunnelIds_.remove(tunnelId);
    }
}

void TunnelCoordinator::stopRemovedTunnels()
{
    if (!configRepo_ || !tunnelManager_)
        return;
    const AppConfigData &data = configRepo_->data();
    for (const QString &id : tunnelManager_->activeTunnelIds()) {
        bool exists = false;
        for (const SshTunnel &tunnel : data.tunnels) {
            if (tunnel.id == id) {
                exists = true;
                break;
            }
        }
        if (!exists)
            tunnelManager_->stopTunnel(id);
    }
}

void TunnelCoordinator::clearTracking()
{
    pendingAuthRetries_.clear();
    autoOpenedAuth_.clear();
    autoRetryingTunnelIds_.clear();
}

} // namespace zerminal
