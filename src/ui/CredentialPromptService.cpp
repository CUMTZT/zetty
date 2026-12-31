#include "ui/CredentialPromptService.h"

#include "core/CredentialVault.h"
#include "core/SecureMemory.h"
#include "ui/Editors.h"
#include "ui/ZDialog.h"

#include <QPointer>
#include <QScopeGuard>

#include <utility>
#include <QCoreApplication>

namespace zetty {

CredentialPromptService::CredentialPromptService(CredentialVault &vault,
                                                 QWidget *dialogParent,
                                                 QObject *parent)
    : QObject(parent)
    , vault_(vault)
    , dialogParent_(dialogParent)
    , broker_(this)
{
    broker_.setPresenter(
        [this](const SshPromptRequest &request,
               SshPromptCancelledCallback isCancelled) {
            return runPrompt(request, std::move(isCancelled));
        });
}

CredentialPromptService::~CredentialPromptService()
{
    setBlocked(true);
}

SshPromptResponse CredentialPromptService::handleSync(const SshPromptRequest &request)
{
    return broker_.handleSync(request);
}

void CredentialPromptService::handleAsync(const SshPromptRequest &request,
                                          SshPromptResponseCallback callback,
                                          SshPromptCancelledCallback isCancelled)
{
    broker_.handleAsync(request, std::move(callback), std::move(isCancelled));
}

void CredentialPromptService::setBlocked(bool blocked)
{
    blocked_ = blocked;
    if (blocked_ && activePromptDialog_)
        activePromptDialog_->close();
    broker_.setBlocked(blocked);
}

SshPromptResponse CredentialPromptService::runPrompt(
    const SshPromptRequest &request, SshPromptCancelledCallback isCancelled)
{
    if (blocked_ || (isCancelled && isCancelled()))
        return SshPromptResponse();
    QPointer<CredentialPromptService> self(this);
    if (!self)
        return SshPromptResponse();
    const auto cancelled = [self, isCancelled]() {
        return !self || self->blocked_ || (isCancelled && isCancelled());
    };

    if (request.type == SshPromptRequest::Type::HostKeyUnknown) {
        HostKeyPromptDialog dialog(request);
        dialog.setCenterAnchor(dialogParent_.data());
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
        || request.type == SshPromptRequest::Type::SocksPassword
        || request.type == SshPromptRequest::Type::ProxyPassword;
    const bool hasVaultKey =
        !request.vaultKey.isEmpty() || !request.fallbackVaultKey.isEmpty();
    if (hasVaultKey) {
        if (cancelled())
            return SshPromptResponse();
        if (vault_.exists() && !vault_.isUnlocked()) {
            VaultPasswordDialog unlock(VaultPasswordDialog::Mode::Unlock, &vault_);
            unlock.setCenterAnchor(dialogParent_.data());
            activePromptDialog_ = &unlock;
            unlock.exec();
            if (self && activePromptDialog_.data() == &unlock)
                activePromptDialog_.clear();
            if (cancelled())
                return SshPromptResponse();
        }
        if (cancelled())
            return SshPromptResponse();
        if (vault_.isUnlocked() && passwordLike) {
            QString hitKey;
            if (!request.vaultKey.isEmpty() && vault_.contains(request.vaultKey))
                hitKey = request.vaultKey;
            else if (!request.fallbackVaultKey.isEmpty()
                     && vault_.contains(request.fallbackVaultKey)) {
                hitKey = request.fallbackVaultKey;
            }
            if (!hitKey.isEmpty()) {
                SshPromptResponse response;
                response.accepted = true;
                response.secret = vault_.secret(hitKey);
                return response;
            }
        }
    }

    if (cancelled())
        return SshPromptResponse();
    SecretPromptDialog dialog(request);
    dialog.setCenterAnchor(dialogParent_.data());
    activePromptDialog_ = &dialog;
    const bool accepted = dialog.exec() == QDialog::Accepted;
    if (self && activePromptDialog_.data() == &dialog)
        activePromptDialog_.clear();
    if (cancelled())
        return SshPromptResponse();
    if (!accepted)
        return SshPromptResponse();
    SshPromptResponse response = dialog.takeResponse();
    if (response.remember && hasVaultKey) {
        if (cancelled()) {
            cleanseString(&response.secret);
            return SshPromptResponse();
        }
        const bool hasSpecificOverride =
            !request.vaultKey.isEmpty() && vault_.isUnlocked()
            && vault_.contains(request.vaultKey);
        const QString targetKey =
            (!request.fallbackVaultKey.isEmpty() && !hasSpecificOverride)
                ? request.fallbackVaultKey
                : request.vaultKey;
        if (!targetKey.isEmpty())
            saveVaultSecret(targetKey, response.secret, isCancelled);
        if (cancelled()) {
            cleanseString(&response.secret);
            return SshPromptResponse();
        }
    }
    return response;
}

bool CredentialPromptService::saveVaultSecret(const QString &key, const QString &secret,
                                              SshPromptCancelledCallback isCancelled)
{
    QPointer<CredentialPromptService> self(this);
    if (!self || blocked_ || (isCancelled && isCancelled()))
        return false;
    const auto cancelled = [self, isCancelled]() {
        return !self || self->blocked_ || (isCancelled && isCancelled());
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
        VaultPasswordDialog create(VaultPasswordDialog::Mode::Create, &vault_);
        create.setCenterAnchor(dialogParent_.data());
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
    if (!vault_.isUnlocked()) {
        VaultPasswordDialog unlock(VaultPasswordDialog::Mode::Unlock, &vault_);
        unlock.setCenterAnchor(dialogParent_.data());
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
    const bool ok = vault_.setSecret(key, secret, &error);
    if (!ok && !error.isEmpty() && !cancelled() && dialogParent_) {
        ZDialog::warning(dialogParent_.data(), QCoreApplication::translate("zetty", "无法保存到密码保险库"), error);
    }
    return ok;
}

} // namespace zetty
