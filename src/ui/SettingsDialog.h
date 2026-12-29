#pragma once

#include "core/Models.h"
#include "core/SshPrompt.h"
#include "ui/IconPainter.h"
#include "ui/VaultTransactionController.h"
#include "ui/ZDialog.h"

#include <QByteArray>
#include <QPointer>
#include <QVBoxLayout>
#include <QVector>
#include <QMap>

class QCloseEvent;
class QFrame;
class QLabel;
class QPushButton;
class QScrollArea;
class QStackedWidget;

namespace zerminal {

class CredentialVault;
class FontPreviewWidget;
class SshConnectionTester;
class SshTunnelManager;
class ThemeCard;

/// Full settings window with appearance, terminal, SFTP, host, jump host, vault,
/// shortcut and about pages. Host/jump edits happen on a working copy which is
/// returned to MainWindow when the dialog is accepted.
class SettingsDialog : public ZDialog {
    Q_OBJECT

public:
    SettingsDialog(const AppConfigData &config, CredentialVault *vault,
                   const QString &configDir, QWidget *parent = nullptr,
                   const QString &initialPage = QStringLiteral("appearance"),
                   SshPromptHandler promptHandler = {},
                   SshTunnelManager *tunnelManager = nullptr);
    ~SettingsDialog() override;

    const AppConfigData &data() const { return data_; }

protected:
    void done(int result) override;
    void closeEvent(QCloseEvent *event) override;

private:
    QScrollArea *wrapPage(QWidget *content);
    QWidget *makePage(const QString &title, const QString &subtitle, QVBoxLayout **outLayout);
    QPushButton *makeNavButton(const QString &text, IconType icon, int pageIndex);
    QFrame *makeCard(QWidget *parent);
    QWidget *buildAppearancePage();
    QWidget *buildTerminalPage();
    QWidget *buildSftpPage();
    QWidget *buildHostsPage();
    QWidget *buildJumpsPage();
    QWidget *buildVaultPage();
    QWidget *buildShortcutsPage();
    QWidget *buildAboutPage();
    void rebuildHosts();
    void rebuildJumps();
    void rebuildVault();
    void rebuildVaultEntries();
    void rebuildShortcuts();
    void updateShortcutConflictMarkers();
    bool prepareVaultMutation(QString *error = nullptr);
    void finishVaultMutation();
    bool rollbackVaultChanges(QString *error = nullptr);
    void resetShortcut(const QString &actionId);
    void clearLayout(QVBoxLayout *layout);
    QWidget *makeHostRow(int index);
    QWidget *makeJumpRow(int index);
    void addProfile();
    void importProfiles();
    void editProfile(int index);
    void deleteProfile(int index);
    void addJumpHost();
    void editJumpHost(int index);
    void deleteJumpHost(int index);
    void startConnectionTest(QPushButton *button, int index, bool jumpHost);
    void updateFontPreview();
    QString vaultEntryLabel(const QString &key) const;
    void save();
    bool confirm(QWidget *parent, const QString &title, const QString &text,
                 const QString &acceptText);

    AppConfigData data_;
    CredentialVault *vault_ = nullptr;
    VaultTransactionController vaultTransaction_;
    QString configDir_;
    SshPromptHandler promptHandler_;
    QPointer<SshTunnelManager> tunnelManager_;
    SshConnectionTester *connectionTester_ = nullptr;
    QStackedWidget *pages_ = nullptr;
    QVector<QString> pageIds_;
    QVector<QPushButton *> navButtons_;

    QVector<ThemeCard *> themeCards_;
    FontPreviewWidget *fontPreview_ = nullptr;

    QWidget *hostsContainer_ = nullptr;
    QVBoxLayout *hostsLayout_ = nullptr;
    QWidget *jumpsContainer_ = nullptr;
    QVBoxLayout *jumpsLayout_ = nullptr;
    QWidget *vaultContainer_ = nullptr;
    QVBoxLayout *vaultLayout_ = nullptr;
    QWidget *vaultEntriesContainer_ = nullptr;
    QVBoxLayout *vaultEntriesLayout_ = nullptr;
    QLabel *vaultFeedbackLabel_ = nullptr;
    QString vaultSearchText_;
    int vaultFilterIndex_ = 0;
    QWidget *shortcutsContainer_ = nullptr;
    QVBoxLayout *shortcutsLayout_ = nullptr;
};

} // namespace zerminal
