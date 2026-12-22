#include "app/ApplicationContext.h"

#include <QDir>
#include <QPointer>

namespace zerminal {

ApplicationContext::ApplicationContext(const QString &configDir,
                                       const AppConfigData &initialConfig,
                                       QObject *parent)
    : QObject(parent)
    , configRepository_(QDir::cleanPath(configDir), initialConfig, this)
    , vault_(CredentialVault::vaultFilePath(QDir::cleanPath(configDir)))
    , promptBroker_(this)
    , tunnelManager_(this)
{
    QPointer<SshPromptBroker> broker(&promptBroker_);
    tunnelManager_.setPromptHandler(
        [broker](const SshPromptRequest &request,
                 SshPromptResponseCallback callback,
                 SshPromptCancelledCallback isCancelled) {
            if (broker) {
                broker->handleAsync(request, std::move(callback), std::move(isCancelled));
            } else if (callback) {
                callback(SshPromptResponse());
            }
        });
}

ApplicationContext::~ApplicationContext()
{
    promptBroker_.setBlocked(true);
    tunnelManager_.stopAll(false);
}

} // namespace zerminal
