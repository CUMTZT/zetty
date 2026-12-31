#include "ui/SettingsDialog.h"
#include "ui/SettingsWidgets.h"

#include "core/ConfigStore.h"
#include "core/CredentialVault.h"
#include "core/CredentialVaultKey.h"
#include "core/SecretBuffer.h"
#include "core/SecureMemory.h"
#include "core/ShortcutModel.h"
#include "core/VaultCrypto.h"
#include "ui/Editors.h"
#include "ui/IconButton.h"
#include "ui/IconPainter.h"
#include "ui/ShortcutUtils.h"
#include "ui/Theme.h"

#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDate>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QStyle>
#include <QTimer>
#include <QVBoxLayout>
#include <QVariant>

#include <functional>

namespace zetty {

using namespace settings_ui;

QWidget *SettingsDialog::buildVaultPage()
{
    QVBoxLayout *layout = nullptr;
    QWidget *page = makePage(QCoreApplication::translate("zetty", "密码保险库"),
                             QCoreApplication::translate("zetty", "用主密码保护本机保存的 SSH 密码和私钥口令。主密码不会被保存。"),
                             &layout);
    vaultContainer_ = new QWidget(page);
    vaultLayout_ = new QVBoxLayout(vaultContainer_);
    vaultLayout_->setContentsMargins(0, 0, 0, 0);
    vaultLayout_->setSpacing(10);
    layout->addWidget(vaultContainer_);
    layout->addStretch(1);
    return page;
}

void SettingsDialog::rebuildShortcuts()
{
    if (!shortcutsContainer_ || !shortcutsLayout_)
        return;
    clearLayout(shortcutsLayout_);
    for (const ShortcutSpec &spec : shortcutSpecs()) {
        QFrame *card = makeCard(shortcutsContainer_);
        auto *row = new QHBoxLayout(card);
        row->setContentsMargins(14, 10, 10, 10);
        row->setSpacing(10);
        auto *textLayout = new QVBoxLayout;
        textLayout->setContentsMargins(0, 0, 0, 0);
        textLayout->setSpacing(2);
        auto *title = new QLabel(spec.title, card);
        title->setFont(uiFont(13, QFont::DemiBold));
        textLayout->addWidget(title);
        if (!spec.description.isEmpty()) {
            auto *hint = new QLabel(spec.description, card);
            hint->setProperty("role", "hint");
            hint->setWordWrap(true);
            textLayout->addWidget(hint);
        }
        row->addLayout(textLayout, 1);
        auto *edit = new QKeySequenceEdit(card);
        edit->setObjectName(QStringLiteral("shortcut_%1").arg(spec.id));
        edit->setFixedWidth(210);
        edit->setKeySequence(QKeySequence(effectiveShortcutKeys(spec.id, data_.shortcuts.value(spec.id)).value(0)));
        connect(edit, &QKeySequenceEdit::keySequenceChanged, this,
                [this, id = spec.id](const QKeySequence &sequence) {
                    const QString portable = sequence.toString(QKeySequence::PortableText);
                    if (portable.isEmpty()) {
                        data_.shortcuts.remove(id);
                    } else {
                        ShortcutState state;
                        state.keys = QStringList{portable};
                        data_.shortcuts.insert(id, state);
                    }
                    updateShortcutConflictMarkers();
                });
        row->addWidget(edit, 0, Qt::AlignVCenter);
        auto *reset = new QPushButton(QCoreApplication::translate("zetty", "恢复默认"), card);
        reset->setProperty("role", "small");
        reset->setAutoDefault(false);
        connect(reset, &QPushButton::clicked, this, [this, id = spec.id]() { resetShortcut(id); });
        row->addWidget(reset, 0, Qt::AlignVCenter);
        shortcutsLayout_->addWidget(card);
    }
    shortcutsLayout_->addStretch(1);
    updateShortcutConflictMarkers();
}

void SettingsDialog::updateShortcutConflictMarkers()
{
    if (!shortcutsContainer_)
        return;
    const QVector<ShortcutSpec> specs = shortcutSpecs();
    const QList<QKeySequenceEdit *> edits = shortcutsContainer_->findChildren<QKeySequenceEdit *>();
    for (QKeySequenceEdit *edit : edits) {
        const QString objectName = edit->objectName();
        if (!objectName.startsWith(QStringLiteral("shortcut_")))
            continue;
        const QString id = objectName.mid(QStringLiteral("shortcut_").size());
        const QStringList keys = effectiveShortcutKeys(id, data_.shortcuts.value(id));
        bool conflict = false;
        QString conflictTitle;
        for (const ShortcutSpec &other : specs) {
            if (other.id == id)
                continue;
            if (shortcutKeysConflict(
                    keys, effectiveShortcutKeys(other.id, data_.shortcuts.value(other.id)))) {
                conflict = true;
                conflictTitle = other.title;
                break;
            }
        }
        edit->setToolTip(conflict ? QCoreApplication::translate("zetty", "与“%1”冲突").arg(conflictTitle)
                                  : QString());
        if (auto *line = edit->findChild<QLineEdit *>()) {
            if (line->property("shortcutConflict").toBool() != conflict) {
                line->setProperty("shortcutConflict", conflict);
                line->style()->unpolish(line);
                line->style()->polish(line);
            }
        }
    }
}

void SettingsDialog::resetShortcut(const QString &actionId)
{
    data_.shortcuts.remove(actionId);
    rebuildShortcuts();
}

QWidget *SettingsDialog::buildShortcutsPage()
{
    QVBoxLayout *layout = nullptr;
    QWidget *page = makePage(QCoreApplication::translate("zetty", "快捷键"),
                             QCoreApplication::translate("zetty", "点击快捷键输入框后按下新组合键；清空可恢复默认。Esc 取消当前输入。"),
                             &layout);
    shortcutsContainer_ = new QWidget(page);
    shortcutsLayout_ = new QVBoxLayout(shortcutsContainer_);
    shortcutsLayout_->setContentsMargins(0, 0, 0, 0);
    shortcutsLayout_->setSpacing(6);
    layout->addWidget(shortcutsContainer_);
    layout->addStretch(1);
    return page;
}


QString SettingsDialog::vaultEntryLabel(const QString &key) const
{
    CredentialVaultKey::Parts parts;
    if (!CredentialVaultKey::parse(key, &parts))
        return key;
    QString kind;
    switch (parts.kind) {
    case CredentialVaultKey::Kind::Password:
        kind = QCoreApplication::translate("zetty", "密码");
        break;
    case CredentialVaultKey::Kind::Passphrase:
        kind = QCoreApplication::translate("zetty", "密钥口令");
        break;
    case CredentialVaultKey::Kind::SocksPassword:
        kind = QCoreApplication::translate("zetty", "SOCKS5 密码");
        break;
    case CredentialVaultKey::Kind::ProxyPassword:
        kind = QCoreApplication::translate("zetty", "代理密码");
        break;
    }
    switch (parts.owner) {
    case CredentialVaultKey::Owner::Profile:
        for (const SshProfile &profile : data_.profiles) {
            if (profile.id == parts.id) {
                return QCoreApplication::translate("zetty", "SSH 主机 · %1 · %2").arg(profile.name, kind);
            }
        }
        return QCoreApplication::translate("zetty", "SSH 主机 · （已删除的主机）· %1").arg(kind);
    case CredentialVaultKey::Owner::Jump:
        for (const JumpHost &jump : data_.jumpHosts) {
            if (jump.id == parts.id)
                return QCoreApplication::translate("zetty", "跳板机 · %1 · %2").arg(jump.name, kind);
        }
        return QCoreApplication::translate("zetty", "跳板机 · （已删除的跳板机）· %1").arg(kind);
    case CredentialVaultKey::Owner::Tunnel:
        for (const SshTunnel &tunnel : data_.tunnels) {
            if (tunnel.id == parts.id) {
                return QCoreApplication::translate("zetty", "隧道 · %1 · %2")
                    .arg(tunnel.name.isEmpty() ? tunnelTypeToString(tunnel.type)
                                               : tunnel.name,
                         kind);
            }
        }
        return QCoreApplication::translate("zetty", "隧道 · （已删除的隧道）· %1").arg(kind);
    case CredentialVaultKey::Owner::Identity:
        for (const CredentialIdentity &identity : data_.credentialIdentities) {
            if (identity.id == parts.id)
                return QCoreApplication::translate("zetty", "共享身份 · %1 · %2").arg(identity.name, kind);
        }
        return QCoreApplication::translate("zetty", "共享身份 · （已删除的身份）· %1").arg(kind);
    }
    return key;
}

namespace {

quint64 sClipboardClearToken = 0;

bool vaultEntryOwnerExists(const AppConfigData &data,
                           const CredentialVaultKey::Parts &parts)
{
    switch (parts.owner) {
    case CredentialVaultKey::Owner::Profile:
        for (const SshProfile &profile : data.profiles) {
            if (profile.id == parts.id)
                return true;
        }
        return false;
    case CredentialVaultKey::Owner::Jump:
        for (const JumpHost &jump : data.jumpHosts) {
            if (jump.id == parts.id)
                return true;
        }
        return false;
    case CredentialVaultKey::Owner::Tunnel:
        for (const SshTunnel &tunnel : data.tunnels) {
            if (tunnel.id == parts.id)
                return true;
        }
        return false;
    case CredentialVaultKey::Owner::Identity:
        for (const CredentialIdentity &identity : data.credentialIdentities) {
            if (identity.id == parts.id)
                return true;
        }
        return false;
    }
    return false;
}

bool isOrphanVaultKey(const AppConfigData &data, const QString &key)
{
    CredentialVaultKey::Parts parts;
    if (!CredentialVaultKey::parse(key, &parts))
        return false;
    return !vaultEntryOwnerExists(data, parts);
}

void scheduleSafeClipboardClear(const QByteArray &digest, int seconds)
{
    if (seconds <= 0 || digest.isEmpty())
        return;
    const quint64 token = ++sClipboardClearToken;
    QCoreApplication *app = QCoreApplication::instance();
    if (!app)
        return;
    QTimer::singleShot(seconds * 1000, app, [digest, token]() {
        if (token != sClipboardClearToken)
            return;
        QClipboard *clipboard = QGuiApplication::clipboard();
        if (!clipboard)
            return;
        const QByteArray currentUtf8 = clipboard->text().toUtf8();
        const QByteArray currentDigest =
            QCryptographicHash::hash(currentUtf8, QCryptographicHash::Sha256);
        if (currentDigest == digest)
            clipboard->clear();
    });
}

void populateDurationCombo(QComboBox *combo,
                           const QVector<QPair<QString, int>> &presets,
                           int currentValue,
                           const QString &customFormat)
{
    bool found = false;
    for (const auto &preset : presets) {
        combo->addItem(preset.first, preset.second);
        if (preset.second == currentValue)
            found = true;
    }
    if (!found && currentValue > 0)
        combo->addItem(customFormat.arg(currentValue), currentValue);
    const int idx = combo->findData(currentValue);
    combo->setCurrentIndex(idx >= 0 ? idx : 0);
}

void updateBackupStrengthBar(const QString &text, QProgressBar *bar, QLabel *label)
{
    if (!bar || !label)
        return;
    if (text.isEmpty()) {
        bar->setValue(0);
        label->setText(QCoreApplication::translate("zetty", "未输入"));
        bar->setStyleSheet(QString());
        return;
    }
    const int score = qBound(0, vault_crypto::estimatePasswordStrength(text), 4);
    bar->setValue(score == 0 ? 1 : score);
    QString labelText;
    QString chunkColor;
    switch (score) {
    case 0:
    case 1:
        labelText = score == 0 ? QCoreApplication::translate("zetty", "过短") : QCoreApplication::translate("zetty", "弱");
        chunkColor = QStringLiteral("#d9534f");
        break;
    case 2:
        labelText = QCoreApplication::translate("zetty", "一般");
        chunkColor = QStringLiteral("#f0ad4e");
        break;
    case 3:
        labelText = QCoreApplication::translate("zetty", "良好");
        chunkColor = QStringLiteral("#5bc0de");
        break;
    default:
        labelText = QCoreApplication::translate("zetty", "强");
        chunkColor = QStringLiteral("#5cb85c");
        break;
    }
    label->setText(labelText);
    bar->setStyleSheet(
        QStringLiteral("QProgressBar { border: none; border-radius: 3px;"
                       " background: rgba(128,128,128,0.22); }"
                       "QProgressBar::chunk { border-radius: 3px; background: %1; }")
            .arg(chunkColor));
}

bool promptExportEncryptedBackup(CredentialVault *vault,
                                 const QString &exportPath,
                                 int *exportedCount,
                                 QWidget *anchor)
{
    if (!vault || exportPath.isEmpty())
        return false;
    ZDialog dialog(QCoreApplication::translate("zetty", "导出加密备份"), nullptr);
    dialog.setCenterAnchor(anchor);

    auto *errorLabel = new QLabel(&dialog);
    errorLabel->setWordWrap(true);
    errorLabel->setVisible(false);
    errorLabel->setStyleSheet(QStringLiteral("color: #d9534f;"));
    dialog.bodyLayout()->addWidget(errorLabel);

    auto *heading = new QLabel(QCoreApplication::translate("zetty", "设置备份文件加密密码"), &dialog);
    heading->setFont(uiFont(16, QFont::DemiBold));
    dialog.bodyLayout()->addWidget(heading);
    dialog.bodyLayout()->addWidget(hintLabel(
        QCoreApplication::translate("zetty", "备份将使用独立 v3 信封加密（scrypt + 逐条目 AES-256-GCM）保存到：\n%1")
            .arg(exportPath),
        &dialog));

    auto *formWidget = new QWidget(&dialog);
    auto *form = new QGridLayout(formWidget);
    form->setContentsMargins(0, 6, 0, 0);
    form->setHorizontalSpacing(14);
    form->setVerticalSpacing(10);
    form->setColumnStretch(1, 1);

    auto *currentEdit = new QLineEdit(formWidget);
    currentEdit->setEchoMode(QLineEdit::Password);
    currentEdit->setMaxLength(1024);
    currentEdit->setPlaceholderText(QCoreApplication::translate("zetty", "验证当前主密码"));
    auto *exportEdit = new QLineEdit(formWidget);
    exportEdit->setEchoMode(QLineEdit::Password);
    exportEdit->setMaxLength(1024);
    exportEdit->setPlaceholderText(QCoreApplication::translate("zetty", "至少 8 个字符（可与主密码不同）"));
    auto *confirmEdit = new QLineEdit(formWidget);
    confirmEdit->setEchoMode(QLineEdit::Password);
    confirmEdit->setMaxLength(1024);
    confirmEdit->setPlaceholderText(QCoreApplication::translate("zetty", "再次输入备份密码"));

    auto *strengthRow = new QWidget(formWidget);
    auto *strengthLayout = new QHBoxLayout(strengthRow);
    strengthLayout->setContentsMargins(0, 0, 0, 0);
    strengthLayout->setSpacing(8);
    auto *strengthBar = new QProgressBar(strengthRow);
    strengthBar->setRange(0, 4);
    strengthBar->setValue(0);
    strengthBar->setTextVisible(false);
    strengthBar->setFixedHeight(6);
    auto *strengthLabel = new QLabel(QCoreApplication::translate("zetty", "未输入"), strengthRow);
    strengthLabel->setProperty("role", "hint");
    strengthLabel->setMinimumWidth(48);
    strengthLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    strengthLayout->addWidget(strengthBar, 1);
    strengthLayout->addWidget(strengthLabel);
    QObject::connect(exportEdit, &QLineEdit::textChanged, &dialog,
                     [strengthBar, strengthLabel](const QString &text) {
                         updateBackupStrengthBar(text, strengthBar, strengthLabel);
                     });

    form->addWidget(new QLabel(QCoreApplication::translate("zetty", "当前主密码"), formWidget), 0, 0);
    form->addWidget(currentEdit, 0, 1);
    form->addWidget(new QLabel(QCoreApplication::translate("zetty", "备份密码"), formWidget), 1, 0);
    form->addWidget(exportEdit, 1, 1);
    form->addWidget(strengthRow, 2, 1);
    form->addWidget(new QLabel(QCoreApplication::translate("zetty", "确认备份密码"), formWidget), 3, 0);
    form->addWidget(confirmEdit, 3, 1);
    dialog.bodyLayout()->addWidget(formWidget);
    dialog.bodyLayout()->addStretch(1);

    auto *footer = new QHBoxLayout;
    footer->addStretch(1);
    auto *cancelBtn = new QPushButton(QCoreApplication::translate("zetty", "取消"), &dialog);
    cancelBtn->setProperty("role", "small");
    cancelBtn->setAutoDefault(false);
    auto *okBtn = new QPushButton(
        QCoreApplication::translate("zetty", "加密并导出").replace(QLatin1Char('&'), QStringLiteral("&&")),
        &dialog);
    okBtn->setProperty("role", "primarySmall");
    okBtn->setDefault(true);
    footer->addWidget(cancelBtn);
    footer->addWidget(okBtn);
    dialog.bodyLayout()->addLayout(footer);
    dialog.setFixedWidth(520);

    QObject::connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    QObject::connect(okBtn, &QPushButton::clicked, &dialog,
                     [&dialog, vault, exportPath, exportedCount, currentEdit,
                      exportEdit, confirmEdit, errorLabel]() {
                         QString currentPw = currentEdit->text();
                         StringCleanser currentCleanser(&currentPw);
                         QString exportPw = exportEdit->text();
                         StringCleanser exportCleanser(&exportPw);
                         QString confirmPw = confirmEdit->text();
                         StringCleanser confirmCleanser(&confirmPw);
                         if (currentPw.isEmpty()) {
                             errorLabel->setText(QCoreApplication::translate("zetty", "请输入当前主密码。"));
                             errorLabel->setVisible(true);
                             currentEdit->setFocus();
                             return;
                         }
                         if (exportPw.size() < CredentialVault::minimumMasterPasswordLength()) {
                             errorLabel->setText(QCoreApplication::translate("zetty", "备份密码至少需要 %1 个字符。")
                                                     .arg(CredentialVault::minimumMasterPasswordLength()));
                             errorLabel->setVisible(true);
                             exportEdit->setFocus();
                             return;
                         }
                         if (exportPw != confirmPw) {
                             errorLabel->setText(QCoreApplication::translate("zetty", "两次输入的备份密码不一致。"));
                             errorLabel->setVisible(true);
                             confirmEdit->selectAll();
                             confirmEdit->setFocus();
                             return;
                         }
                         QString error;
                         if (!vault->exportEncrypted(currentPw, exportPw, exportPath,
                                                     exportedCount, &error)) {
                             errorLabel->setText(error.isEmpty() ? QCoreApplication::translate("zetty", "导出失败。") : error);
                             errorLabel->setVisible(true);
                             return;
                         }
                         currentEdit->clear();
                         exportEdit->clear();
                         confirmEdit->clear();
                         dialog.accept();
                     });
    currentEdit->setFocus();
    const bool accepted = dialog.exec() == QDialog::Accepted;
    currentEdit->clear();
    exportEdit->clear();
    confirmEdit->clear();
    return accepted;
}

bool promptImportEncryptedBackup(CredentialVault *vault,
                                 const QString &importPath,
                                 std::function<bool(QString *)> prepareMutation,
                                 CredentialVault::ImportResult *resultOut,
                                 QWidget *anchor)
{
    if (!vault || importPath.isEmpty())
        return false;
    ZDialog dialog(QCoreApplication::translate("zetty", "导入加密备份"), nullptr);
    dialog.setCenterAnchor(anchor);

    auto *errorLabel = new QLabel(&dialog);
    errorLabel->setWordWrap(true);
    errorLabel->setVisible(false);
    errorLabel->setStyleSheet(QStringLiteral("color: #d9534f;"));
    dialog.bodyLayout()->addWidget(errorLabel);

    auto *heading = new QLabel(QCoreApplication::translate("zetty", "验证并合并备份凭据"), &dialog);
    heading->setFont(uiFont(16, QFont::DemiBold));
    dialog.bodyLayout()->addWidget(heading);
    dialog.bodyLayout()->addWidget(hintLabel(
        QCoreApplication::translate("zetty", "将在内存中完整解密并校验备份文件后再原子写入当前保险库：\n%1")
            .arg(importPath),
        &dialog));

    auto *formWidget = new QWidget(&dialog);
    auto *form = new QGridLayout(formWidget);
    form->setContentsMargins(0, 6, 0, 0);
    form->setHorizontalSpacing(14);
    form->setVerticalSpacing(10);
    form->setColumnStretch(1, 1);

    auto *passwordEdit = new QLineEdit(formWidget);
    passwordEdit->setEchoMode(QLineEdit::Password);
    passwordEdit->setMaxLength(1024);
    passwordEdit->setPlaceholderText(QCoreApplication::translate("zetty", "备份文件加密密码"));
    auto *policyCombo = new QComboBox(formWidget);
    policyCombo->addItem(QCoreApplication::translate("zetty", "跳过已有条目（推荐）"),
                         static_cast<int>(CredentialVault::ImportMergePolicy::SkipExisting));
    policyCombo->addItem(QCoreApplication::translate("zetty", "覆盖已有条目"),
                         static_cast<int>(CredentialVault::ImportMergePolicy::OverwriteExisting));

    form->addWidget(new QLabel(QCoreApplication::translate("zetty", "备份密码"), formWidget), 0, 0);
    form->addWidget(passwordEdit, 0, 1);
    form->addWidget(new QLabel(QCoreApplication::translate("zetty", "冲突策略"), formWidget), 1, 0);
    form->addWidget(policyCombo, 1, 1);
    dialog.bodyLayout()->addWidget(formWidget);
    dialog.bodyLayout()->addStretch(1);

    auto *footer = new QHBoxLayout;
    footer->addStretch(1);
    auto *cancelBtn = new QPushButton(QCoreApplication::translate("zetty", "取消"), &dialog);
    cancelBtn->setProperty("role", "small");
    cancelBtn->setAutoDefault(false);
    auto *okBtn = new QPushButton(
        QCoreApplication::translate("zetty", "解密并导入").replace(QLatin1Char('&'), QStringLiteral("&&")),
        &dialog);
    okBtn->setProperty("role", "primarySmall");
    okBtn->setDefault(true);
    footer->addWidget(cancelBtn);
    footer->addWidget(okBtn);
    dialog.bodyLayout()->addLayout(footer);
    dialog.setFixedWidth(520);

    QObject::connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    QObject::connect(okBtn, &QPushButton::clicked, &dialog,
                     [&dialog, vault, importPath, prepareMutation, resultOut,
                      passwordEdit, policyCombo, errorLabel]() {
                         QString importPw = passwordEdit->text();
                         StringCleanser pwCleanser(&importPw);
                         if (importPw.isEmpty()) {
                             errorLabel->setText(QCoreApplication::translate("zetty", "请输入备份密码。"));
                             errorLabel->setVisible(true);
                             passwordEdit->setFocus();
                             return;
                         }
                         QString error;
                         if (prepareMutation && !prepareMutation(&error)) {
                             errorLabel->setText(error.isEmpty()
                                                     ? QCoreApplication::translate("zetty", "保险库已发生变化，请重试。")
                                                     : error);
                             errorLabel->setVisible(true);
                             return;
                         }
                         const auto policy = static_cast<CredentialVault::ImportMergePolicy>(
                             policyCombo->currentData().toInt());
                         if (!vault->importEncrypted(importPath, importPw, policy,
                                                     resultOut, &error)) {
                             errorLabel->setText(error.isEmpty()
                                                     ? QCoreApplication::translate("zetty", "备份密码错误或文件已损坏。")
                                                     : error);
                             errorLabel->setVisible(true);
                             passwordEdit->selectAll();
                             passwordEdit->setFocus();
                             return;
                         }
                         passwordEdit->clear();
                         dialog.accept();
                     });
    passwordEdit->setFocus();
    const bool accepted = dialog.exec() == QDialog::Accepted;
    passwordEdit->clear();
    return accepted;
}

bool promptCredentialIdentityDialog(CredentialIdentity *identity,
                                    CredentialVault *vault,
                                    std::function<bool(QString *)> prepareMutation,
                                    std::function<void()> finishMutation,
                                    QWidget *anchor)
{
    if (!identity)
        return false;
    const bool isNew = identity->id.isEmpty();
    ZDialog dialog(isNew ? QCoreApplication::translate("zetty", "新建共享凭据身份")
                         : QCoreApplication::translate("zetty", "编辑共享凭据身份"),
                   nullptr);
    dialog.setCenterAnchor(anchor);

    auto *errorLabel = new QLabel(&dialog);
    errorLabel->setWordWrap(true);
    errorLabel->setVisible(false);
    errorLabel->setStyleSheet(QStringLiteral("color: #d9534f;"));
    dialog.bodyLayout()->addWidget(errorLabel);

    auto *formWidget = new QWidget(&dialog);
    auto *form = new QGridLayout(formWidget);
    form->setContentsMargins(0, 4, 0, 0);
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(10);
    form->setColumnStretch(1, 1);

    auto *nameEdit = new QLineEdit(identity->name, formWidget);
    nameEdit->setObjectName(QStringLiteral("identityNameEdit"));
    nameEdit->setPlaceholderText(QCoreApplication::translate("zetty", "例如 公司生产 SSH 账号"));
    auto *userEdit = new QLineEdit(identity->username, formWidget);
    userEdit->setObjectName(QStringLiteral("identityUsernameEdit"));
    userEdit->setPlaceholderText(QCoreApplication::translate("zetty", "可选，仅作说明与展示"));
    auto *passwordEdit = new QLineEdit(formWidget);
    passwordEdit->setObjectName(QStringLiteral("identityPasswordEdit"));
    passwordEdit->setEchoMode(QLineEdit::Password);
    passwordEdit->setMaxLength(1024);
    passwordEdit->setPlaceholderText(
        vault && vault->isUnlocked()
            ? QCoreApplication::translate("zetty", "留空保持不变（保存到保险库）")
            : QCoreApplication::translate("zetty", "解锁保险库后可在此设置密码"));
    auto *passphraseEdit = new QLineEdit(formWidget);
    passphraseEdit->setObjectName(QStringLiteral("identityPassphraseEdit"));
    passphraseEdit->setEchoMode(QLineEdit::Password);
    passphraseEdit->setMaxLength(1024);
    passphraseEdit->setPlaceholderText(
        vault && vault->isUnlocked()
            ? QCoreApplication::translate("zetty", "留空保持不变（保存到保险库）")
            : QCoreApplication::translate("zetty", "解锁保险库后可在此设置密钥口令"));
    const bool vaultReady = vault && vault->isUnlocked();
    passwordEdit->setEnabled(vaultReady);
    passphraseEdit->setEnabled(vaultReady);

    form->addWidget(new QLabel(QCoreApplication::translate("zetty", "名称"), formWidget), 0, 0);
    form->addWidget(nameEdit, 0, 1);
    form->addWidget(new QLabel(QCoreApplication::translate("zetty", "用户名"), formWidget), 1, 0);
    form->addWidget(userEdit, 1, 1);
    form->addWidget(new QLabel(QCoreApplication::translate("zetty", "SSH 密码"), formWidget), 2, 0);
    form->addWidget(passwordEdit, 2, 1);
    form->addWidget(new QLabel(QCoreApplication::translate("zetty", "私钥口令"), formWidget), 3, 0);
    form->addWidget(passphraseEdit, 3, 1);
    dialog.bodyLayout()->addWidget(formWidget);
    dialog.bodyLayout()->addWidget(hintLabel(
        QCoreApplication::translate("zetty", "多个主机或跳板机可绑定同一身份；连接时若主机无独立凭据，将自动复用该身份的加密凭据。"),
        &dialog));
    dialog.bodyLayout()->addStretch(1);

    auto *footer = new QHBoxLayout;
    footer->addStretch(1);
    auto *cancelBtn = new QPushButton(QCoreApplication::translate("zetty", "取消"), &dialog);
    cancelBtn->setProperty("role", "small");
    cancelBtn->setAutoDefault(false);
    auto *saveBtn = new QPushButton(QCoreApplication::translate("zetty", "保存"), &dialog);
    saveBtn->setProperty("role", "primarySmall");
    saveBtn->setDefault(true);
    footer->addWidget(cancelBtn);
    footer->addWidget(saveBtn);
    dialog.bodyLayout()->addLayout(footer);
    dialog.setFixedWidth(500);

    QObject::connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    QObject::connect(saveBtn, &QPushButton::clicked, &dialog,
                     [&dialog, identity, vault, vaultReady, prepareMutation,
                      finishMutation, nameEdit, userEdit, passwordEdit,
                      passphraseEdit, errorLabel]() {
                         const QString name = nameEdit->text().trimmed();
                         if (name.isEmpty()) {
                             errorLabel->setText(QCoreApplication::translate("zetty", "请输入身份名称。"));
                             errorLabel->setVisible(true);
                             nameEdit->setFocus();
                             return;
                         }
                         QString pw = passwordEdit->text();
                         StringCleanser pwCleanser(&pw);
                         QString pp = passphraseEdit->text();
                         StringCleanser ppCleanser(&pp);
                         const bool writeSecret =
                             vaultReady && (!pw.trimmed().isEmpty() || !pp.trimmed().isEmpty());
                         const QString targetId =
                             identity->id.isEmpty() ? ConfigStore::newId() : identity->id;
                         if (writeSecret) {
                             QString error;
                             if (prepareMutation && !prepareMutation(&error)) {
                                 errorLabel->setText(error.isEmpty()
                                                         ? QCoreApplication::translate("zetty", "保险库已发生变化，请重试。")
                                                         : error);
                                 errorLabel->setVisible(true);
                                 return;
                             }
                             if (!pw.trimmed().isEmpty()
                                 && !vault->setSecret(
                                     CredentialVaultKey::identity(
                                         targetId, CredentialVaultKey::Kind::Password),
                                     pw, &error)) {
                                 errorLabel->setText(error.isEmpty()
                                                         ? QCoreApplication::translate("zetty", "保存密码失败。")
                                                         : error);
                                 errorLabel->setVisible(true);
                                 return;
                             }
                             if (!pp.trimmed().isEmpty()
                                 && !vault->setSecret(
                                     CredentialVaultKey::identity(
                                         targetId, CredentialVaultKey::Kind::Passphrase),
                                     pp, &error)) {
                                 errorLabel->setText(error.isEmpty()
                                                         ? QCoreApplication::translate("zetty", "保存密钥口令失败。")
                                                         : error);
                                 errorLabel->setVisible(true);
                                 return;
                             }
                             if (finishMutation)
                                 finishMutation();
                         }
                         identity->id = targetId;
                         identity->name = name;
                         identity->username = userEdit->text().trimmed();
                         passwordEdit->clear();
                         passphraseEdit->clear();
                         dialog.accept();
                     });
    nameEdit->setFocus();
    const bool ok = dialog.exec() == QDialog::Accepted;
    passwordEdit->clear();
    passphraseEdit->clear();
    return ok;
}

int countIdentityReferences(const AppConfigData &data, const QString &identityId)
{
    int count = 0;
    for (const SshProfile &p : data.profiles) {
        if (p.credentialIdentityId == identityId)
            ++count;
    }
    for (const JumpHost &j : data.jumpHosts) {
        if (j.credentialIdentityId == identityId)
            ++count;
    }
    return count;
}

} // namespace

void SettingsDialog::rebuildVault()
{
    if (!vaultLayout_)
        return;
    vaultEntriesContainer_ = nullptr;
    vaultEntriesLayout_ = nullptr;
    vaultFeedbackLabel_ = nullptr;
    clearLayout(vaultLayout_);
    if (!vault_)
        return;

    const bool exists = vault_->exists();
    const bool unlocked = vault_->isUnlocked();

    QFrame *statusCard = makeCard(vaultContainer_);
    auto *layout = new QVBoxLayout(statusCard);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(8);
    auto *title = new QLabel(
        !exists ? QCoreApplication::translate("zetty", "尚未创建密码保险库")
                : (unlocked ? QCoreApplication::translate("zetty", "保险库已解锁") : QCoreApplication::translate("zetty", "保险库已锁定")),
        statusCard);
    title->setFont(uiFont(16, QFont::DemiBold));
    layout->addWidget(title);
    const QString formatSummary = !unlocked
        ? QString()
        : (vault_->needsUpgrade()
               ? QCoreApplication::translate("zetty", "v%1 · PBKDF2-SHA256 + AES-256-GCM（建议升级到 v3）")
                     .arg(vault_->formatVersion())
               : QCoreApplication::translate("zetty", "v%1 · %2 + AES-256-GCM（信封加密 · 逐条目独立加密）")
                     .arg(vault_->formatVersion())
                     .arg(vault_->kdfName()));
    auto *description = new QLabel(
        !exists ? QCoreApplication::translate("zetty", "创建主密码后，可在内置 SSH 的密码输入提示中勾选“保存到密码保险库”。"
                                 "保险库文件位于本机，使用 scrypt + 逐条目 AES-256-GCM 信封加密。")
                : (unlocked ? QCoreApplication::translate("zetty", "解锁期间仅在内存保留数据密钥，凭据按需解密并立即擦除。格式：%1。")
                                  .arg(formatSummary)
                            : QCoreApplication::translate("zetty", "输入主密码解锁后，才能在内置 SSH 连接中自动使用已保存的凭据。")),
        statusCard);
    description->setWordWrap(true);
    layout->addWidget(description);
    auto *fileLabel = new QLabel(QCoreApplication::translate("zetty", "保险库文件：%1").arg(vault_->filePath()), statusCard);
    fileLabel->setProperty("role", "hint");
    fileLabel->setWordWrap(true);
    fileLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(fileLabel);

    auto *buttons = new QWidget(statusCard);
    auto *buttonsLayout = new QHBoxLayout(buttons);
    buttonsLayout->setContentsMargins(0, 4, 0, 0);
    buttonsLayout->setSpacing(8);
    buttonsLayout->addStretch(1);
    if (!exists) {
        auto *create = new QPushButton(QCoreApplication::translate("zetty", "创建保险库"), buttons);
        create->setProperty("role", "primarySmall");
        create->setAutoDefault(false);
        connect(create, &QPushButton::clicked, this, [this]() {
            QPointer<SettingsDialog> self(this);
            if (!self)
                return;
            QString baselineError;
            if (!self->prepareVaultMutation(&baselineError)) {
                ZDialog::warning(self.data(), QCoreApplication::translate("zetty", "保险库已发生变化"), baselineError);
                if (self)
                    self->rebuildVault();
                return;
            }
            VaultPasswordDialog dialog(VaultPasswordDialog::Mode::Create, vault_);
            dialog.setCenterAnchor(this);
            if (dialog.exec() == QDialog::Accepted && self) {
                self->finishVaultMutation();
                self->rebuildVault();
            }
        });
        buttonsLayout->addWidget(create);
    } else if (!unlocked) {
        auto *unlock = new QPushButton(QCoreApplication::translate("zetty", "解锁"), buttons);
        unlock->setProperty("role", "primarySmall");
        unlock->setAutoDefault(false);
        connect(unlock, &QPushButton::clicked, this, [this]() {
            QPointer<SettingsDialog> self(this);
            VaultPasswordDialog dialog(VaultPasswordDialog::Mode::Unlock, vault_);
            dialog.setCenterAnchor(this);
            if (dialog.exec() == QDialog::Accepted && self)
                self->rebuildVault();
        });
        buttonsLayout->addWidget(unlock);
    } else {
        if (vault_->needsUpgrade()) {
            auto *upgrade = new QPushButton(QCoreApplication::translate("zetty", "升级到 v3"), buttons);
            upgrade->setProperty("role", "primarySmall");
            upgrade->setAutoDefault(false);
            connect(upgrade, &QPushButton::clicked, this, [this]() {
                QPointer<SettingsDialog> self(this);
                if (!self)
                    return;
                QString baselineError;
                if (!self->prepareVaultMutation(&baselineError)) {
                    ZDialog::warning(self.data(), QCoreApplication::translate("zetty", "保险库已发生变化"),
                                     baselineError);
                    if (self)
                        self->rebuildVault();
                    return;
                }
                VaultPasswordDialog dialog(VaultPasswordDialog::Mode::Upgrade, vault_);
                dialog.setCenterAnchor(this);
                if (dialog.exec() == QDialog::Accepted && self) {
                    self->finishVaultMutation();
                    self->rebuildVault();
                }
            });
            buttonsLayout->addWidget(upgrade);
        }
        auto *change = new QPushButton(QCoreApplication::translate("zetty", "修改主密码"), buttons);
        change->setProperty("role", "small");
        change->setAutoDefault(false);
        connect(change, &QPushButton::clicked, this, [this]() {
            QPointer<SettingsDialog> self(this);
            if (!self)
                return;
            QString baselineError;
            if (!self->prepareVaultMutation(&baselineError)) {
                ZDialog::warning(self.data(), QCoreApplication::translate("zetty", "保险库已发生变化"), baselineError);
                if (self)
                    self->rebuildVault();
                return;
            }
            VaultPasswordDialog dialog(VaultPasswordDialog::Mode::Change, vault_);
            dialog.setCenterAnchor(this);
            if (dialog.exec() == QDialog::Accepted && self) {
                self->finishVaultMutation();
                self->rebuildVault();
            }
        });
        buttonsLayout->addWidget(change);
        auto *lock = new QPushButton(QCoreApplication::translate("zetty", "立即锁定"), buttons);
        lock->setProperty("role", "small");
        lock->setAutoDefault(false);
        connect(lock, &QPushButton::clicked, this, [this]() {
            vault_->lock();
            rebuildVault();
        });
        buttonsLayout->addWidget(lock);
    }
    layout->addWidget(buttons);
    vaultLayout_->addWidget(statusCard);

    vaultLayout_->addWidget(sectionLabel(QCoreApplication::translate("zetty", "安全策略"), vaultContainer_));
    QFrame *policyCard = makeCard(vaultContainer_);
    auto *policyGrid = new QGridLayout(policyCard);
    policyGrid->setContentsMargins(16, 12, 16, 12);
    policyGrid->setHorizontalSpacing(14);
    policyGrid->setVerticalSpacing(10);
    policyGrid->setColumnStretch(0, 1);

    auto *autoLockLabel = new QLabel(QCoreApplication::translate("zetty", "空闲自动锁定"), policyCard);
    auto *autoLockCombo = new QComboBox(policyCard);
    autoLockCombo->setObjectName(QStringLiteral("vaultAutoLockCombo"));
    autoLockCombo->setMinimumWidth(150);
    populateDurationCombo(
        autoLockCombo,
        {{QCoreApplication::translate("zetty", "从不锁定"), 0},
         {QCoreApplication::translate("zetty", "5 分钟"), 5},
         {QCoreApplication::translate("zetty", "15 分钟"), 15},
         {QCoreApplication::translate("zetty", "30 分钟"), 30},
         {QCoreApplication::translate("zetty", "60 分钟"), 60},
         {QCoreApplication::translate("zetty", "120 分钟"), 120}},
        data_.vault.autoLockMinutes,
        QCoreApplication::translate("zetty", "%1 分钟"));
    connect(autoLockCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this, autoLockCombo](int index) {
                data_.vault.autoLockMinutes = autoLockCombo->itemData(index).toInt();
            });
    policyGrid->addWidget(autoLockLabel, 0, 0);
    policyGrid->addWidget(autoLockCombo, 0, 1);

    auto *clipboardLabel = new QLabel(QCoreApplication::translate("zetty", "复制凭据后自动清空剪贴板"), policyCard);
    auto *clipboardCombo = new QComboBox(policyCard);
    clipboardCombo->setObjectName(QStringLiteral("vaultClipboardClearCombo"));
    clipboardCombo->setMinimumWidth(150);
    populateDurationCombo(
        clipboardCombo,
        {{QCoreApplication::translate("zetty", "不自动清空"), 0},
         {QCoreApplication::translate("zetty", "10 秒"), 10},
         {QCoreApplication::translate("zetty", "30 秒"), 30},
         {QCoreApplication::translate("zetty", "60 秒"), 60},
         {QCoreApplication::translate("zetty", "120 秒"), 120}},
        data_.vault.clipboardClearSeconds,
        QCoreApplication::translate("zetty", "%1 秒"));
    connect(clipboardCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this, clipboardCombo](int index) {
                data_.vault.clipboardClearSeconds = clipboardCombo->itemData(index).toInt();
            });
    policyGrid->addWidget(clipboardLabel, 1, 0);
    policyGrid->addWidget(clipboardCombo, 1, 1);

    auto *indicatorCheck = new QCheckBox(
        QCoreApplication::translate("zetty", "在底部状态栏显示保险库锁定状态"), policyCard);
    indicatorCheck->setObjectName(QStringLiteral("vaultStatusBarIndicatorCheck"));
    indicatorCheck->setChecked(data_.vault.showStatusBarIndicator);
    connect(indicatorCheck, &QCheckBox::toggled, this, [this](bool checked) {
        data_.vault.showStatusBarIndicator = checked;
    });
    policyGrid->addWidget(indicatorCheck, 2, 0, 1, 2);

    if (exists && unlocked) {
        auto *backupRow = new QWidget(policyCard);
        auto *backupLayout = new QHBoxLayout(backupRow);
        backupLayout->setContentsMargins(0, 6, 0, 0);
        backupLayout->setSpacing(8);
        auto *backupHint = hintLabel(
            QCoreApplication::translate("zetty", "独立加密备份（.zvault）可用于换机迁移或防误删。"),
            backupRow);
        backupLayout->addWidget(backupHint, 1);
        auto *exportBtn = new QPushButton(QCoreApplication::translate("zetty", "导出加密备份…"), backupRow);
        exportBtn->setObjectName(QStringLiteral("vaultExportButton"));
        exportBtn->setProperty("role", "small");
        exportBtn->setAutoDefault(false);
        connect(exportBtn, &QPushButton::clicked, this, [this]() {
            QPointer<SettingsDialog> self(this);
            if (!self || !self->vault_ || !self->vault_->isUnlocked())
                return;
            const QString defaultName = QStringLiteral("zetty-vault-%1.zvault")
                .arg(QDate::currentDate().toString(QStringLiteral("yyyyMMdd")));
            const QString path = QFileDialog::getSaveFileName(
                self.data(),
                QCoreApplication::translate("zetty", "导出加密保险库备份"),
                defaultName,
                QCoreApplication::translate("zetty", "Zetty 加密备份 (*.zvault);;所有文件 (*)"));
            if (path.isEmpty() || !self)
                return;
            int exportedCount = 0;
            if (promptExportEncryptedBackup(self->vault_, path, &exportedCount,
                                            self.data())
                && self) {
                ZDialog::information(
                    self.data(),
                    QCoreApplication::translate("zetty", "导出成功"),
                    QCoreApplication::translate("zetty", "已加密导出 %1 条凭据到：\n%2")
                        .arg(exportedCount)
                        .arg(path));
            }
        });
        auto *importBtn = new QPushButton(QCoreApplication::translate("zetty", "导入加密备份…"), backupRow);
        importBtn->setObjectName(QStringLiteral("vaultImportButton"));
        importBtn->setProperty("role", "small");
        importBtn->setAutoDefault(false);
        connect(importBtn, &QPushButton::clicked, this, [this]() {
            QPointer<SettingsDialog> self(this);
            if (!self || !self->vault_ || !self->vault_->isUnlocked())
                return;
            const QString path = QFileDialog::getOpenFileName(
                self.data(),
                QCoreApplication::translate("zetty", "导入加密保险库备份"),
                QString(),
                QCoreApplication::translate("zetty", "Zetty 加密备份 (*.zvault *.json);;所有文件 (*)"));
            if (path.isEmpty() || !self)
                return;
            CredentialVault::ImportResult result;
            const bool ok = promptImportEncryptedBackup(
                self->vault_, path,
                [self](QString *err) {
                    return self && self->prepareVaultMutation(err);
                },
                &result, self.data());
            if (ok && self) {
                if (result.added > 0 || result.overwritten > 0)
                    self->finishVaultMutation();
                self->rebuildVault();
                ZDialog::information(
                    self.data(),
                    QCoreApplication::translate("zetty", "导入完成"),
                    QCoreApplication::translate("zetty", "新增 %1 条，覆盖 %2 条，跳过 %3 条。")
                        .arg(result.added)
                        .arg(result.overwritten)
                        .arg(result.skipped));
            }
        });
        backupLayout->addWidget(exportBtn);
        backupLayout->addWidget(importBtn);
        policyGrid->addWidget(backupRow, 3, 0, 1, 2);
    }

    vaultLayout_->addWidget(policyCard);

    auto *identHeader = new QWidget(vaultContainer_);
    auto *identHeaderLayout = new QHBoxLayout(identHeader);
    identHeaderLayout->setContentsMargins(0, 6, 0, 0);
    identHeaderLayout->setSpacing(8);
    identHeaderLayout->addWidget(sectionLabel(QCoreApplication::translate("zetty", "共享凭据身份"), identHeader), 1);
    auto *addIdentityBtn = new QPushButton(QCoreApplication::translate("zetty", "新建身份"), identHeader);
    addIdentityBtn->setObjectName(QStringLiteral("vaultAddIdentityButton"));
    addIdentityBtn->setProperty("role", "small");
    addIdentityBtn->setAutoDefault(false);
    connect(addIdentityBtn, &QPushButton::clicked, this, [this]() {
        QPointer<SettingsDialog> self(this);
        CredentialIdentity fresh;
        const bool ok = promptCredentialIdentityDialog(
            &fresh, self ? self->vault_ : nullptr,
            [self](QString *err) { return self && self->prepareVaultMutation(err); },
            [self]() {
                if (self)
                    self->finishVaultMutation();
            },
            self.data());
        if (ok && self) {
            self->data_.credentialIdentities.append(fresh);
            ConfigStore::normalize(&self->data_);
            self->rebuildVault();
        }
    });
    identHeaderLayout->addWidget(addIdentityBtn);
    vaultLayout_->addWidget(identHeader);

    if (data_.credentialIdentities.isEmpty()) {
        vaultLayout_->addWidget(hintLabel(
            QCoreApplication::translate("zetty", "尚未创建共享凭据身份。创建后可在 SSH 主机或跳板机编辑页中绑定，多台主机共用同一份加密凭据。"),
            vaultContainer_));
    } else {
        for (int i = 0; i < data_.credentialIdentities.size(); ++i) {
            const CredentialIdentity &ci = data_.credentialIdentities.at(i);
            const QString identityId = ci.id;
            auto *row = new QFrame(vaultContainer_);
            row->setProperty("role", "rowCard");
            auto *rowLayout = new QHBoxLayout(row);
            rowLayout->setContentsMargins(14, 8, 8, 8);
            rowLayout->setSpacing(8);
            const int refs = countIdentityReferences(data_, identityId);
            QString summary = ci.name;
            if (!ci.username.isEmpty())
                summary += QStringLiteral(" · %1").arg(ci.username);
            if (refs > 0)
                summary += QCoreApplication::translate("zetty", "（%1 个引用）").arg(refs);
            auto *label = new QLabel(summary, row);
            label->setWordWrap(true);
            rowLayout->addWidget(label, 1);

            if (unlocked) {
                const bool hasPw = vault_->contains(CredentialVaultKey::identity(
                    identityId, CredentialVaultKey::Kind::Password));
                const bool hasPp = vault_->contains(CredentialVaultKey::identity(
                    identityId, CredentialVaultKey::Kind::Passphrase));
                if (hasPw)
                    rowLayout->addWidget(chipLabel(QCoreApplication::translate("zetty", "密码"), row), 0, Qt::AlignVCenter);
                if (hasPp)
                    rowLayout->addWidget(chipLabel(QCoreApplication::translate("zetty", "口令"), row), 0, Qt::AlignVCenter);
            }

            auto *editBtn = new QPushButton(QCoreApplication::translate("zetty", "编辑"), row);
            editBtn->setProperty("role", "small");
            editBtn->setAutoDefault(false);
            connect(editBtn, &QPushButton::clicked, this, [this, identityId]() {
                QPointer<SettingsDialog> self(this);
                int idx = -1;
                for (int k = 0; k < data_.credentialIdentities.size(); ++k) {
                    if (data_.credentialIdentities.at(k).id == identityId) {
                        idx = k;
                        break;
                    }
                }
                if (idx < 0)
                    return;
                CredentialIdentity edited = data_.credentialIdentities.at(idx);
                const bool ok = promptCredentialIdentityDialog(
                    &edited, self->vault_,
                    [self](QString *err) { return self && self->prepareVaultMutation(err); },
                    [self]() {
                        if (self)
                            self->finishVaultMutation();
                    },
                    self.data());
                if (ok && self) {
                    for (int k = 0; k < self->data_.credentialIdentities.size(); ++k) {
                        if (self->data_.credentialIdentities.at(k).id == identityId) {
                            self->data_.credentialIdentities[k] = edited;
                            break;
                        }
                    }
                    ConfigStore::normalize(&self->data_);
                    self->rebuildVault();
                }
            });
            rowLayout->addWidget(editBtn, 0, Qt::AlignVCenter);

            auto *removeBtn = new IconButton(IconType::Trash, IconButton::Variant::Danger,
                                             QSize(28, 28), row);
            removeBtn->setToolTip(QCoreApplication::translate("zetty", "删除共享凭据身份"));
            removeBtn->setAccessibleName(QCoreApplication::translate("zetty", "删除共享凭据身份"));
            connect(removeBtn, &QAbstractButton::clicked, this, [this, identityId]() {
                QPointer<SettingsDialog> self(this);
                const int refCount = countIdentityReferences(data_, identityId);
                const QString msg = refCount > 0
                    ? QCoreApplication::translate("zetty", "有 %1 个主机/跳板机正在绑定此身份。删除后将解除绑定（可在下方孤儿条目中清理其旧凭据）。确定删除吗？")
                          .arg(refCount)
                    : QCoreApplication::translate("zetty", "确定删除此共享凭据身份吗？");
                if (!confirm(this, QCoreApplication::translate("zetty", "删除共享凭据身份"), msg, QCoreApplication::translate("zetty", "删除"))
                    || !self) {
                    return;
                }
                for (int k = self->data_.credentialIdentities.size() - 1; k >= 0; --k) {
                    if (self->data_.credentialIdentities.at(k).id == identityId)
                        self->data_.credentialIdentities.removeAt(k);
                }
                ConfigStore::normalize(&self->data_);
                self->rebuildVault();
            });
            rowLayout->addWidget(removeBtn, 0, Qt::AlignVCenter);
            vaultLayout_->addWidget(row);
        }
    }

    if (exists && unlocked) {
        vaultLayout_->addWidget(sectionLabel(QCoreApplication::translate("zetty", "已保存的凭据"), vaultContainer_));
        const QStringList allKeys = vault_->keys();
        if (allKeys.isEmpty()) {
            vaultLayout_->addWidget(hintLabel(
                QCoreApplication::translate("zetty", "保险库为空。连接内置 SSH 主机或跳板机、或启动需要认证的 SOCKS5 隧道时，"
                               "在凭据提示中勾选“保存到密码保险库”即可添加。"),
                vaultContainer_));
        } else {
            QStringList orphanKeys;
            for (const QString &key : allKeys) {
                if (isOrphanVaultKey(data_, key))
                    orphanKeys.append(key);
            }
            if (!orphanKeys.isEmpty()) {
                QFrame *orphanBanner = makeCard(vaultContainer_);
                auto *orphanLayout = new QHBoxLayout(orphanBanner);
                orphanLayout->setContentsMargins(14, 10, 10, 10);
                orphanLayout->setSpacing(10);
                auto *orphanHint = new QLabel(
                    QCoreApplication::translate("zetty", "检测到 %1 条未关联现有配置（已删除主机/跳板机/隧道）的孤儿凭据。")
                        .arg(orphanKeys.size()),
                    orphanBanner);
                orphanHint->setWordWrap(true);
                orphanLayout->addWidget(orphanHint, 1);
                auto *cleanButton = new QPushButton(QCoreApplication::translate("zetty", "清理孤儿条目"), orphanBanner);
                cleanButton->setObjectName(QStringLiteral("vaultCleanOrphansButton"));
                cleanButton->setProperty("role", "small");
                cleanButton->setAutoDefault(false);
                connect(cleanButton, &QPushButton::clicked, this, [this, orphanKeys]() {
                    QPointer<SettingsDialog> self(this);
                    if (!self)
                        return;
                    QString baselineError;
                    if (!self->prepareVaultMutation(&baselineError)) {
                        ZDialog::warning(self.data(), QCoreApplication::translate("zetty", "保险库已发生变化"),
                                         baselineError);
                        if (self)
                            self->rebuildVault();
                        return;
                    }
                    if (!confirm(this, QCoreApplication::translate("zetty", "清理孤儿凭据"),
                                 QCoreApplication::translate("zetty", "确定删除这 %1 条已失去关联配置的凭据吗？此操作无法撤销。")
                                     .arg(orphanKeys.size()),
                                 QCoreApplication::translate("zetty", "全部删除"))
                        || !self) {
                        return;
                    }
                    if (!self->prepareVaultMutation(&baselineError)) {
                        ZDialog::warning(self.data(), QCoreApplication::translate("zetty", "保险库已发生变化"),
                                         baselineError);
                        if (self)
                            self->rebuildVault();
                        return;
                    }
                    int removed = 0;
                    QString lastError;
                    for (const QString &orphanKey : orphanKeys) {
                        if (self->vault_->removeSecret(orphanKey, &lastError))
                            ++removed;
                    }
                    if (removed > 0)
                        self->finishVaultMutation();
                    if (!lastError.isEmpty() && removed < orphanKeys.size()) {
                        ZDialog::warning(self.data(), QCoreApplication::translate("zetty", "部分清理失败"),
                                         QCoreApplication::translate("zetty", "已清理 %1/%2 条：%3")
                                             .arg(removed)
                                             .arg(orphanKeys.size())
                                             .arg(lastError));
                    }
                    if (self)
                        self->rebuildVault();
                });
                orphanLayout->addWidget(cleanButton, 0, Qt::AlignVCenter);
                vaultLayout_->addWidget(orphanBanner);
            }

            auto *filterBar = new QWidget(vaultContainer_);
            auto *filterLayout = new QHBoxLayout(filterBar);
            filterLayout->setContentsMargins(0, 0, 0, 0);
            filterLayout->setSpacing(8);
            auto *search = new QLineEdit(filterBar);
            search->setObjectName(QStringLiteral("vaultEntrySearch"));
            search->setPlaceholderText(QCoreApplication::translate("zetty", "搜索主机、跳板机、隧道或凭据类型…"));
            search->setClearButtonEnabled(true);
            search->setText(vaultSearchText_);
            auto *filterCombo = new QComboBox(filterBar);
            filterCombo->setObjectName(QStringLiteral("vaultEntryFilter"));
            filterCombo->addItem(QCoreApplication::translate("zetty", "全部 (%1)").arg(allKeys.size()), 0);
            filterCombo->addItem(QCoreApplication::translate("zetty", "主机"), 1);
            filterCombo->addItem(QCoreApplication::translate("zetty", "跳板机"), 2);
            filterCombo->addItem(QCoreApplication::translate("zetty", "隧道"), 3);
            filterCombo->addItem(QCoreApplication::translate("zetty", "共享身份"), 4);
            filterCombo->addItem(QCoreApplication::translate("zetty", "孤儿条目 (%1)").arg(orphanKeys.size()), 5);
            const int savedFilter = qBound(0, vaultFilterIndex_, 5);
            filterCombo->setCurrentIndex(savedFilter);
            filterLayout->addWidget(search, 1);
            filterLayout->addWidget(filterCombo, 0);
            vaultLayout_->addWidget(filterBar);

            vaultFeedbackLabel_ = new QLabel(vaultContainer_);
            vaultFeedbackLabel_->setObjectName(QStringLiteral("vaultFeedbackLabel"));
            vaultFeedbackLabel_->setProperty("role", "hint");
            vaultFeedbackLabel_->setVisible(false);
            vaultLayout_->addWidget(vaultFeedbackLabel_);

            vaultEntriesContainer_ = new QWidget(vaultContainer_);
            vaultEntriesLayout_ = new QVBoxLayout(vaultEntriesContainer_);
            vaultEntriesLayout_->setContentsMargins(0, 0, 0, 0);
            vaultEntriesLayout_->setSpacing(6);
            vaultLayout_->addWidget(vaultEntriesContainer_);

            connect(search, &QLineEdit::textChanged, this, [this](const QString &text) {
                vaultSearchText_ = text;
                rebuildVaultEntries();
            });
            connect(filterCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                    [this](int index) {
                        vaultFilterIndex_ = index;
                        rebuildVaultEntries();
                    });

            rebuildVaultEntries();
        }
    } else if (exists) {
        vaultLayout_->addWidget(hintLabel(
            QCoreApplication::translate("zetty", "解锁后可查看和管理已保存的凭据条目（不会显示明文）。"), vaultContainer_));
    }
}

void SettingsDialog::rebuildVaultEntries()
{
    if (!vaultEntriesLayout_ || !vaultEntriesContainer_ || !vault_ || !vault_->isUnlocked())
        return;
    clearLayout(vaultEntriesLayout_);

    QStringList keys = vault_->keys();
    keys.sort(Qt::CaseInsensitive);
    const QString query = vaultSearchText_.trimmed();
    int shown = 0;

    for (const QString &key : keys) {
        CredentialVaultKey::Parts parts;
        const bool parsed = CredentialVaultKey::parse(key, &parts);
        const bool orphan = parsed && !vaultEntryOwnerExists(data_, parts);

        if (vaultFilterIndex_ == 1 && (!parsed || parts.owner != CredentialVaultKey::Owner::Profile))
            continue;
        if (vaultFilterIndex_ == 2 && (!parsed || parts.owner != CredentialVaultKey::Owner::Jump))
            continue;
        if (vaultFilterIndex_ == 3 && (!parsed || parts.owner != CredentialVaultKey::Owner::Tunnel))
            continue;
        if (vaultFilterIndex_ == 4 && (!parsed || parts.owner != CredentialVaultKey::Owner::Identity))
            continue;
        if (vaultFilterIndex_ == 5 && !orphan)
            continue;

        const QString displayLabel = vaultEntryLabel(key);
        if (!query.isEmpty()
            && !displayLabel.contains(query, Qt::CaseInsensitive)
            && !key.contains(query, Qt::CaseInsensitive)) {
            continue;
        }

        auto *row = new QFrame(vaultEntriesContainer_);
        row->setProperty("role", "rowCard");
        auto *rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(14, 8, 8, 8);
        rowLayout->setSpacing(6);
        auto *label = new QLabel(displayLabel, row);
        label->setWordWrap(true);
        rowLayout->addWidget(label, 1);
        if (orphan) {
            auto *tag = chipLabel(QCoreApplication::translate("zetty", "孤儿"), row);
            rowLayout->addWidget(tag, 0, Qt::AlignVCenter);
        }

        auto *copy = new IconButton(IconType::Copy, IconButton::Variant::Normal,
                                    QSize(28, 28), row);
        copy->setToolTip(QCoreApplication::translate("zetty", "复制凭据到剪贴板"));
        copy->setAccessibleName(QCoreApplication::translate("zetty", "复制凭据"));
        connect(copy, &QAbstractButton::clicked, this, [this, key]() {
            if (!vault_ || !vault_->isUnlocked())
                return;
            SecretBuffer secretBuf;
            QString error;
            if (!vault_->readSecret(key, &secretBuf, &error)) {
                ZDialog::warning(this, QCoreApplication::translate("zetty", "读取失败"),
                                 error.isEmpty() ? QCoreApplication::translate("zetty", "无法解密此凭据。") : error);
                return;
            }
            const QByteArray digest = QCryptographicHash::hash(
                QByteArray::fromRawData(secretBuf.constData(), secretBuf.size()),
                QCryptographicHash::Sha256);
            QString secretText = QString::fromUtf8(secretBuf.constData(), secretBuf.size());
            StringCleanser textCleanser(&secretText);
            secretBuf.clear();
            if (QClipboard *clipboard = QGuiApplication::clipboard())
                clipboard->setText(secretText);
            const int clearSeconds = data_.vault.clipboardClearSeconds;
            if (clearSeconds > 0)
                scheduleSafeClipboardClear(digest, clearSeconds);
            if (vaultFeedbackLabel_) {
                vaultFeedbackLabel_->setText(
                    clearSeconds > 0
                        ? QCoreApplication::translate("zetty", "已复制“%1”，将在 %2 秒后自动清空剪贴板（若内容未被覆盖）。")
                              .arg(vaultEntryLabel(key))
                              .arg(clearSeconds)
                        : QCoreApplication::translate("zetty", "已复制“%1”。").arg(vaultEntryLabel(key)));
                vaultFeedbackLabel_->setVisible(true);
            }
        });
        rowLayout->addWidget(copy, 0, Qt::AlignVCenter);

        auto *remove = new IconButton(IconType::Trash, IconButton::Variant::Danger,
                                      QSize(28, 28), row);
        remove->setToolTip(QCoreApplication::translate("zetty", "删除此凭据"));
        remove->setAccessibleName(QCoreApplication::translate("zetty", "删除凭据"));
        connect(remove, &QAbstractButton::clicked, this, [this, key]() {
            QPointer<SettingsDialog> self(this);
            if (!self)
                return;
            QString baselineError;
            if (!self->prepareVaultMutation(&baselineError)) {
                ZDialog::warning(self.data(), QCoreApplication::translate("zetty", "保险库已发生变化"),
                                 baselineError);
                if (self)
                    self->rebuildVault();
                return;
            }
            if (!confirm(this, QCoreApplication::translate("zetty", "删除已保存的凭据"),
                         QCoreApplication::translate("zetty", "确定从密码保险库中删除“%1”吗？").arg(vaultEntryLabel(key)),
                         QCoreApplication::translate("zetty", "删除"))
                || !self) {
                return;
            }
            if (!self->prepareVaultMutation(&baselineError)) {
                ZDialog::warning(self.data(), QCoreApplication::translate("zetty", "保险库已发生变化"),
                                 baselineError);
                if (self)
                    self->rebuildVault();
                return;
            }
            QString error;
            if (!self->vault_->removeSecret(key, &error)) {
                if (!error.isEmpty())
                    ZDialog::warning(self.data(), QCoreApplication::translate("zetty", "删除失败"), error);
                if (!self)
                    return;
                self->rebuildVault();
                return;
            }
            if (self) {
                self->finishVaultMutation();
                self->rebuildVault();
            }
        });
        rowLayout->addWidget(remove, 0, Qt::AlignVCenter);
        vaultEntriesLayout_->addWidget(row);
        ++shown;
    }

    if (shown == 0) {
        vaultEntriesLayout_->addWidget(
            hintLabel(QCoreApplication::translate("zetty", "没有匹配的凭据条目。"), vaultEntriesContainer_));
    }
}

} // namespace zetty
