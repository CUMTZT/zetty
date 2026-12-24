#pragma once

#include "app/SshPromptBroker.h"
#include "core/SshPrompt.h"

#include <QObject>
#include <QPointer>

class QDialog;
class QWidget;

namespace zerminal {

class CredentialVault;

/// Presents credential, host-key and vault dialogs for the built-in SSH
/// backend and broker.  Owns prompt serialization/cancellation and vault
/// persistence so MainWindow only wires callers to this service.
class CredentialPromptService : public QObject {
    Q_OBJECT

public:
    CredentialPromptService(CredentialVault &vault, QWidget *dialogParent,
                            QObject *parent = nullptr);
    ~CredentialPromptService() override;

    SshPromptBroker &broker() { return broker_; }
    const SshPromptBroker &broker() const { return broker_; }

    SshPromptResponse handleSync(const SshPromptRequest &request);
    void handleAsync(const SshPromptRequest &request,
                     SshPromptResponseCallback callback,
                     SshPromptCancelledCallback isCancelled = {});
    void setBlocked(bool blocked);
    bool isBlocked() const { return blocked_; }

private:
    SshPromptResponse runPrompt(const SshPromptRequest &request,
                                SshPromptCancelledCallback isCancelled);
    bool saveVaultSecret(const QString &key, const QString &secret,
                         SshPromptCancelledCallback isCancelled);

    CredentialVault &vault_;
    QPointer<QWidget> dialogParent_;
    SshPromptBroker broker_;
    QPointer<QDialog> activePromptDialog_;
    bool blocked_ = false;
};

} // namespace zerminal
