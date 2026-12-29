#include "app/ConfigRepository.h"
#include "core/Models.h"
#include "core/CredentialVault.h"
#include "core/CredentialVaultKey.h"
#include "core/SshTunnelManager.h"
#include "ui/CredentialPromptService.h"
#include "ui/Editors.h"
#include "ui/ProfileSelectorDialog.h"
#include "ui/SettingsDialog.h"
#include "ui/TemporaryProxyDialog.h"
#include "ui/TunnelDialogs.h"

#include <QAbstractButton>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QScopeGuard>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QTemporaryDir>
#include <QtTest>

using namespace zerminal;

static SshProfile selectorProfile(const QString &id, const QString &name,
                                  const QString &group)
{
    SshProfile profile;
    profile.id = id;
    profile.name = name;
    profile.host = name.toLower() + QStringLiteral(".example.com");
    profile.group = group;
    return profile;
}

class TestProfileEditor : public QObject {
    Q_OBJECT

private slots:
    void groupComboShowsExistingGroups();
    void newGroupButtonAddsAndSelectsGroup();
    void newGroupValidatesNames();
    void settingsRowsHaveConnectionTestButtons();
    void quickConnectDialogAcceptsInput();
    void sshConfigImportDialogChecksAliases();
    void profileSelectorOffersQuickConnect();
    void profileSelectorOffersTunnels();
    void profileSelectorShowsFolderTreeAndCollapses();
    void profileSelectorShowsRecentConnections();
    void profileSelectorClearsRecentConnections();
    void profileSelectorPanelSettlesCentered();
    void profileSelectorUsesAnchorGeometry();
    void deleteProfileWarnsAndRemovesTunnels();
    void settingsCancelRollsBackVaultChanges();
    void settingsCancelKeepsConcurrentVaultWrite();
    void settingsCancelPreservesTestConnectionWrite();
    void builtinTunnelOverloadBuildsPlan();
    void importsSshConfigAliases();
    void tunnelEditorBuildsLocalAndDynamicTunnels();
    void tunnelEditorAcceptsBuiltinProfiles();
    void tunnelEditorConfiguresSocksAuth();
    void socksAuthRequiresBuiltinProfile();
    void tunnelManagerDialogAddsTunnel();
    void temporaryProxyDialogValidatesAndReturnsProxy();
    void settingsExposeRuntimeReconnectOptions();
    void builtinAuthMethodsIncludeKeyboardInteractive();
    void credentialPromptServiceUsesVaultAndBlocks();
    void credentialPromptServiceFallsBackToIdentity();
    void profileEditorBackendSwitchKeepsStableGeometry();
    void keyboardInteractivePromptAllowsEmptyResponse();
    void profileEditorResolvesSshConfigPreview();
    void socksPasswordPromptValidatesLength();
    void vaultLabelsTunnelSocksCredentials();
    void profileEditorConfiguresProxy();
    void appearanceStatusBarToggleUpdatesConfig();
#ifdef Q_OS_WIN
    void wslSettingsKeepWindowsDirectory();
#endif
};

void TestProfileEditor::groupComboShowsExistingGroups()
{
    SshProfile profile;
    profile.name = QStringLiteral("db");
    profile.host = QStringLiteral("db.example.com");
    ProfileEditorDialog dialog(profile, {}, {QStringLiteral("生产"), QStringLiteral("测试")});
    auto *combo = dialog.findChild<QComboBox *>(QStringLiteral("groupCombo"));
    QVERIFY(combo);
    QVERIFY(!combo->isEditable());
    QCOMPARE(combo->count(), 3);
    QCOMPARE(combo->itemText(0), QStringLiteral("未分组"));
    QCOMPARE(combo->itemText(1), QStringLiteral("测试"));
    QCOMPARE(combo->itemText(2), QStringLiteral("生产"));
    QVERIFY(dialog.findChild<QPushButton *>(QStringLiteral("newGroupButton")));
}

void TestProfileEditor::newGroupButtonAddsAndSelectsGroup()
{
    SshProfile profile;
    profile.name = QStringLiteral("db");
    profile.host = QStringLiteral("db.example.com");
    ProfileEditorDialog dialog(profile, {}, {QStringLiteral("测试")});
    auto *combo = dialog.findChild<QComboBox *>(QStringLiteral("groupCombo"));
    auto *newGroup = dialog.findChild<QPushButton *>(QStringLiteral("newGroupButton"));
    QVERIFY(combo);
    QVERIFY(newGroup);

    bool handled = false;
    QTimer::singleShot(0, [&handled]() {
        QWidget *modal = QApplication::activeModalWidget();
        if (!modal)
            return;
        auto *edit = modal->findChild<QLineEdit *>();
        if (!edit)
            return;
        edit->setText(QStringLiteral("生产"));
        for (QPushButton *button : modal->findChildren<QPushButton *>()) {
            if (button->text() == QStringLiteral("创建")) {
                handled = true;
                button->click();
                return;
            }
        }
    });
    newGroup->click();

    QVERIFY(handled);
    QCOMPARE(combo->currentText(), QStringLiteral("生产"));
    QCOMPARE(combo->count(), 3);
}

void TestProfileEditor::newGroupValidatesNames()
{
    SshProfile profile;
    profile.name = QStringLiteral("db");
    profile.host = QStringLiteral("db.example.com");
    ProfileEditorDialog dialog(profile, {}, {QStringLiteral("测试")});
    auto *combo = dialog.findChild<QComboBox *>(QStringLiteral("groupCombo"));
    auto *newGroup = dialog.findChild<QPushButton *>(QStringLiteral("newGroupButton"));
    QVERIFY(combo);
    QVERIFY(newGroup);

    bool reservedError = false;
    bool duplicateError = false;
    QTimer::singleShot(0, [&reservedError, &duplicateError]() {
        QWidget *modal = QApplication::activeModalWidget();
        if (!modal)
            return;
        auto *edit = modal->findChild<QLineEdit *>();
        QPushButton *create = nullptr;
        for (QPushButton *button : modal->findChildren<QPushButton *>()) {
            if (button->text() == QStringLiteral("创建")) {
                create = button;
                break;
            }
        }
        if (!edit || !create)
            return;
        const auto hasVisibleError = [modal](const QString &needle) {
            for (QLabel *label : modal->findChildren<QLabel *>()) {
                if (label->isVisible() && label->text().contains(needle))
                    return true;
            }
            return false;
        };
        edit->setText(QStringLiteral("未分组"));
        create->click();
        reservedError = modal->isVisible()
            && hasVisibleError(QStringLiteral("保留名称"));
        edit->setText(QStringLiteral("测试"));
        create->click();
        duplicateError = modal->isVisible()
            && hasVisibleError(QStringLiteral("已存在"));
        modal->close();
    });
    newGroup->click();

    QVERIFY(reservedError);
    QVERIFY(duplicateError);
    QCOMPARE(combo->currentText(), QStringLiteral("未分组"));
    QCOMPARE(combo->count(), 2);
}

void TestProfileEditor::settingsRowsHaveConnectionTestButtons()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    SshProfile profile;
    profile.id = QStringLiteral("host-1");
    profile.name = QStringLiteral("主机");
    profile.host = QStringLiteral("host.example");
    config.profiles.append(profile);
    JumpHost jump;
    jump.id = QStringLiteral("jump-1");
    jump.name = QStringLiteral("跳板机");
    jump.host = QStringLiteral("jump.example");
    config.jumpHosts.append(jump);

    CredentialVault vault(CredentialVault::vaultFilePath(dir.path()));
    SettingsDialog dialog(config, &vault, dir.path(), nullptr, QStringLiteral("hosts"));
    const QList<QPushButton *> buttons =
        dialog.findChildren<QPushButton *>(QStringLiteral("connectionTestButton"));
    QCOMPARE(buttons.size(), 2);
    for (QPushButton *button : buttons) {
        QCOMPARE(button->accessibleName(), QStringLiteral("测试连接"));
        QVERIFY(button->isEnabled());
    }
    QVERIFY(dialog.findChild<QPushButton *>(QStringLiteral("importSshConfigButton")));
}

void TestProfileEditor::quickConnectDialogAcceptsInput()
{
    QuickConnectDialog dialog;
    auto *input = dialog.findChild<QLineEdit *>(QStringLiteral("quickConnectInput"));
    QVERIFY(input);
    QPushButton *connect = nullptr;
    for (QPushButton *button : dialog.findChildren<QPushButton *>()) {
        if (button->text() == QStringLiteral("连接")) {
            connect = button;
            break;
        }
    }
    QVERIFY(connect);

    input->setText(QStringLiteral("ssh -p 2222 deploy@example.com uname -a"));
    connect->click();
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QCOMPARE(dialog.profile().host, QStringLiteral("example.com"));
    QCOMPARE(dialog.profile().user, QStringLiteral("deploy"));
    QCOMPARE(dialog.profile().port, 2222);
    QCOMPARE(dialog.profile().remoteCommand, QStringLiteral("uname -a"));

    QuickConnectDialog invalidDialog;
    auto *invalidInput =
        invalidDialog.findChild<QLineEdit *>(QStringLiteral("quickConnectInput"));
    QVERIFY(invalidInput);
    QPushButton *invalidConnect = nullptr;
    for (QPushButton *button : invalidDialog.findChildren<QPushButton *>()) {
        if (button->text() == QStringLiteral("连接")) {
            invalidConnect = button;
            break;
        }
    }
    QVERIFY(invalidConnect);
    invalidInput->setText(QStringLiteral("ssh -N user@host"));
    invalidConnect->click();
    QVERIFY(invalidDialog.result() != int(QDialog::Accepted));
    auto *error = invalidDialog.findChild<QLabel *>(QStringLiteral("quickConnectError"));
    QVERIFY(error);
    QVERIFY(!error->isHidden());
    QVERIFY(!error->text().isEmpty());
}

void TestProfileEditor::sshConfigImportDialogChecksAliases()
{
    QVector<SshConfigAliasInfo> aliases;
    aliases.append({QStringLiteral("alpha"), QStringLiteral("/tmp/ssh_config")});
    aliases.append({QStringLiteral("beta"), QStringLiteral("/tmp/ssh_config")});
    SshConfigImportDialog dialog(aliases, QStringList{QStringLiteral("/tmp/ssh_config")});
    auto *list = dialog.findChild<QListWidget *>(QStringLiteral("sshConfigAliasList"));
    QVERIFY(list);
    QCOMPARE(list->count(), 2);
    QCOMPARE(dialog.selectedAliases(),
             QStringList({QStringLiteral("alpha"), QStringLiteral("beta")}));

    list->item(0)->setCheckState(Qt::Unchecked);
    QCOMPARE(dialog.selectedAliases(), QStringList({QStringLiteral("beta")}));

    auto *selectAll = dialog.findChild<QCheckBox *>();
    QVERIFY(selectAll);
    selectAll->setChecked(true);
    QCOMPARE(list->item(0)->checkState(), Qt::Checked);
    selectAll->setChecked(false);
    QCOMPARE(list->item(0)->checkState(), Qt::Unchecked);
    QVERIFY(dialog.selectedAliases().isEmpty());
    QPushButton *import = nullptr;
    for (QPushButton *button : dialog.findChildren<QPushButton *>()) {
        if (button->text() == QStringLiteral("导入选中")) {
            import = button;
            break;
        }
    }
    QVERIFY(import);
    QVERIFY(!import->isEnabled());
    selectAll->setChecked(true);
    QVERIFY(import->isEnabled());
    import->click();
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QCOMPARE(dialog.selectedAliases(),
             QStringList({QStringLiteral("alpha"), QStringLiteral("beta")}));
}

void TestProfileEditor::profileSelectorOffersQuickConnect()
{
    ProfileSelectorDialog dialog({});
    dialog.resize(800, 600);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *list = dialog.findChild<QListWidget *>(QStringLiteral("profileSelectorList"));
    QVERIFY(list);
    int quickRow = -1;
    for (int i = 0; i < list->count(); ++i) {
        if (list->item(i)->text() == QStringLiteral("快速连接")) {
            quickRow = i;
            break;
        }
    }
    QVERIFY(quickRow >= 0);
    const QRect itemRect = list->visualItemRect(list->item(quickRow));
    QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, itemRect.center());
    QCOMPARE(static_cast<int>(dialog.choice()),
             static_cast<int>(ProfileSelectorDialog::Choice::QuickConnect));
}

void TestProfileEditor::profileSelectorOffersTunnels()
{
    ProfileSelectorDialog dialog({});
    dialog.resize(800, 600);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *list = dialog.findChild<QListWidget *>(QStringLiteral("profileSelectorList"));
    QVERIFY(list);
    int tunnelRow = -1;
    for (int i = 0; i < list->count(); ++i) {
        if (list->item(i)->text() == QStringLiteral("SSH 隧道")) {
            tunnelRow = i;
            break;
        }
    }
    QVERIFY(tunnelRow >= 0);
    const QRect itemRect = list->visualItemRect(list->item(tunnelRow));
    QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, itemRect.center());
    QCOMPARE(static_cast<int>(dialog.choice()),
             static_cast<int>(ProfileSelectorDialog::Choice::Tunnels));
}

void TestProfileEditor::profileSelectorShowsFolderTreeAndCollapses()
{
    SshProfile p1 = selectorProfile(QStringLiteral("p1"), QStringLiteral("核心节点"),
                                    QStringLiteral("树测试/生产/华北"));
    SshProfile p2 = selectorProfile(QStringLiteral("p2"), QStringLiteral("测试机"),
                                    QStringLiteral("树测试/测试"));
    SshProfile p3 = selectorProfile(QStringLiteral("p3"), QStringLiteral("独立主机"),
                                    QString());
    ProfileSelectorDialog dialog({p1, p2, p3});
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    auto *list = dialog.findChild<QListWidget *>(QStringLiteral("profileSelectorList"));
    auto *search = dialog.findChild<QLineEdit *>(QStringLiteral("profileSelectorSearch"));
    QVERIFY(list && search);

    auto findRow = [list](const QString &text) {
        for (int i = 0; i < list->count(); ++i) {
            if (list->item(i)->text() == text)
                return i;
        }
        return -1;
    };

    // Nested folders and hosts are visible when expanded by default.
    const int rootRow = findRow(QStringLiteral("树测试"));
    QVERIFY(rootRow >= 0);
    QVERIFY(findRow(QStringLiteral("生产")) > rootRow);
    QVERIFY(findRow(QStringLiteral("华北")) > findRow(QStringLiteral("生产")));
    QVERIFY(findRow(QStringLiteral("核心节点")) > findRow(QStringLiteral("华北")));
    QVERIFY(findRow(QStringLiteral("测试机")) >= 0);
    QVERIFY(findRow(QStringLiteral("未分组")) >= 0);
    QVERIFY(findRow(QStringLiteral("独立主机")) >= 0);

    // Collapsing the root folder via Left hides descendants.
    list->setCurrentRow(rootRow);
    QTest::keyClick(search, Qt::Key_Left);
    QVERIFY(findRow(QStringLiteral("树测试")) >= 0);
    QCOMPARE(findRow(QStringLiteral("生产")), -1);
    QCOMPARE(findRow(QStringLiteral("核心节点")), -1);
    QCOMPARE(findRow(QStringLiteral("测试机")), -1);

    // Searching auto-expands matching hosts even inside collapsed folders.
    search->setText(QStringLiteral("核心"));
    QTRY_VERIFY(findRow(QStringLiteral("核心节点")) >= 0);
    QCOMPARE(findRow(QStringLiteral("测试机")), -1);

    // Clearing search restores the collapsed folder state.
    search->clear();
    QTRY_COMPARE(findRow(QStringLiteral("核心节点")), -1);

    // Expanding again with Right restores descendants.
    list->setCurrentRow(findRow(QStringLiteral("树测试")));
    QTest::keyClick(search, Qt::Key_Right);
    QVERIFY(findRow(QStringLiteral("生产")) >= 0);
    QVERIFY(findRow(QStringLiteral("核心节点")) >= 0);
}

void TestProfileEditor::profileSelectorShowsRecentConnections()
{
    const SshProfile one = selectorProfile(QStringLiteral("p1"), QStringLiteral("One"),
                                           QStringLiteral("Home"));
    const SshProfile two = selectorProfile(QStringLiteral("p2"), QStringLiteral("Two"),
                                           QStringLiteral("Home"));
    const SshProfile three = selectorProfile(QStringLiteral("p3"), QStringLiteral("Three"),
                                             QStringLiteral("Home"));
    ProfileSelectorDialog dialog({one, two, three},
                                 {QStringLiteral("p3"), QStringLiteral("p1")});
    dialog.resize(800, 600);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));

    auto *list = dialog.findChild<QListWidget *>(QStringLiteral("profileSelectorList"));
    QVERIFY(list);
    QVERIFY(list->count() >= 9);
    QCOMPARE(list->item(0)->text(), QStringLiteral("最近连接"));
    QCOMPARE(list->item(1)->text(), QStringLiteral("Three"));
    QCOMPARE(list->item(2)->text(), QStringLiteral("One"));
    QCOMPARE(list->item(3)->text(), QStringLiteral("清除最近连接"));
    QCOMPARE(list->item(4)->text(), QStringLiteral("主机目录"));
    QCOMPARE(list->item(5)->text(), QStringLiteral("Home"));
    QCOMPARE(list->item(6)->text(), QStringLiteral("One"));
    QCOMPARE(list->item(7)->text(), QStringLiteral("Two"));
    QCOMPARE(list->item(8)->text(), QStringLiteral("Three"));
    QCOMPARE(list->currentRow(), 1);

    const QRect itemRect = list->visualItemRect(list->item(1));
    QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, itemRect.center());
    QCOMPARE(static_cast<int>(dialog.choice()),
             static_cast<int>(ProfileSelectorDialog::Choice::Profile));
    QCOMPARE(dialog.profileId(), QStringLiteral("p3"));
}

void TestProfileEditor::profileSelectorClearsRecentConnections()
{
    ProfileSelectorDialog dialog(
        {selectorProfile(QStringLiteral("p1"), QStringLiteral("One"),
                         QStringLiteral("Home"))},
        {QStringLiteral("p1")});
    dialog.resize(800, 600);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));

    auto *list = dialog.findChild<QListWidget *>(QStringLiteral("profileSelectorList"));
    QVERIFY(list);
    int clearRow = -1;
    for (int i = 0; i < list->count(); ++i) {
        if (list->item(i)->text() == QStringLiteral("清除最近连接")) {
            clearRow = i;
            break;
        }
    }
    QVERIFY(clearRow >= 0);
    const QRect itemRect = list->visualItemRect(list->item(clearRow));
    QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, itemRect.center());
    QCOMPARE(static_cast<int>(dialog.choice()),
             static_cast<int>(ProfileSelectorDialog::Choice::ClearRecent));
}

void TestProfileEditor::profileSelectorPanelSettlesCentered()
{
    ProfileSelectorDialog dialog({});
    dialog.resize(800, 600);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));

    auto *panel = dialog.findChild<QWidget *>(QStringLiteral("profileSelectorPanel"));
    QVERIFY(panel);
    const QPoint target((dialog.width() - panel->width()) / 2,
                        (dialog.height() - panel->height()) / 2);
    QTRY_COMPARE_WITH_TIMEOUT(panel->pos(), target, 2000);
}

void TestProfileEditor::profileSelectorUsesAnchorGeometry()
{
    QWidget anchor;
    anchor.setGeometry(60, 40, 500, 300);
    anchor.show();
    QVERIFY(QTest::qWaitForWindowExposed(&anchor));

    ProfileSelectorDialog dialog({});
    dialog.setAnchorWidget(&anchor);
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));

    auto *panel = dialog.findChild<QWidget *>(QStringLiteral("profileSelectorPanel"));
    QVERIFY(panel);
    QCOMPARE(dialog.width(), anchor.width());
    QCOMPARE(dialog.height(), anchor.height());
    QCOMPARE(panel->width(), anchor.width() - 60);
    anchor.close();
}

void TestProfileEditor::deleteProfileWarnsAndRemovesTunnels()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    SshProfile profile;
    profile.id = QStringLiteral("prod");
    profile.name = QStringLiteral("生产");
    profile.host = QStringLiteral("prod.example.com");
    config.profiles.append(profile);
    SshTunnel tunnel;
    tunnel.id = QStringLiteral("tunnel-1");
    tunnel.name = QStringLiteral("数据库");
    tunnel.profileId = profile.id;
    tunnel.type = TunnelType::Local;
    tunnel.listenAddress = QStringLiteral("127.0.0.1");
    tunnel.listenPort = 15432;
    tunnel.targetHost = QStringLiteral("db.internal");
    tunnel.targetPort = 5432;
    config.tunnels.append(tunnel);

    CredentialVault vault(CredentialVault::vaultFilePath(dir.path()));
    SettingsDialog dialog(config, &vault, dir.path(), nullptr,
                          QStringLiteral("hosts"));
    QAbstractButton *remove = nullptr;
    for (QAbstractButton *button : dialog.findChildren<QAbstractButton *>()) {
        if (button->accessibleName() == QStringLiteral("删除")) {
            remove = button;
            break;
        }
    }
    QVERIFY(remove);
    QString confirmationText;
    QTimer::singleShot(0, [&confirmationText]() {
        QWidget *modal = QApplication::activeModalWidget();
        if (!modal)
            return;
        for (QLabel *label : modal->findChildren<QLabel *>())
            confirmationText += label->text();
        for (QPushButton *button : modal->findChildren<QPushButton *>()) {
            if (button->text() == QStringLiteral("删除")) {
                button->click();
                return;
            }
        }
        modal->close();
    });
    remove->click();
    QVERIFY2(confirmationText.contains(QStringLiteral("1 条 SSH 隧道")),
             qPrintable(confirmationText));
    QVERIFY(dialog.data().profiles.isEmpty());
    QVERIFY(dialog.data().tunnels.isEmpty());
}

void TestProfileEditor::settingsCancelRollsBackVaultChanges()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = QStringLiteral("/bin/sh");
    CredentialVault vault(CredentialVault::vaultFilePath(dir.path()));
    QString error;
    QVERIFY2(vault.create(QStringLiteral("master-pass-123"), &error), qPrintable(error));
    QVERIFY2(vault.setSecret(QStringLiteral("profile:p1:password"),
                             QStringLiteral("saved-secret"), &error),
             qPrintable(error));

    SettingsDialog dialog(config, &vault, dir.path(), nullptr,
                          QStringLiteral("vault"));
    QAbstractButton *remove = nullptr;
    for (QAbstractButton *button : dialog.findChildren<QAbstractButton *>()) {
        if (button->accessibleName() == QStringLiteral("删除凭据")) {
            remove = button;
            break;
        }
    }
    QVERIFY(remove);
    QTimer::singleShot(0, []() {
        QWidget *modal = QApplication::activeModalWidget();
        if (!modal)
            return;
        for (QPushButton *button : modal->findChildren<QPushButton *>()) {
            if (button->text() == QStringLiteral("删除")) {
                button->click();
                return;
            }
        }
        modal->close();
    });
    remove->click();
    QVERIFY(!vault.contains(QStringLiteral("profile:p1:password")));

    dialog.reject();
    QVERIFY(!vault.isUnlocked());
    QVERIFY2(vault.unlock(QStringLiteral("master-pass-123"), &error), qPrintable(error));
    QCOMPARE(vault.secret(QStringLiteral("profile:p1:password")),
             QStringLiteral("saved-secret"));
}

void TestProfileEditor::settingsCancelKeepsConcurrentVaultWrite()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = QStringLiteral("/bin/sh");
    const QString path = CredentialVault::vaultFilePath(dir.path());
    CredentialVault vault(path);
    QString error;
    QVERIFY2(vault.create(QStringLiteral("master-pass-123"), &error), qPrintable(error));
    QVERIFY2(vault.setSecret(QStringLiteral("profile:p1:password"),
                             QStringLiteral("p1"), &error),
             qPrintable(error));

    SettingsDialog dialog(config, &vault, dir.path(), nullptr,
                          QStringLiteral("vault"));
    QAbstractButton *remove = nullptr;
    for (QAbstractButton *button : dialog.findChildren<QAbstractButton *>()) {
        if (button->accessibleName() == QStringLiteral("删除凭据")) {
            remove = button;
            break;
        }
    }
    QVERIFY(remove);
    QTimer::singleShot(0, []() {
        QWidget *modal = QApplication::activeModalWidget();
        if (!modal)
            return;
        for (QPushButton *button : modal->findChildren<QPushButton *>()) {
            if (button->text() == QStringLiteral("删除")) {
                button->click();
                return;
            }
        }
        modal->close();
    });
    remove->click();
    QVERIFY(!vault.contains(QStringLiteral("profile:p1:password")));

    CredentialVault external(path);
    QVERIFY2(external.unlock(QStringLiteral("master-pass-123"), &error), qPrintable(error));
    QVERIFY2(external.setSecret(QStringLiteral("profile:p2:password"),
                                QStringLiteral("p2"), &error),
             qPrintable(error));
    external.lock();

    QString rollbackWarning;
    QTimer::singleShot(0, [&rollbackWarning]() {
        QWidget *modal = QApplication::activeModalWidget();
        if (!modal)
            return;
        for (QLabel *label : modal->findChildren<QLabel *>())
            rollbackWarning += label->text();
        modal->close();
    });
    dialog.reject();
    QVERIFY2(rollbackWarning.contains(QStringLiteral("被其他连接或进程修改")),
             qPrintable(rollbackWarning));
    QVERIFY(!vault.isUnlocked());
    QVERIFY2(vault.unlock(QStringLiteral("master-pass-123"), &error), qPrintable(error));
    QVERIFY(!vault.contains(QStringLiteral("profile:p1:password")));
    QVERIFY(vault.contains(QStringLiteral("profile:p2:password")));
    QCOMPARE(vault.secret(QStringLiteral("profile:p2:password")), QStringLiteral("p2"));
}

void TestProfileEditor::settingsCancelPreservesTestConnectionWrite()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    const QString path = CredentialVault::vaultFilePath(dir.path());
    CredentialVault vault(path);
    QString error;
    QVERIFY2(vault.create(QStringLiteral("master-pass-123"), &error), qPrintable(error));
    QVERIFY2(vault.setSecret(QStringLiteral("profile:p1:password"),
                             QStringLiteral("p1"), &error),
             qPrintable(error));

    SettingsDialog dialog(config, &vault, dir.path(), nullptr,
                          QStringLiteral("vault"));
    // Simulate the test-connection prompt handler saving a new secret through
    // the shared vault while the settings dialog is open.
    QVERIFY2(vault.setSecret(QStringLiteral("profile:p2:password"),
                             QStringLiteral("p2"), &error),
             qPrintable(error));
    dialog.reject();
    QVERIFY(vault.contains(QStringLiteral("profile:p1:password")));
    QVERIFY(vault.contains(QStringLiteral("profile:p2:password")));
    QCOMPARE(vault.secret(QStringLiteral("profile:p2:password")), QStringLiteral("p2"));

    SettingsDialog refusingDialog(config, &vault, dir.path(), nullptr,
                                  QStringLiteral("vault"));
    QVERIFY2(vault.setSecret(QStringLiteral("profile:p3:password"),
                             QStringLiteral("p3"), &error),
             qPrintable(error));
    QAbstractButton *remove = nullptr;
    for (QAbstractButton *button : refusingDialog.findChildren<QAbstractButton *>()) {
        if (button->accessibleName() == QStringLiteral("删除凭据")) {
            remove = button;
            break;
        }
    }
    QVERIFY(remove);
    QString baselineWarning;
    QTimer::singleShot(0, [&baselineWarning]() {
        QWidget *modal = QApplication::activeModalWidget();
        if (!modal)
            return;
        for (QLabel *label : modal->findChildren<QLabel *>())
            baselineWarning += label->text();
        modal->close();
    });
    remove->click();
    QVERIFY2(baselineWarning.contains(QStringLiteral("被其他连接或进程修改")),
             qPrintable(baselineWarning));
    QVERIFY(vault.contains(QStringLiteral("profile:p1:password")));
    QVERIFY(vault.contains(QStringLiteral("profile:p2:password")));
    QVERIFY(vault.contains(QStringLiteral("profile:p3:password")));
    refusingDialog.reject();
}

void TestProfileEditor::builtinTunnelOverloadBuildsPlan()
{
    SshProfile profile;
    profile.id = QStringLiteral("builtin-tunnel");
    profile.name = QStringLiteral("内置主机");
    profile.host = QStringLiteral("127.0.0.1");
    profile.user = QStringLiteral("nobody");
    profile.port = 1;
    profile.backend = SshBackend::Builtin;
    profile.authMethod = SshAuthMethod::Auto;
    SshSettings settings;
    settings.connectTimeout = 3;
    SshTunnel tunnel;
    tunnel.id = QStringLiteral("builtin-dynamic");
    tunnel.name = QStringLiteral("内置隧道");
    tunnel.profileId = profile.id;
    tunnel.type = TunnelType::Dynamic;
    tunnel.listenAddress = QStringLiteral("127.0.0.1");
    tunnel.listenPort = 65534;

    SshTunnelManager manager;
    QString error;
    QVERIFY2(manager.startTunnel(tunnel, profile, {}, settings, &error),
             qPrintable(error));
    manager.stopAll();
}

void TestProfileEditor::importsSshConfigAliases()
{
    QTemporaryDir home;
    QVERIFY(home.isValid());
    QVERIFY(QDir(home.path()).mkpath(QStringLiteral(".ssh")));
    {
        QFile file(home.filePath(QStringLiteral(".ssh/config")));
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("Host alpha\n    HostName alpha.example.com\n"
                   "Host beta\n    HostName beta.example.com\n");
    }
    QTemporaryDir configDir;
    QVERIFY(configDir.isValid());
#ifdef Q_OS_WIN
    const char *homeKey = "USERPROFILE";
#else
    const char *homeKey = "HOME";
#endif
    const bool hadHome = qEnvironmentVariableIsSet(homeKey);
    const QByteArray previousHome = qgetenv(homeKey);
    qputenv(homeKey, QFile::encodeName(home.path()));
    const auto restoreHome = qScopeGuard([&]() {
        if (hadHome)
            qputenv(homeKey, previousHome);
        else
            qunsetenv(homeKey);
    });

    AppConfigData config;
    SshProfile existing;
    existing.id = QStringLiteral("existing-alpha");
    existing.name = QStringLiteral("alpha");
    existing.host = QStringLiteral("alpha");
    config.profiles.append(existing);

    CredentialVault vault(CredentialVault::vaultFilePath(configDir.path()));
    SettingsDialog dialog(config, &vault, configDir.path(), nullptr,
                          QStringLiteral("hosts"));
    auto *import = dialog.findChild<QPushButton *>(
        QStringLiteral("importSshConfigButton"));
    QVERIFY(import);
    QTimer::singleShot(0, []() {
        auto *modal = qobject_cast<SshConfigImportDialog *>(
            QApplication::activeModalWidget());
        if (!modal)
            return;
        for (QPushButton *button : modal->findChildren<QPushButton *>()) {
            if (button->text() == QStringLiteral("导入选中")) {
                button->click();
                return;
            }
        }
        modal->close();
    });
    QTimer::singleShot(3000, []() {
        if (QWidget *modal = QApplication::activeModalWidget())
            modal->close();
    });
    import->click();

    QCOMPARE(dialog.data().profiles.size(), 2);
    const SshProfile &imported = dialog.data().profiles.at(1);
    QCOMPARE(imported.name, QStringLiteral("beta"));
    QCOMPARE(imported.host, QStringLiteral("beta"));
    QCOMPARE(imported.group, QStringLiteral("SSH 配置"));
    QCOMPARE(imported.backend, SshBackend::OpenSsh);
}

void TestProfileEditor::tunnelEditorBuildsLocalAndDynamicTunnels()
{
    SshProfile profile;
    profile.id = QStringLiteral("prod");
    profile.name = QStringLiteral("生产");
    profile.host = QStringLiteral("prod.example.com");
    profile.backend = SshBackend::OpenSsh;
    QVector<SshProfile> profiles = {profile};

    SshTunnel fresh;
    fresh.profileId = profile.id;
    TunnelEditorDialog dialog(fresh, profiles);
    auto *name = dialog.findChild<QLineEdit *>(QStringLiteral("tunnelNameEdit"));
    auto *type = dialog.findChild<QComboBox *>(QStringLiteral("tunnelTypeCombo"));
    auto *listenAddress =
        dialog.findChild<QLineEdit *>(QStringLiteral("tunnelListenAddressEdit"));
    auto *listenPort =
        dialog.findChild<QSpinBox *>(QStringLiteral("tunnelListenPortSpin"));
    auto *targetHost = dialog.findChild<QLineEdit *>(QStringLiteral("tunnelTargetHostEdit"));
    auto *targetPort = dialog.findChild<QSpinBox *>(QStringLiteral("tunnelTargetPortSpin"));
    auto *autoStart =
        dialog.findChild<QCheckBox *>(QStringLiteral("tunnelAutoStartCheck"));
    QVERIFY(name && type && listenAddress && listenPort && targetHost && targetPort
            && autoStart);
    name->setText(QStringLiteral("PostgreSQL"));
    type->setCurrentIndex(type->findData(QStringLiteral("remote")));
    listenAddress->setText(QStringLiteral("127.0.0.1"));
    listenPort->setValue(15432);
    targetHost->setText(QStringLiteral("db.internal"));
    targetPort->setValue(5432);
    autoStart->setChecked(true);
    QPushButton *save = nullptr;
    for (QPushButton *button : dialog.findChildren<QPushButton *>()) {
        if (button->text() == QStringLiteral("保存")) {
            save = button;
            break;
        }
    }
    QVERIFY(save);
    save->click();
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QCOMPARE(dialog.tunnel().name, QStringLiteral("PostgreSQL"));
    QCOMPARE(dialog.tunnel().profileId, profile.id);
    QCOMPARE(dialog.tunnel().type, TunnelType::Remote);
    QCOMPARE(dialog.tunnel().listenAddress, QStringLiteral("127.0.0.1"));
    QCOMPARE(dialog.tunnel().listenPort, 15432);
    QCOMPARE(dialog.tunnel().targetHost, QStringLiteral("db.internal"));
    QCOMPARE(dialog.tunnel().targetPort, 5432);
    QVERIFY(dialog.tunnel().autoStart);

    TunnelEditorDialog dynamicDialog(fresh, profiles);
    auto *dynamicType =
        dynamicDialog.findChild<QComboBox *>(QStringLiteral("tunnelTypeCombo"));
    auto *dynamicTargetHost =
        dynamicDialog.findChild<QLineEdit *>(QStringLiteral("tunnelTargetHostEdit"));
    auto *dynamicTargetPort =
        dynamicDialog.findChild<QSpinBox *>(QStringLiteral("tunnelTargetPortSpin"));
    QVERIFY(dynamicType && dynamicTargetHost && dynamicTargetPort);
    dynamicType->setCurrentIndex(dynamicType->findData(QStringLiteral("dynamic")));
    QVERIFY(dynamicTargetHost->isHidden());
    QVERIFY(dynamicTargetPort->isHidden());
    QPushButton *dynamicSave = nullptr;
    for (QPushButton *button : dynamicDialog.findChildren<QPushButton *>()) {
        if (button->text() == QStringLiteral("保存")) {
            dynamicSave = button;
            break;
        }
    }
    QVERIFY(dynamicSave);
    dynamicSave->click();
    QCOMPARE(dynamicDialog.result(), int(QDialog::Accepted));
    QCOMPARE(dynamicDialog.tunnel().type, TunnelType::Dynamic);
    QVERIFY(dynamicDialog.tunnel().targetHost.isEmpty());
    QCOMPARE(dynamicDialog.tunnel().targetPort, 0);
    QVERIFY(!dynamicDialog.tunnel().autoStart);
    QVERIFY(dynamicDialog.tunnel().name.startsWith(QStringLiteral("SOCKS ")));
}

void TestProfileEditor::tunnelEditorAcceptsBuiltinProfiles()
{
    SshProfile openssh;
    openssh.id = QStringLiteral("ssh-host");
    openssh.name = QStringLiteral("OpenSSH 主机");
    openssh.host = QStringLiteral("ssh.example.com");
    openssh.backend = SshBackend::OpenSsh;
    SshProfile builtin = openssh;
    builtin.id = QStringLiteral("builtin-host");
    builtin.name = QStringLiteral("内置主机");
    builtin.host = QStringLiteral("builtin.example.com");
    builtin.backend = SshBackend::Builtin;

    SshTunnel fresh;
    fresh.profileId = builtin.id;
    TunnelEditorDialog dialog(fresh, {openssh, builtin});
    auto *profiles =
        dialog.findChild<QComboBox *>(QStringLiteral("tunnelProfileCombo"));
    QVERIFY(profiles);
    const int builtinIndex = profiles->findData(builtin.id);
    QVERIFY(builtinIndex >= 0);
    QCOMPARE(profiles->currentData().toString(), builtin.id);
    QVERIFY(profiles->itemText(builtinIndex).contains(QStringLiteral("内置 SSH")));

    QPushButton *save = nullptr;
    for (QPushButton *button : dialog.findChildren<QPushButton *>()) {
        if (button->text() == QStringLiteral("保存")) {
            save = button;
            break;
        }
    }
    QVERIFY(save);
    save->click();
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QCOMPARE(dialog.tunnel().profileId, builtin.id);
}

void TestProfileEditor::tunnelEditorConfiguresSocksAuth()
{
    SshProfile openssh;
    openssh.id = QStringLiteral("ssh-host");
    openssh.name = QStringLiteral("OpenSSH 主机");
    openssh.host = QStringLiteral("ssh.example.com");
    openssh.backend = SshBackend::OpenSsh;
    SshProfile builtin = openssh;
    builtin.id = QStringLiteral("builtin-host");
    builtin.name = QStringLiteral("内置主机");
    builtin.host = QStringLiteral("builtin.example.com");
    builtin.backend = SshBackend::Builtin;

    SshTunnel fresh;
    fresh.profileId = builtin.id;
    fresh.type = TunnelType::Dynamic;
    fresh.listenPort = 1080;
    TunnelEditorDialog dialog(fresh, {openssh, builtin});
    auto *type = dialog.findChild<QComboBox *>(QStringLiteral("tunnelTypeCombo"));
    auto *auth = dialog.findChild<QCheckBox *>(QStringLiteral("tunnelSocksAuthCheck"));
    auto *username =
        dialog.findChild<QLineEdit *>(QStringLiteral("tunnelSocksUsernameEdit"));
    QVERIFY(type && auth && username);
    QVERIFY(!auth->isHidden());
    QVERIFY(username->isHidden());

    type->setCurrentIndex(type->findData(QStringLiteral("local")));
    QVERIFY(auth->isHidden());
    type->setCurrentIndex(type->findData(QStringLiteral("dynamic")));
    QVERIFY(!auth->isHidden());
    auth->setChecked(true);
    QVERIFY(!username->isHidden());
    username->setText(QStringLiteral("proxy-user"));

    QPushButton *save = nullptr;
    for (QPushButton *button : dialog.findChildren<QPushButton *>()) {
        if (button->text() == QStringLiteral("保存")) {
            save = button;
            break;
        }
    }
    QVERIFY(save);
    save->click();
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QCOMPARE(dialog.tunnel().socksUsername, QStringLiteral("proxy-user"));

    TunnelEditorDialog reloaded(dialog.tunnel(), {openssh, builtin});
    auto *reloadedAuth =
        reloaded.findChild<QCheckBox *>(QStringLiteral("tunnelSocksAuthCheck"));
    auto *reloadedUsername =
        reloaded.findChild<QLineEdit *>(QStringLiteral("tunnelSocksUsernameEdit"));
    QVERIFY(reloadedAuth && reloadedUsername);
    QVERIFY(reloadedAuth->isChecked());
    QVERIFY(!reloadedUsername->isHidden());
    QCOMPARE(reloadedUsername->text(), QStringLiteral("proxy-user"));

    SshTunnel opensshTunnel = fresh;
    opensshTunnel.profileId = openssh.id;
    TunnelEditorDialog invalidDialog(opensshTunnel, {openssh, builtin});
    auto *invalidType =
        invalidDialog.findChild<QComboBox *>(QStringLiteral("tunnelTypeCombo"));
    auto *invalidAuth =
        invalidDialog.findChild<QCheckBox *>(QStringLiteral("tunnelSocksAuthCheck"));
    auto *invalidUsername =
        invalidDialog.findChild<QLineEdit *>(QStringLiteral("tunnelSocksUsernameEdit"));
    auto *invalidError =
        invalidDialog.findChild<QLabel *>(QStringLiteral("tunnelEditorError"));
    QVERIFY(invalidType && invalidAuth && invalidUsername && invalidError);
    invalidAuth->setChecked(true);
    invalidUsername->setText(QStringLiteral("proxy-user"));
    QPushButton *invalidSave = nullptr;
    for (QPushButton *button : invalidDialog.findChildren<QPushButton *>()) {
        if (button->text() == QStringLiteral("保存")) {
            invalidSave = button;
            break;
        }
    }
    QVERIFY(invalidSave);
    invalidSave->click();
    QVERIFY(invalidDialog.result() != int(QDialog::Accepted));
    QVERIFY(invalidError->text().contains(QStringLiteral("仅支持内置 SSH")));
}

void TestProfileEditor::socksAuthRequiresBuiltinProfile()
{
    SshProfile profile;
    profile.id = QStringLiteral("ssh-host");
    profile.name = QStringLiteral("OpenSSH 主机");
    profile.host = QStringLiteral("ssh.example.com");
    profile.backend = SshBackend::OpenSsh;
    SshSettings settings;
    SshTunnel tunnel;
    tunnel.id = QStringLiteral("dynamic-auth");
    tunnel.name = QStringLiteral("SOCKS 认证");
    tunnel.profileId = profile.id;
    tunnel.type = TunnelType::Dynamic;
    tunnel.listenAddress = QStringLiteral("127.0.0.1");
    tunnel.listenPort = 1080;
    tunnel.socksUsername = QStringLiteral("proxy-user");

    SshTunnelManager manager;
    QString error;
    QVERIFY(!manager.startTunnel(tunnel, profile, {}, settings, &error));
    QVERIFY2(error.contains(QStringLiteral("SOCKS5")), qPrintable(error));
    QCOMPARE(manager.state(tunnel.id), SshTunnelManager::State::Failed);
}

void TestProfileEditor::tunnelManagerDialogAddsTunnel()
{
    AppConfigData data;
    SshProfile profile;
    profile.id = QStringLiteral("prod");
    profile.name = QStringLiteral("生产");
    profile.host = QStringLiteral("prod.example.com");
    profile.backend = SshBackend::OpenSsh;
    data.profiles.append(profile);

    QTemporaryDir configDir;
    QVERIFY(configDir.isValid());
    ConfigRepository repository(configDir.path(), data);

    SshTunnelManager manager;
    int saves = 0;
    TunnelManagerDialog managerDialog(
        &repository, &manager, [&saves]() { ++saves; });
    auto *add = managerDialog.findChild<QPushButton *>(QStringLiteral("addTunnelButton"));
    QVERIFY(add);
    QTimer::singleShot(0, []() {
        auto *editor = qobject_cast<TunnelEditorDialog *>(
            QApplication::activeModalWidget());
        if (!editor) {
            if (QWidget *modal = QApplication::activeModalWidget())
                modal->close();
            return;
        }
        auto *name = editor->findChild<QLineEdit *>(QStringLiteral("tunnelNameEdit"));
        auto *listenPort =
            editor->findChild<QSpinBox *>(QStringLiteral("tunnelListenPortSpin"));
        auto *targetHost =
            editor->findChild<QLineEdit *>(QStringLiteral("tunnelTargetHostEdit"));
        auto *targetPort =
            editor->findChild<QSpinBox *>(QStringLiteral("tunnelTargetPortSpin"));
        if (name)
            name->setText(QStringLiteral("数据库"));
        if (listenPort)
            listenPort->setValue(15432);
        if (targetHost)
            targetHost->setText(QStringLiteral("db.internal"));
        if (targetPort)
            targetPort->setValue(5432);
        for (QPushButton *button : editor->findChildren<QPushButton *>()) {
            if (button->text() == QStringLiteral("保存")) {
                button->click();
                return;
            }
        }
        editor->close();
    });
    QTimer::singleShot(3000, &managerDialog, [&managerDialog]() {
        if (QWidget *modal = QApplication::activeModalWidget())
            modal->close();
        managerDialog.close();
    });
    add->click();

    QCOMPARE(repository.data().tunnels.size(), 1);
    QCOMPARE(saves, 1);
    const SshTunnel &tunnel = repository.data().tunnels.first();
    QCOMPARE(tunnel.name, QStringLiteral("数据库"));
    QCOMPARE(tunnel.profileId, profile.id);
    QCOMPARE(tunnel.type, TunnelType::Local);
    QCOMPARE(tunnel.listenPort, 15432);
    QCOMPARE(tunnel.targetHost, QStringLiteral("db.internal"));
    QCOMPARE(tunnel.targetPort, 5432);
    QVERIFY(managerDialog.findChild<QPushButton *>(
        QStringLiteral("tunnelToggleButton")));
}

void TestProfileEditor::temporaryProxyDialogValidatesAndReturnsProxy()
{
    ProxyConfig initial;
    initial.type = ProxyType::Socks5;
    initial.host = QStringLiteral("127.0.0.1");
    initial.port = 1080;
    initial.authEnabled = true;
    initial.username = QStringLiteral("alice");

    TemporaryProxyDialog dialog(false, initial);
    auto *typeCombo = dialog.findChild<QComboBox *>(
        QStringLiteral("temporaryProxyTypeCombo"));
    auto *hostEdit = dialog.findChild<QLineEdit *>(
        QStringLiteral("temporaryProxyHostEdit"));
    auto *portSpin = dialog.findChild<QSpinBox *>(
        QStringLiteral("temporaryProxyPortSpin"));
    auto *authCheck = dialog.findChild<QCheckBox *>(
        QStringLiteral("temporaryProxyAuthCheck"));
    auto *userEdit = dialog.findChild<QLineEdit *>(
        QStringLiteral("temporaryProxyUsernameEdit"));
    auto *accept = dialog.findChild<QPushButton *>(
        QStringLiteral("temporaryProxyAcceptButton"));
    auto *error = dialog.findChild<QLabel *>(QStringLiteral("temporaryProxyError"));
    QVERIFY(typeCombo && hostEdit && portSpin && authCheck && userEdit
            && accept && error);
    QVERIFY(authCheck->isChecked());
    QVERIFY(!userEdit->isHidden());

    typeCombo->setCurrentIndex(typeCombo->findData(QStringLiteral("http")));
    QCOMPARE(portSpin->value(), 8080);
    userEdit->setText(QStringLiteral("bad:name"));
    accept->click();
    QVERIFY(dialog.result() != int(QDialog::Accepted));
    QVERIFY(!error->isHidden());
    QVERIFY(!error->text().isEmpty());

    userEdit->setText(QStringLiteral("alice"));
    accept->click();
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QCOMPARE(dialog.proxy().type, ProxyType::Http);
    QCOMPARE(dialog.proxy().host, QStringLiteral("127.0.0.1"));
    QCOMPARE(dialog.proxy().port, 8080);
    QVERIFY(dialog.proxy().authEnabled);
    QCOMPARE(dialog.proxy().username, QStringLiteral("alice"));

    TemporaryProxyDialog localDialog(true, initial);
    auto *localAuth = localDialog.findChild<QCheckBox *>(
        QStringLiteral("temporaryProxyAuthCheck"));
    auto *localAccept = localDialog.findChild<QPushButton *>(
        QStringLiteral("temporaryProxyAcceptButton"));
    QVERIFY(localAuth && localAccept);
    QVERIFY(localAuth->isHidden());
    localAccept->click();
    QCOMPARE(localDialog.result(), int(QDialog::Accepted));
    QCOMPARE(localDialog.proxy().type, ProxyType::Socks5);
    QVERIFY(!localDialog.proxy().authEnabled);
    QVERIFY(localDialog.proxy().username.isEmpty());
}

void TestProfileEditor::settingsExposeRuntimeReconnectOptions()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.session.autoReconnectOnDisconnect = true;
    config.session.reconnectAttempts = 4;
    config.session.reconnectInterval = 9;
    CredentialVault vault(CredentialVault::vaultFilePath(dir.path()));
    SettingsDialog dialog(config, &vault, dir.path(), nullptr,
                          QStringLiteral("terminal"));
    auto *enabled = dialog.findChild<QCheckBox *>(
        QStringLiteral("autoReconnectOnDisconnectCheck"));
    auto *attempts =
        dialog.findChild<QSpinBox *>(QStringLiteral("reconnectAttemptsSpin"));
    auto *interval =
        dialog.findChild<QSpinBox *>(QStringLiteral("reconnectIntervalSpin"));
    QVERIFY(enabled && attempts && interval);
    QVERIFY(enabled->isChecked());
    QVERIFY(attempts->isEnabled());
    QVERIFY(interval->isEnabled());
    QCOMPARE(attempts->value(), 4);
    QCOMPARE(interval->value(), 9);

    enabled->setChecked(false);
    QVERIFY(!attempts->isEnabled());
    QVERIFY(!interval->isEnabled());
    QCOMPARE(dialog.data().session.autoReconnectOnDisconnect, false);
    attempts->setValue(6);
    interval->setValue(12);
    QCOMPARE(dialog.data().session.reconnectAttempts, 6);
    QCOMPARE(dialog.data().session.reconnectInterval, 12);
}

void TestProfileEditor::builtinAuthMethodsIncludeKeyboardInteractive()
{
    SshProfile profile;
    profile.name = QStringLiteral("生产");
    profile.host = QStringLiteral("prod.example.com");
    profile.user = QStringLiteral("root");
    profile.backend = SshBackend::Builtin;
    ProfileEditorDialog profileDialog(profile, {}, {});
    auto *profileAuth =
        profileDialog.findChild<QComboBox *>(QStringLiteral("authCombo"));
    QVERIFY(profileAuth);
    QVERIFY(profileAuth->findData(QStringLiteral("keyboard-interactive")) >= 0);
    profileAuth->setCurrentIndex(
        profileAuth->findData(QStringLiteral("keyboard-interactive")));
    QPushButton *profileSave = nullptr;
    for (QPushButton *button : profileDialog.findChildren<QPushButton *>()) {
        if (button->text() == QStringLiteral("保存")) {
            profileSave = button;
            break;
        }
    }
    QVERIFY(profileSave);
    profileSave->click();
    QCOMPARE(profileDialog.result(), int(QDialog::Accepted));
    QCOMPARE(profileDialog.profile().authMethod,
             SshAuthMethod::KeyboardInteractive);

    JumpHost jump;
    jump.name = QStringLiteral("堡垒机");
    jump.host = QStringLiteral("jump.example.com");
    JumpHostEditorDialog jumpDialog(jump);
    auto *jumpAuth = jumpDialog.findChild<QComboBox *>(QStringLiteral("authCombo"));
    QVERIFY(jumpAuth);
    QVERIFY(jumpAuth->findData(QStringLiteral("keyboard-interactive")) >= 0);
    jumpAuth->setCurrentIndex(jumpAuth->findData(QStringLiteral("keyboard-interactive")));
    QPushButton *jumpSave = nullptr;
    for (QPushButton *button : jumpDialog.findChildren<QPushButton *>()) {
        if (button->text() == QStringLiteral("保存")) {
            jumpSave = button;
            break;
        }
    }
    QVERIFY(jumpSave);
    jumpSave->click();
    QCOMPARE(jumpDialog.result(), int(QDialog::Accepted));
    QCOMPARE(jumpDialog.jumpHost().authMethod,
             SshAuthMethod::KeyboardInteractive);
}

void TestProfileEditor::credentialPromptServiceUsesVaultAndBlocks()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    CredentialVault vault(CredentialVault::vaultFilePath(dir.path()));
    QString error;
    QVERIFY2(vault.create(QStringLiteral("master-pass-123"), &error), qPrintable(error));
    QVERIFY2(vault.setSecret(QStringLiteral("profile:prod:password"),
                             QStringLiteral("vault-secret"), &error),
             qPrintable(error));

    CredentialPromptService service(vault, nullptr);
    SshPromptRequest request;
    request.type = SshPromptRequest::Type::Password;
    request.vaultKey = QStringLiteral("profile:prod:password");
    request.host = QStringLiteral("prod.example.com");
    request.user = QStringLiteral("alice");

    SshPromptResponse response = service.handleSync(request);
    QVERIFY(response.accepted);
    QCOMPARE(response.secret, QStringLiteral("vault-secret"));

    service.setBlocked(true);
    QVERIFY(service.isBlocked());
    response = service.handleSync(request);
    QVERIFY(!response.accepted);
    QVERIFY(response.secret.isEmpty());
    QVERIFY(!service.broker().isProcessing());
}

void TestProfileEditor::keyboardInteractivePromptAllowsEmptyResponse()
{
    SshPromptRequest request;
    request.type = SshPromptRequest::Type::KeyboardInteractive;
    request.hopTitle = QStringLiteral("目标主机 · 生产");
    request.host = QStringLiteral("prod.example.com");
    request.port = 2222;
    request.user = QStringLiteral("alice");
    request.instruction = QStringLiteral("Enter the one-time code");
    request.promptText = QStringLiteral("Verification code:");
    request.promptIndex = 1;
    request.promptCount = 2;
    request.echo = false;
    request.vaultKey = QStringLiteral("profile:prod:password");

    SecretPromptDialog dialog(request);
    QVERIFY(dialog.windowTitle().contains(QStringLiteral("2/2")));
    auto *secret = dialog.findChild<QLineEdit *>();
    QVERIFY(secret);
    QCOMPARE(secret->echoMode(), QLineEdit::Password);
    QVERIFY(!dialog.findChild<QCheckBox *>());
    QString details;
    for (QLabel *label : dialog.findChildren<QLabel *>())
        details += label->text() + QLatin1Char('\n');
    QVERIFY(details.contains(QStringLiteral("第 2/2 项")));
    QVERIFY(details.contains(request.instruction));
    QVERIFY(details.contains(request.promptText));

    QPushButton *submit = nullptr;
    for (QPushButton *button : dialog.findChildren<QPushButton *>()) {
        if (button->text() == QStringLiteral("继续")) {
            submit = button;
            break;
        }
    }
    QVERIFY(submit);
    secret->clear();
    submit->click();
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QVERIFY(dialog.response().accepted);
    QVERIFY(dialog.response().secret.isEmpty());

    request.echo = true;
    SecretPromptDialog echoDialog(request);
    auto *echoSecret = echoDialog.findChild<QLineEdit *>();
    QVERIFY(echoSecret);
    QCOMPARE(echoSecret->echoMode(), QLineEdit::Normal);
}

void TestProfileEditor::profileEditorResolvesSshConfigPreview()
{
#ifdef Q_OS_WIN
    QSKIP("Requires a /bin/sh fixture");
#endif
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString program = dir.filePath(QStringLiteral("ssh"));
    {
        QFile file(program);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(R"SCRIPT(#!/bin/sh
if [ "$1" != "-G" ] || [ "$2" != "db-alias" ]; then
    exit 1
fi
cat <<'OUT'
hostname db.internal
user postgres
port 5432
identityfile ~/.ssh/db
proxyjump jump.example.com
proxycommand none
OUT
)SCRIPT");
        file.close();
        QVERIFY(file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                    | QFileDevice::ExeOwner));
    }
    const QByteArray previousPath = qgetenv("PATH");
    const bool hadPath = qEnvironmentVariableIsSet("PATH");
    qputenv("PATH", QFile::encodeName(dir.path()) + ':' + previousPath);
    const auto restorePath = qScopeGuard([&]() {
        if (hadPath)
            qputenv("PATH", previousPath);
        else
            qunsetenv("PATH");
    });
    Q_UNUSED(restorePath);

    SshProfile profile;
    profile.name = QStringLiteral("生产数据库");
    profile.host = QStringLiteral("db-alias");
    profile.user = QStringLiteral("postgres");
    profile.backend = SshBackend::OpenSsh;
    ProfileEditorDialog dialog(profile, {}, {});
    auto *resolve =
        dialog.findChild<QPushButton *>(QStringLiteral("resolveConfigButton"));
    auto *preview =
        dialog.findChild<QLabel *>(QStringLiteral("resolvedConfigLabel"));
    QVERIFY(resolve && preview);
    QVERIFY(!resolve->isHidden());
    QVERIFY(preview->isHidden());

    resolve->click();
    QVERIFY(!preview->isHidden());
    const QString text = preview->text();
    QVERIFY(text.contains(QStringLiteral("db.internal")));
    QVERIFY(text.contains(QStringLiteral("postgres")));
    QVERIFY(text.contains(QStringLiteral("5432")));
    QVERIFY(text.contains(QStringLiteral("~/.ssh/db")));
    QVERIFY(text.contains(QStringLiteral("jump.example.com")));

    auto *backend = dialog.findChild<QComboBox *>(QStringLiteral("backendCombo"));
    QVERIFY(backend);
    backend->setCurrentIndex(backend->findData(QStringLiteral("builtin")));
    QVERIFY(resolve->isHidden());
    QVERIFY(preview->isHidden());
}

void TestProfileEditor::socksPasswordPromptValidatesLength()
{
    SshPromptRequest request;
    request.type = SshPromptRequest::Type::SocksPassword;
    request.vaultKey = QStringLiteral("tunnel:tunnel-1:socks-password");
    request.hopTitle = QStringLiteral("SOCKS5 动态隧道 · 浏览器");
    request.host = QStringLiteral("127.0.0.1");
    request.port = 1080;
    request.user = QStringLiteral("proxy-user");

    SecretPromptDialog dialog(request);
    QVERIFY(dialog.windowTitle().contains(QStringLiteral("SOCKS5")));
    QString details;
    for (QLabel *label : dialog.findChildren<QLabel *>())
        details += label->text() + QLatin1Char('\n');
    QVERIFY(details.contains(QStringLiteral("需要 SOCKS5 密码")));
    QVERIFY(details.contains(QStringLiteral("proxy-user")));
    QVERIFY(details.contains(QStringLiteral("127.0.0.1:1080")));
    auto *secret = dialog.findChild<QLineEdit *>();
    auto *remember = dialog.findChild<QCheckBox *>();
    QVERIFY(secret && remember);
    QVERIFY(remember->text().contains(QStringLiteral("保险库")));

    QPushButton *submit = nullptr;
    for (QPushButton *button : dialog.findChildren<QPushButton *>()) {
        if (button->text() == QStringLiteral("继续")) {
            submit = button;
            break;
        }
    }
    QVERIFY(submit);
    secret->setText(QString(256, QLatin1Char('x')));
    submit->click();
    QVERIFY(dialog.result() != int(QDialog::Accepted));

    secret->setText(QStringLiteral("socks-password"));
    remember->setChecked(true);
    submit->click();
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QVERIFY(dialog.response().accepted);
    QCOMPARE(dialog.response().secret, QStringLiteral("socks-password"));
    QVERIFY(dialog.response().remember);
}

void TestProfileEditor::vaultLabelsTunnelSocksCredentials()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    CredentialVault vault(CredentialVault::vaultFilePath(dir.path()));
    QString error;
    QVERIFY2(vault.create(QStringLiteral("master-password"), &error), qPrintable(error));
    QVERIFY2(vault.setSecret(QStringLiteral("tunnel:tunnel-1:socks-password"),
                             QStringLiteral("socks-secret"), &error),
             qPrintable(error));

    AppConfigData config;
    SshTunnel tunnel;
    tunnel.id = QStringLiteral("tunnel-1");
    tunnel.name = QStringLiteral("浏览器代理");
    tunnel.type = TunnelType::Dynamic;
    tunnel.listenPort = 1080;
    tunnel.socksUsername = QStringLiteral("proxy-user");
    config.tunnels.append(tunnel);
    SettingsDialog dialog(config, &vault, dir.path(), nullptr, QStringLiteral("vault"));
    QString labels;
    for (QLabel *label : dialog.findChildren<QLabel *>())
        labels += label->text() + QLatin1Char('\n');
    QVERIFY2(labels.contains(QStringLiteral("隧道 · 浏览器代理 · SOCKS5 密码")),
             qPrintable(labels));
}

void TestProfileEditor::profileEditorConfiguresProxy()
{
    SshProfile profile;
    profile.name = QStringLiteral("代理测试");
    profile.host = QStringLiteral("target.example");
    profile.backend = SshBackend::OpenSsh;
    profile.extraArgs = QStringLiteral("-o ProxyCommand nc");

    ProfileEditorDialog dialog(profile, {}, {});
    auto *typeCombo = dialog.findChild<QComboBox *>(QStringLiteral("proxyTypeCombo"));
    auto *hostEdit = dialog.findChild<QLineEdit *>(QStringLiteral("proxyHostEdit"));
    auto *portSpin = dialog.findChild<QSpinBox *>(QStringLiteral("proxyPortSpin"));
    auto *authCheck = dialog.findChild<QCheckBox *>(QStringLiteral("proxyAuthCheck"));
    auto *userEdit = dialog.findChild<QLineEdit *>(QStringLiteral("proxyUsernameEdit"));
    auto *extraEdit = dialog.findChild<QLineEdit *>(QStringLiteral("extraArgsEdit"));
    QVERIFY(typeCombo && hostEdit && portSpin && authCheck && userEdit && extraEdit);

    typeCombo->setCurrentIndex(typeCombo->findData(QStringLiteral("http")));
    QCOMPARE(portSpin->value(), 8080);
    typeCombo->setCurrentIndex(typeCombo->findData(QStringLiteral("socks5")));
    QCOMPARE(portSpin->value(), 1080);
    hostEdit->setText(QStringLiteral("127.0.0.1"));
    authCheck->setChecked(true);
    userEdit->setText(QStringLiteral("alice"));

    QPushButton *save = nullptr;
    for (QPushButton *button : dialog.findChildren<QPushButton *>()) {
        if (button->text() == QStringLiteral("保存")) {
            save = button;
            break;
        }
    }
    QVERIFY(save);

    // Conflicting ProxyCommand in extraArgs must block saving.
    save->click();
    QVERIFY(dialog.result() != int(QDialog::Accepted));

    extraEdit->clear();
    save->click();
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QCOMPARE(dialog.profile().proxy.type, ProxyType::Socks5);
    QCOMPARE(dialog.profile().proxy.host, QStringLiteral("127.0.0.1"));
    QCOMPARE(dialog.profile().proxy.port, 1080);
    QVERIFY(dialog.profile().proxy.authEnabled);
    QCOMPARE(dialog.profile().proxy.username, QStringLiteral("alice"));
}

void TestProfileEditor::credentialPromptServiceFallsBackToIdentity()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    CredentialVault vault(CredentialVault::vaultFilePath(dir.path()));
    QString error;
    QVERIFY2(vault.create(QStringLiteral("master-pass-123"), &error), qPrintable(error));
    const QString identityKey = CredentialVaultKey::identity(
        QStringLiteral("id-shared"), CredentialVaultKey::Kind::Password);
    const QString profileKey = CredentialVaultKey::profile(
        QStringLiteral("p-override"), CredentialVaultKey::Kind::Password);
    QVERIFY2(vault.setSecret(identityKey, QStringLiteral("shared-secret"), &error),
             qPrintable(error));

    CredentialPromptService service(vault, nullptr);
    SshPromptRequest req;
    req.type = SshPromptRequest::Type::Password;
    req.vaultKey = profileKey;
    req.fallbackVaultKey = identityKey;
    req.host = QStringLiteral("host.example");
    req.user = QStringLiteral("ops");

    // Without a per-profile override, falls back to the shared identity secret.
    SshPromptResponse fallbackResp = service.handleSync(req);
    QVERIFY(fallbackResp.accepted);
    QCOMPARE(fallbackResp.secret, QStringLiteral("shared-secret"));

    // Per-profile secret overrides the shared identity secret.
    QVERIFY2(vault.setSecret(profileKey, QStringLiteral("host-secret"), &error),
             qPrintable(error));
    SshPromptResponse overrideResp = service.handleSync(req);
    QVERIFY(overrideResp.accepted);
    QCOMPARE(overrideResp.secret, QStringLiteral("host-secret"));
}

void TestProfileEditor::profileEditorBackendSwitchKeepsStableGeometry()
{
    JumpHost jump;
    jump.id = QStringLiteral("j1");
    jump.name = QStringLiteral("Ecs");
    jump.host = QStringLiteral("47.94.215.223");
    jump.user = QStringLiteral("root");
    jump.port = 12022;

    SshProfile profile;
    profile.backend = SshBackend::OpenSsh;
    ProfileEditorDialog dialog(profile, {jump}, {});
    dialog.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dialog));
    QApplication::processEvents();

    auto *backendCombo = dialog.findChild<QComboBox *>(QStringLiteral("backendCombo"));
    auto *hostEdit = dialog.findChild<QLineEdit *>(QStringLiteral("hostEdit"));
    auto *portSpin = dialog.findChild<QSpinBox *>(QStringLiteral("portSpin"));
    auto *userEdit = dialog.findChild<QLineEdit *>(QStringLiteral("userEdit"));
    auto *jumpList = dialog.findChild<QListWidget *>(QStringLiteral("jumpList"));
    auto *proxyCombo = dialog.findChild<QComboBox *>(QStringLiteral("proxyTypeCombo"));
    auto *resolveBtn = dialog.findChild<QPushButton *>(QStringLiteral("resolveConfigButton"));
    QVERIFY(backendCombo && hostEdit && portSpin && userEdit && jumpList
            && proxyCombo && resolveBtn);

    const QSize openSshSize = dialog.size();
    const QRect openSshHost = hostEdit->geometry();
    const QRect openSshPort = portSpin->geometry();
    const QRect openSshUser = userEdit->geometry();
    const QRect openSshJump = jumpList->geometry();
    const QRect openSshProxy = proxyCombo->geometry();
    QVERIFY(resolveBtn->isVisible());

    backendCombo->setCurrentIndex(
        backendCombo->findData(sshBackendToString(SshBackend::Builtin)));
    QApplication::processEvents();

    QVERIFY(!resolveBtn->isVisible());
    QCOMPARE(dialog.size(), openSshSize);
    QCOMPARE(hostEdit->geometry(), openSshHost);
    QCOMPARE(portSpin->geometry(), openSshPort);
    QCOMPARE(userEdit->geometry(), openSshUser);
    QCOMPARE(jumpList->geometry(), openSshJump);
    QCOMPARE(proxyCombo->geometry(), openSshProxy);
}

#ifdef Q_OS_WIN
void TestProfileEditor::wslSettingsKeepWindowsDirectory()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    config.terminal.shell = QStringLiteral("cmd.exe");
    config.terminal.workingDirectory = dir.path();
    config.terminal.defaultWslDistribution = QStringLiteral("Debian");
    config.terminal.wslWorkingDirectory = QStringLiteral("/home");
    CredentialVault vault(CredentialVault::vaultFilePath(dir.path()));
    SettingsDialog dialog(config, &vault, dir.path(), nullptr, QStringLiteral("terminal"));
    auto *combo = dialog.findChild<QComboBox *>(QStringLiteral("localEnvironmentCombo"));
    auto *shell = dialog.findChild<QLineEdit *>(QStringLiteral("shellEdit"));
    auto *directory = dialog.findChild<QLineEdit *>(QStringLiteral("workingDirectoryEdit"));
    QVERIFY(combo && shell && directory);
    const int debian = combo->currentIndex();
    QCOMPARE(combo->currentData().toString(), QStringLiteral("Debian"));
    QVERIFY(!shell->isEnabled());
    QCOMPARE(directory->text(), QStringLiteral("/home"));
    directory->setText(QStringLiteral("/tmp"));
    combo->setCurrentIndex(0);
    QVERIFY(shell->isEnabled());
    QCOMPARE(shell->text(), config.terminal.shell);
    QCOMPARE(directory->text(), dir.path());
    QVERIFY(dialog.data().terminal.defaultWslDistribution.isEmpty());
    combo->setCurrentIndex(debian);
    QCOMPARE(dialog.data().terminal.defaultWslDistribution, QStringLiteral("Debian"));
    QCOMPARE(directory->text(), QStringLiteral("/tmp"));
    QCOMPARE(dialog.data().terminal.workingDirectory, dir.path());
}
#endif

void TestProfileEditor::appearanceStatusBarToggleUpdatesConfig()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppConfigData config;
    CredentialVault vault(CredentialVault::vaultFilePath(dir.path()));
    SettingsDialog dialog(config, &vault, dir.path(), nullptr,
                          QStringLiteral("appearance"));
    auto *statusBarCheck =
        dialog.findChild<QCheckBox *>(QStringLiteral("showStatusBarCheck"));
    QVERIFY(statusBarCheck);
    QVERIFY(statusBarCheck->isChecked());

    statusBarCheck->setChecked(false);
    QVERIFY(!dialog.data().appearance.showStatusBar);
}

QTEST_MAIN(TestProfileEditor)
#include "test_profileeditor.moc"
