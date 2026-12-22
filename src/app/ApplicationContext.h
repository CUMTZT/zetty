#pragma once

#include "app/ConfigRepository.h"
#include "app/SshPromptBroker.h"
#include "core/CredentialVault.h"
#include "core/SshTunnelManager.h"

#include <QObject>
#include <QString>

namespace zerminal {

/// Shared non-UI services owned independently of any single MainWindow so
/// orchestration logic can evolve toward multi-window and headless testing.
class ApplicationContext : public QObject {
    Q_OBJECT

public:
    ApplicationContext(const QString &configDir, const AppConfigData &initialConfig,
                       QObject *parent = nullptr);
    ~ApplicationContext() override;

    ConfigRepository &configRepository() { return configRepository_; }
    const ConfigRepository &configRepository() const { return configRepository_; }
    CredentialVault &vault() { return vault_; }
    const CredentialVault &vault() const { return vault_; }
    SshPromptBroker &promptBroker() { return promptBroker_; }
    const SshPromptBroker &promptBroker() const { return promptBroker_; }
    SshTunnelManager &tunnelManager() { return tunnelManager_; }
    const SshTunnelManager &tunnelManager() const { return tunnelManager_; }

private:
    ConfigRepository configRepository_;
    CredentialVault vault_;
    SshPromptBroker promptBroker_;
    SshTunnelManager tunnelManager_;
};

} // namespace zerminal
