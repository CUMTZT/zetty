#pragma once

#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>

#include <functional>

namespace zerminal {

class ConfigRepository;
class SshTunnelManager;

/// Coordinates automatic SSH tunnel startup, interactive-auth fallback tabs,
/// pending auth retries, and cleanup of removed tunnels without QtWidgets.
class TunnelCoordinator : public QObject {
    Q_OBJECT

public:
    struct Callbacks {
        std::function<bool()> isClosing;
        std::function<bool()> isExitBlocked;
        std::function<bool(const QString &profileId)> hasStartingTerminal;
        std::function<bool(const QString &profileId)> hasActiveTerminal;
        std::function<void(const QString &profileId)> openProfileTab;
    };

    TunnelCoordinator(ConfigRepository *configRepo,
                      SshTunnelManager *tunnelManager,
                      QObject *parent = nullptr);

    void setCallbacks(Callbacks callbacks);
    void setTunnelManager(SshTunnelManager *tunnelManager);

    void startAutoStartTunnels();
    void handleTunnelStateChanged(const QString &tunnelId);
    void retryPendingForProfile(const QString &profileId);
    void stopRemovedTunnels();
    void clearTracking();

    const QSet<QString> &pendingAuthRetries() const { return pendingAuthRetries_; }
    const QSet<QString> &autoOpenedAuth() const { return autoOpenedAuth_; }

private:
    bool isClosing() const { return callbacks_.isClosing && callbacks_.isClosing(); }
    bool isBlocked() const
    {
        return isClosing()
            || (callbacks_.isExitBlocked && callbacks_.isExitBlocked());
    }

    QPointer<ConfigRepository> configRepo_;
    QPointer<SshTunnelManager> tunnelManager_;
    Callbacks callbacks_;
    QSet<QString> pendingAuthRetries_;
    QSet<QString> autoOpenedAuth_;
    QSet<QString> autoRetryingTunnelIds_;
};

} // namespace zerminal
