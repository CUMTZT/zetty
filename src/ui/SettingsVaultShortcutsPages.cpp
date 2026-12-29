#include "ui/SettingsDialog.h"
#include "ui/SettingsWidgets.h"

#include "core/CredentialVault.h"
#include "core/CredentialVaultKey.h"
#include "core/ShortcutModel.h"
#include "ui/Editors.h"
#include "ui/IconButton.h"
#include "ui/IconPainter.h"
#include "ui/ShortcutUtils.h"
#include "ui/Theme.h"

#include <QFrame>
#include <QHBoxLayout>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStyle>
#include <QVBoxLayout>
#include <QVariant>

namespace zerminal {

using namespace settings_ui;

QWidget *SettingsDialog::buildVaultPage()
{
    QVBoxLayout *layout = nullptr;
    QWidget *page = makePage(QStringLiteral("密码保险库"),
                             QStringLiteral("用主密码保护本机保存的 SSH 密码和私钥口令。主密码不会被保存。"),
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
        auto *reset = new QPushButton(QStringLiteral("恢复默认"), card);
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
        edit->setToolTip(conflict ? QStringLiteral("与“%1”冲突").arg(conflictTitle)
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
    QWidget *page = makePage(QStringLiteral("快捷键"),
                             QStringLiteral("点击快捷键输入框后按下新组合键；清空可恢复默认。Esc 取消当前输入。"),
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
        kind = QStringLiteral("密码");
        break;
    case CredentialVaultKey::Kind::Passphrase:
        kind = QStringLiteral("密钥口令");
        break;
    case CredentialVaultKey::Kind::SocksPassword:
        kind = QStringLiteral("SOCKS5 密码");
        break;
    case CredentialVaultKey::Kind::ProxyPassword:
        kind = QStringLiteral("代理密码");
        break;
    }
    switch (parts.owner) {
    case CredentialVaultKey::Owner::Profile:
        for (const SshProfile &profile : data_.profiles) {
            if (profile.id == parts.id) {
                return QStringLiteral("SSH 主机 · %1 · %2").arg(profile.name, kind);
            }
        }
        return QStringLiteral("SSH 主机 · （已删除的主机）· %1").arg(kind);
    case CredentialVaultKey::Owner::Jump:
        for (const JumpHost &jump : data_.jumpHosts) {
            if (jump.id == parts.id)
                return QStringLiteral("跳板机 · %1 · %2").arg(jump.name, kind);
        }
        return QStringLiteral("跳板机 · （已删除的跳板机）· %1").arg(kind);
    case CredentialVaultKey::Owner::Tunnel:
        for (const SshTunnel &tunnel : data_.tunnels) {
            if (tunnel.id == parts.id) {
                return QStringLiteral("隧道 · %1 · %2")
                    .arg(tunnel.name.isEmpty() ? tunnelTypeToString(tunnel.type)
                                               : tunnel.name,
                         kind);
            }
        }
        return QStringLiteral("隧道 · （已删除的隧道）· %1").arg(kind);
    }
    return key;
}

void SettingsDialog::rebuildVault()
{
    if (!vaultLayout_)
        return;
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
        !exists ? QStringLiteral("尚未创建密码保险库")
                : (unlocked ? QStringLiteral("保险库已解锁") : QStringLiteral("保险库已锁定")),
        statusCard);
    title->setFont(uiFont(16, QFont::DemiBold));
    layout->addWidget(title);
    const QString formatSummary = !unlocked
        ? QString()
        : (vault_->needsUpgrade()
               ? QStringLiteral("v%1 · PBKDF2-SHA256 + AES-256-GCM（建议升级到 v3）")
                     .arg(vault_->formatVersion())
               : QStringLiteral("v%1 · %2 + AES-256-GCM（信封加密 · 逐条目独立加密）")
                     .arg(vault_->formatVersion())
                     .arg(vault_->kdfName()));
    auto *description = new QLabel(
        !exists ? QStringLiteral("创建主密码后，可在内置 SSH 的密码输入提示中勾选“保存到密码保险库”。"
                                 "保险库文件位于本机，使用 scrypt + 逐条目 AES-256-GCM 信封加密。")
                : (unlocked ? QStringLiteral("解锁期间仅在内存保留数据密钥，凭据按需解密并立即擦除。格式：%1。")
                                  .arg(formatSummary)
                            : QStringLiteral("输入主密码解锁后，才能在内置 SSH 连接中自动使用已保存的凭据。")),
        statusCard);
    description->setWordWrap(true);
    layout->addWidget(description);
    auto *fileLabel = new QLabel(QStringLiteral("保险库文件：%1").arg(vault_->filePath()), statusCard);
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
        auto *create = new QPushButton(QStringLiteral("创建保险库"), buttons);
        create->setProperty("role", "primarySmall");
        create->setAutoDefault(false);
        connect(create, &QPushButton::clicked, this, [this]() {
            QPointer<SettingsDialog> self(this);
            if (!self)
                return;
            QString baselineError;
            if (!self->prepareVaultMutation(&baselineError)) {
                ZDialog::warning(self.data(), QStringLiteral("保险库已发生变化"), baselineError);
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
        auto *unlock = new QPushButton(QStringLiteral("解锁"), buttons);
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
            auto *upgrade = new QPushButton(QStringLiteral("升级到 v3"), buttons);
            upgrade->setProperty("role", "primarySmall");
            upgrade->setAutoDefault(false);
            connect(upgrade, &QPushButton::clicked, this, [this]() {
                QPointer<SettingsDialog> self(this);
                if (!self)
                    return;
                QString baselineError;
                if (!self->prepareVaultMutation(&baselineError)) {
                    ZDialog::warning(self.data(), QStringLiteral("保险库已发生变化"),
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
        auto *change = new QPushButton(QStringLiteral("修改主密码"), buttons);
        change->setProperty("role", "small");
        change->setAutoDefault(false);
        connect(change, &QPushButton::clicked, this, [this]() {
            QPointer<SettingsDialog> self(this);
            if (!self)
                return;
            QString baselineError;
            if (!self->prepareVaultMutation(&baselineError)) {
                ZDialog::warning(self.data(), QStringLiteral("保险库已发生变化"), baselineError);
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
        auto *lock = new QPushButton(QStringLiteral("立即锁定"), buttons);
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

    if (exists && unlocked) {
        vaultLayout_->addWidget(sectionLabel(QStringLiteral("已保存的凭据"), vaultContainer_));
        QStringList keys = vault_->keys();
        keys.sort(Qt::CaseInsensitive);
        if (keys.isEmpty()) {
            vaultLayout_->addWidget(hintLabel(
                QStringLiteral("保险库为空。连接内置 SSH 主机或跳板机、或启动需要认证的 SOCKS5 隧道时，"
                               "在凭据提示中勾选“保存到密码保险库”即可添加。"),
                vaultContainer_));
        } else {
            vaultLayout_->addWidget(hintLabel(
                QStringLiteral("以下仅显示凭据条目，不显示密码或口令明文。"), vaultContainer_));
            for (const QString &key : keys) {
                auto *row = new QFrame(vaultContainer_);
                row->setProperty("role", "rowCard");
                auto *rowLayout = new QHBoxLayout(row);
                rowLayout->setContentsMargins(14, 8, 8, 8);
                rowLayout->setSpacing(8);
                auto *label = new QLabel(vaultEntryLabel(key), row);
                label->setWordWrap(true);
                rowLayout->addWidget(label, 1);
                auto *remove = new IconButton(IconType::Trash, IconButton::Variant::Danger,
                                              QSize(28, 28), row);
                remove->setToolTip(QStringLiteral("删除此凭据"));
                remove->setAccessibleName(QStringLiteral("删除凭据"));
                connect(remove, &QAbstractButton::clicked, this, [this, key]() {
                    QPointer<SettingsDialog> self(this);
                    if (!self)
                        return;
                    QString baselineError;
                    if (!self->prepareVaultMutation(&baselineError)) {
                        ZDialog::warning(self.data(), QStringLiteral("保险库已发生变化"),
                                         baselineError);
                        if (self)
                            self->rebuildVault();
                        return;
                    }
                    if (!confirm(this, QStringLiteral("删除已保存的凭据"),
                                 QStringLiteral("确定从密码保险库中删除“%1”吗？").arg(vaultEntryLabel(key)),
                                 QStringLiteral("删除"))
                        || !self) {
                        return;
                    }
                    if (!self->prepareVaultMutation(&baselineError)) {
                        ZDialog::warning(self.data(), QStringLiteral("保险库已发生变化"),
                                         baselineError);
                        if (self)
                            self->rebuildVault();
                        return;
                    }
                    QString error;
                    if (!self->vault_->removeSecret(key, &error)) {
                        if (!error.isEmpty())
                            ZDialog::warning(self.data(), QStringLiteral("删除失败"), error);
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
                vaultLayout_->addWidget(row);
            }
        }
    } else if (exists) {
        vaultLayout_->addWidget(hintLabel(
            QStringLiteral("解锁后可查看和管理已保存的凭据条目（不会显示明文）。"), vaultContainer_));
    }
}

} // namespace zerminal
