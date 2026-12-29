#pragma once

#include "core/Models.h"
#include "core/SshConfigImport.h"
#include "core/SshPrompt.h"
#include "ui/ZDialog.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QProgressBar;
class QPushButton;
class QStackedWidget;

namespace Ui {
class ProfileEditorForm;
class JumpHostEditorForm;
}

namespace zerminal {

class CredentialVault;

/// Prompts for a tab title. Returns true when accepted; an empty title means
/// "restore the terminal's default title".
bool requestTabTitle(const QString &currentTitle, QString *title,
                     QWidget *parent = nullptr);
bool requestProfileGroupName(const QString &title, const QString &initialGroup,
                             const QStringList &existingGroups,
                             const QString &ignoredGroup, QString *groupName,
                             QWidget *parent = nullptr);

/// Editor for an SSH host profile (name, host, identity, backend, jump chain).
class ProfileEditorDialog : public ZDialog {
    Q_OBJECT

public:
    ProfileEditorDialog(const SshProfile &profile, const QVector<JumpHost> &jumpHosts,
                        const QStringList &existingGroups, QWidget *parent = nullptr,
                        const QVector<CredentialIdentity> &identities = {});
    ~ProfileEditorDialog() override;
    SshProfile profile() const { return result_; }

private:
    void updateBackendUi();
    void updateProxyUi();
    void showResolvedConfig();
    void updateJumpButtons();
    void moveJump(int delta);
    void browseIdentity();
    void createGroup();
    int addGroupOption(const QString &group);
    void submit();
    void setError(const QString &message);

    SshProfile result_;
    QVector<JumpHost> jumpHosts_;
    QWidget *formWidget_ = nullptr;
    Ui::ProfileEditorForm *ui_ = nullptr;
    QStackedWidget *backendLabelStack_ = nullptr;
    QStackedWidget *backendControlStack_ = nullptr;
    QComboBox *identityCombo_ = nullptr;
};

/// Editor for a reusable jump host entry.
class JumpHostEditorDialog : public ZDialog {
    Q_OBJECT

public:
    JumpHostEditorDialog(const JumpHost &jumpHost, QWidget *parent = nullptr,
                         const QVector<CredentialIdentity> &identities = {});
    ~JumpHostEditorDialog() override;
    JumpHost jumpHost() const { return result_; }

private:
    void browseIdentity();
    void submit();
    void setError(const QString &message);

    JumpHost result_;
    QWidget *formWidget_ = nullptr;
    Ui::JumpHostEditorForm *ui_ = nullptr;
    QComboBox *identityCombo_ = nullptr;
};

/// One-off SSH connection entry.  The parsed profile is kept only in memory.
class QuickConnectDialog : public ZDialog {
    Q_OBJECT

public:
    explicit QuickConnectDialog(QWidget *parent = nullptr);
    SshProfile profile() const { return profile_; }

private:
    void submit();

    QLineEdit *input_ = nullptr;
    QLabel *error_ = nullptr;
    SshProfile profile_;
};

/// Selection list for importing Host aliases from ~/.ssh/config.
class SshConfigImportDialog : public ZDialog {
    Q_OBJECT

public:
    SshConfigImportDialog(const QVector<SshConfigAliasInfo> &aliases,
                          const QStringList &files, QWidget *parent = nullptr);
    QStringList selectedAliases() const;

private:
    void updateImportState();

    QVector<SshConfigAliasInfo> aliases_;
    QListWidget *list_ = nullptr;
    QCheckBox *selectAll_ = nullptr;
    QPushButton *importButton_ = nullptr;
};

/// Password / passphrase / keyboard-interactive prompt for the built-in SSH
/// backend. The caller handles vault lookup and optional persistence.
class SecretPromptDialog : public ZDialog {
    Q_OBJECT

public:
    SecretPromptDialog(const SshPromptRequest &request, QWidget *parent = nullptr);
    ~SecretPromptDialog() override;
    SshPromptResponse response() const { return response_; }
    SshPromptResponse takeResponse();

private:
    void submit();
    void setError(const QString &message);

    SshPromptRequest request_;
    SshPromptResponse response_;
    QLineEdit *secret_ = nullptr;
    QCheckBox *remember_ = nullptr;
    QLabel *error_ = nullptr;
};

/// Confirmation dialog for an unknown SSH host key (trust-on-first-use).
class HostKeyPromptDialog : public ZDialog {
    Q_OBJECT

public:
    HostKeyPromptDialog(const SshPromptRequest &request, QWidget *parent = nullptr);
    SshPromptResponse response() const { return response_; }

private:
    SshPromptResponse response_;
};

/// Master-password dialog that performs the vault operation itself and shows
/// errors inline, so wrong master passwords can be retried directly.
class VaultPasswordDialog : public ZDialog {
    Q_OBJECT

public:
    enum class Mode {
        Create,
        Unlock,
        Change,
        Upgrade,
    };

    VaultPasswordDialog(Mode mode, CredentialVault *vault, QWidget *parent = nullptr);
    ~VaultPasswordDialog() override;

private:
    void submit();
    void setError(const QString &message);
    void updatePasswordStrength();

    Mode mode_;
    CredentialVault *vault_ = nullptr;
    QLineEdit *currentPassword_ = nullptr;
    QLineEdit *password_ = nullptr;
    QLineEdit *confirm_ = nullptr;
    QProgressBar *strengthBar_ = nullptr;
    QLabel *strengthLabel_ = nullptr;
    QLabel *error_ = nullptr;
};

} // namespace zerminal
