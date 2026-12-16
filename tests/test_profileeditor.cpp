#include "core/Models.h"
#include "core/CredentialVault.h"
#include "ui/Editors.h"
#include "ui/SettingsDialog.h"

#include <QApplication>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTimer>
#include <QTemporaryDir>
#include <QtTest>

using namespace zerminal;

class TestProfileEditor : public QObject {
    Q_OBJECT

private slots:
    void groupComboShowsExistingGroups();
    void newGroupButtonAddsAndSelectsGroup();
    void newGroupValidatesNames();
    void settingsRowsHaveConnectionTestButtons();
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
}

QTEST_MAIN(TestProfileEditor)
#include "test_profileeditor.moc"
