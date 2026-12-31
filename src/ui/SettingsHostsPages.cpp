#include "ui/SettingsDialog.h"
#include "ui/SettingsWidgets.h"

#include "core/ConfigStore.h"
#include "core/SshConfigImport.h"
#include "core/SshConnectionTester.h"
#include "core/SshTunnelManager.h"
#include "ui/Editors.h"
#include "ui/IconButton.h"
#include "ui/IconPainter.h"
#include "ui/Theme.h"

#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
#include <QVariant>
#include <QCoreApplication>

namespace zetty {

using namespace settings_ui;

QWidget *SettingsDialog::buildHostsPage()
{
    QVBoxLayout *layout = nullptr;
    QWidget *page = makePage(QCoreApplication::translate("zetty", "SSH 主机"),
                             QCoreApplication::translate("zetty", "管理连接方式、登录账号和跳板路径。"),
                             &layout);
    auto *actions = new QWidget(page);
    auto *actionsLayout = new QHBoxLayout(actions);
    actionsLayout->setContentsMargins(0, 0, 0, 0);
    actionsLayout->addStretch(1);
    auto *import = new QPushButton(QCoreApplication::translate("zetty", "从 SSH 配置导入…"), actions);
    import->setObjectName(QStringLiteral("importSshConfigButton"));
    import->setProperty("role", "small");
    import->setAutoDefault(false);
    actionsLayout->addWidget(import);
    connect(import, &QPushButton::clicked, this, &SettingsDialog::importProfiles);
    auto *add = new QPushButton(QCoreApplication::translate("zetty", "新建 SSH 主机"), actions);
    add->setProperty("role", "primarySmall");
    add->setAutoDefault(false);
    actionsLayout->addWidget(add);
    connect(add, &QPushButton::clicked, this, &SettingsDialog::addProfile);
    layout->addWidget(actions);
    hostsContainer_ = new QWidget(page);
    hostsLayout_ = new QVBoxLayout(hostsContainer_);
    hostsLayout_->setContentsMargins(0, 0, 0, 0);
    hostsLayout_->setSpacing(8);
    layout->addWidget(hostsContainer_);
    layout->addStretch(1);
    return page;
}

QWidget *SettingsDialog::buildJumpsPage()
{
    QVBoxLayout *layout = nullptr;
    QWidget *page = makePage(QCoreApplication::translate("zetty", "跳板机"),
                             QCoreApplication::translate("zetty", "可在多个 SSH 主机中复用跳板机，并按顺序连接。"),
                             &layout);
    auto *actions = new QWidget(page);
    auto *actionsLayout = new QHBoxLayout(actions);
    actionsLayout->setContentsMargins(0, 0, 0, 0);
    actionsLayout->addStretch(1);
    auto *add = new QPushButton(QCoreApplication::translate("zetty", "新建跳板机"), actions);
    add->setProperty("role", "primarySmall");
    add->setAutoDefault(false);
    actionsLayout->addWidget(add);
    connect(add, &QPushButton::clicked, this, &SettingsDialog::addJumpHost);
    layout->addWidget(actions);
    jumpsContainer_ = new QWidget(page);
    jumpsLayout_ = new QVBoxLayout(jumpsContainer_);
    jumpsLayout_->setContentsMargins(0, 0, 0, 0);
    jumpsLayout_->setSpacing(8);
    layout->addWidget(jumpsContainer_);
    layout->addStretch(1);
    return page;
}


QWidget *SettingsDialog::makeHostRow(int index)
{
    if (index < 0 || index >= data_.profiles.size())
        return nullptr;
    const SshProfile &profile = data_.profiles.at(index);
    auto *row = new QFrame(hostsContainer_);
    row->setProperty("role", "rowCard");
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(14, 10, 8, 10);
    layout->setSpacing(12);
    auto *icon = new QLabel(row);
    icon->setPixmap(makeIcon(IconType::Server, theme().textSecondary, 20).pixmap(20));
    layout->addWidget(icon);
    auto *textLayout = new QVBoxLayout;
    textLayout->setContentsMargins(0, 0, 0, 0);
    textLayout->setSpacing(2);
    auto *name = new QLabel(profile.name, row);
    name->setFont(uiFont(13, QFont::DemiBold));
    name->setWordWrap(true);
    QString address = profile.user.isEmpty() ? profile.host
                                             : profile.user + QLatin1Char('@') + profile.host;
    if (profile.port != 22)
        address += QLatin1Char(':') + QString::number(profile.port);
    auto *subtitle = new QLabel(
        QStringLiteral("%1  ·  %2").arg(
            profile.backend == SshBackend::Builtin
                ? QCoreApplication::translate("zetty", "内置 SSH") : QStringLiteral("OpenSSH"),
            address),
        row);
    subtitle->setProperty("role", "hint");
    subtitle->setWordWrap(true);
    textLayout->addWidget(name);
    textLayout->addWidget(subtitle);
    layout->addLayout(textLayout, 1);

    if (!profile.group.trimmed().isEmpty()) {
        QLabel *chip = chipLabel(profile.group.trimmed(), row);
        layout->addWidget(chip, 0, Qt::AlignVCenter);
    }
    if (!profile.jumpHostIds.isEmpty()) {
        QLabel *chip = chipLabel(QCoreApplication::translate("zetty", "跳板 ×%1").arg(profile.jumpHostIds.size()), row);
        layout->addWidget(chip, 0, Qt::AlignVCenter);
    }
    auto *test = new QPushButton(QCoreApplication::translate("zetty", "测试"), row);
    test->setObjectName(QStringLiteral("connectionTestButton"));
    test->setProperty("role", "small");
    test->setAutoDefault(false);
    test->setMinimumWidth(58);
    test->setToolTip(QCoreApplication::translate("zetty", "测试 SSH 连接（包含跳板链）"));
    test->setAccessibleName(QCoreApplication::translate("zetty", "测试连接"));
    test->setEnabled(!connectionTester_ || !connectionTester_->isRunning());
    connect(test, &QPushButton::clicked, this,
            [this, index, test]() { startConnectionTest(test, index, false); });
    layout->addWidget(test, 0, Qt::AlignVCenter);
    auto *edit = new IconButton(IconType::Edit, IconButton::Variant::Normal, QSize(28, 28), row);
    edit->setToolTip(QCoreApplication::translate("zetty", "编辑 SSH 主机"));
    edit->setAccessibleName(QCoreApplication::translate("zetty", "编辑"));
    connect(edit, &QAbstractButton::clicked, this, [this, index]() { editProfile(index); });
    layout->addWidget(edit, 0, Qt::AlignVCenter);
    auto *remove = new IconButton(IconType::Trash, IconButton::Variant::Danger, QSize(28, 28), row);
    remove->setToolTip(QCoreApplication::translate("zetty", "删除 SSH 主机"));
    remove->setAccessibleName(QCoreApplication::translate("zetty", "删除"));
    connect(remove, &QAbstractButton::clicked, this, [this, index]() { deleteProfile(index); });
    layout->addWidget(remove, 0, Qt::AlignVCenter);
    return row;
}

QWidget *SettingsDialog::makeJumpRow(int index)
{
    if (index < 0 || index >= data_.jumpHosts.size())
        return nullptr;
    const JumpHost &jump = data_.jumpHosts.at(index);
    auto *row = new QFrame(jumpsContainer_);
    row->setProperty("role", "rowCard");
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(14, 10, 8, 10);
    layout->setSpacing(12);
    auto *icon = new QLabel(row);
    icon->setPixmap(makeIcon(IconType::Shield, theme().textSecondary, 20).pixmap(20));
    layout->addWidget(icon);
    auto *textLayout = new QVBoxLayout;
    textLayout->setContentsMargins(0, 0, 0, 0);
    textLayout->setSpacing(2);
    auto *name = new QLabel(jump.name, row);
    name->setFont(uiFont(13, QFont::DemiBold));
    name->setWordWrap(true);
    QString address = jump.user.isEmpty() ? jump.host
                                          : jump.user + QLatin1Char('@') + jump.host;
    if (jump.port != 22)
        address += QLatin1Char(':') + QString::number(jump.port);
    auto *subtitle = new QLabel(address, row);
    subtitle->setProperty("role", "hint");
    subtitle->setWordWrap(true);
    textLayout->addWidget(name);
    textLayout->addWidget(subtitle);
    layout->addLayout(textLayout, 1);

    int usedBy = 0;
    for (const SshProfile &profile : data_.profiles) {
        if (profile.jumpHostIds.contains(jump.id))
            ++usedBy;
    }
    layout->addWidget(chipLabel(authDisplayName(jump.authMethod), row), 0, Qt::AlignVCenter);
    if (usedBy > 0)
        layout->addWidget(chipLabel(QCoreApplication::translate("zetty", "用于 %1 台主机").arg(usedBy), row), 0,
                          Qt::AlignVCenter);
    auto *test = new QPushButton(QCoreApplication::translate("zetty", "测试"), row);
    test->setObjectName(QStringLiteral("connectionTestButton"));
    test->setProperty("role", "small");
    test->setAutoDefault(false);
    test->setMinimumWidth(58);
    test->setToolTip(QCoreApplication::translate("zetty", "测试跳板机连接"));
    test->setAccessibleName(QCoreApplication::translate("zetty", "测试连接"));
    test->setEnabled(!connectionTester_ || !connectionTester_->isRunning());
    connect(test, &QPushButton::clicked, this,
            [this, index, test]() { startConnectionTest(test, index, true); });
    layout->addWidget(test, 0, Qt::AlignVCenter);
    auto *edit = new IconButton(IconType::Edit, IconButton::Variant::Normal, QSize(28, 28), row);
    edit->setToolTip(QCoreApplication::translate("zetty", "编辑跳板机"));
    edit->setAccessibleName(QCoreApplication::translate("zetty", "编辑"));
    connect(edit, &QAbstractButton::clicked, this, [this, index]() { editJumpHost(index); });
    layout->addWidget(edit, 0, Qt::AlignVCenter);
    auto *remove = new IconButton(IconType::Trash, IconButton::Variant::Danger, QSize(28, 28), row);
    remove->setToolTip(QCoreApplication::translate("zetty", "删除跳板机"));
    remove->setAccessibleName(QCoreApplication::translate("zetty", "删除"));
    connect(remove, &QAbstractButton::clicked, this, [this, index]() { deleteJumpHost(index); });
    layout->addWidget(remove, 0, Qt::AlignVCenter);
    return row;
}

void SettingsDialog::startConnectionTest(QPushButton *button, int index, bool jumpHost)
{
    if (!connectionTester_ || connectionTester_->isRunning() || !button)
        return;
    if (jumpHost) {
        if (index < 0 || index >= data_.jumpHosts.size())
            return;
    } else if (index < 0 || index >= data_.profiles.size()) {
        return;
    }

    for (QPushButton *candidate :
         findChildren<QPushButton *>(QStringLiteral("connectionTestButton"))) {
        candidate->setEnabled(false);
    }
    button->setText(QCoreApplication::translate("zetty", "测试中…"));

    if (jumpHost)
        connectionTester_->testJumpHost(data_.jumpHosts.at(index), data_, promptHandler_);
    else
        connectionTester_->testProfile(data_.profiles.at(index), data_, promptHandler_);
}

void SettingsDialog::rebuildHosts()
{
    if (!hostsLayout_)
        return;
    clearLayout(hostsLayout_);
    if (data_.profiles.isEmpty()) {
        hostsLayout_->addWidget(hintLabel(
            QCoreApplication::translate("zetty", "尚未配置 SSH 主机。点击上方“新建 SSH 主机”创建第一个连接。"),
            hostsContainer_));
        return;
    }
    for (int i = 0; i < data_.profiles.size(); ++i) {
        if (QWidget *row = makeHostRow(i))
            hostsLayout_->addWidget(row);
    }
}

void SettingsDialog::rebuildJumps()
{
    if (!jumpsLayout_)
        return;
    clearLayout(jumpsLayout_);
    if (data_.jumpHosts.isEmpty()) {
        jumpsLayout_->addWidget(hintLabel(
            QCoreApplication::translate("zetty", "尚未配置跳板机。点击上方“新建跳板机”添加堡垒机，然后在 SSH 主机中按顺序选择。"),
            jumpsContainer_));
        return;
    }
    for (int i = 0; i < data_.jumpHosts.size(); ++i) {
        if (QWidget *row = makeJumpRow(i))
            jumpsLayout_->addWidget(row);
    }
}


void SettingsDialog::addProfile()
{
    SshProfile fresh;
    QPointer<SettingsDialog> self(this);
    ProfileEditorDialog dialog(fresh, data_.jumpHosts,
                               ConfigStore::profileGroupNames(data_.profiles),
                               nullptr, data_.credentialIdentities);
    dialog.setCenterAnchor(this);
    if (dialog.exec() != QDialog::Accepted || !self)
        return;
    SshProfile profile = dialog.profile();
    if (profile.id.isEmpty())
        profile.id = ConfigStore::newId();
    data_.profiles.append(profile);
    ConfigStore::normalize(&data_);
    rebuildHosts();
    rebuildJumps();
    rebuildVault();
}

void SettingsDialog::importProfiles()
{
    const SshConfigImportResult result = discoverSshConfigAliases();
    if (!result.ok) {
        ZDialog::warning(this, QCoreApplication::translate("zetty", "无法读取 SSH 配置"), result.error);
        return;
    }

    QVector<SshConfigAliasInfo> available;
    for (const SshConfigAliasInfo &alias : result.aliases) {
        bool exists = false;
        for (const SshProfile &profile : data_.profiles) {
            if (profile.host.compare(alias.alias, Qt::CaseInsensitive) == 0
                || profile.name.compare(alias.alias, Qt::CaseInsensitive) == 0) {
                exists = true;
                break;
            }
        }
        if (!exists)
            available.append(alias);
    }
    if (available.isEmpty()) {
        if (result.aliases.isEmpty()) {
            ZDialog::information(this, QCoreApplication::translate("zetty", "从 SSH 配置导入"),
                                 QCoreApplication::translate("zetty", "没有在这份 SSH 配置中找到可导入的 Host 别名。"));
        } else {
            ZDialog::information(
                this, QCoreApplication::translate("zetty", "从 SSH 配置导入"),
                QCoreApplication::translate("zetty", "发现 %1 个 Host 别名，但都已存在于 SSH 主机列表中。")
                    .arg(result.aliases.size()));
        }
        return;
    }

    QPointer<SettingsDialog> self(this);
    SshConfigImportDialog dialog(available, result.files);
    dialog.setCenterAnchor(this);
    if (dialog.exec() != QDialog::Accepted || !self)
        return;
    const QStringList selected = dialog.selectedAliases();
    if (selected.isEmpty())
        return;
    for (const QString &alias : selected) {
        SshProfile profile;
        profile.id = ConfigStore::newId();
        profile.name = alias;
        profile.group = QCoreApplication::translate("zetty", "SSH 配置");
        profile.host = alias;
        profile.backend = SshBackend::OpenSsh;
        profile.authMethod = SshAuthMethod::Auto;
        data_.profiles.append(profile);
    }
    ConfigStore::normalize(&data_);
    rebuildHosts();
    rebuildJumps();
    rebuildVault();
}

void SettingsDialog::editProfile(int index)
{
    if (index < 0 || index >= data_.profiles.size())
        return;
    QPointer<SettingsDialog> self(this);
    const QString profileId = data_.profiles.at(index).id;
    ProfileEditorDialog dialog(data_.profiles.at(index), data_.jumpHosts,
                               ConfigStore::profileGroupNames(data_.profiles),
                               nullptr, data_.credentialIdentities);
    dialog.setCenterAnchor(this);
    if (dialog.exec() != QDialog::Accepted || !self)
        return;
    int currentIndex = -1;
    for (int i = 0; i < data_.profiles.size(); ++i) {
        if (data_.profiles.at(i).id == profileId) {
            currentIndex = i;
            break;
        }
    }
    if (currentIndex < 0)
        return;
    data_.profiles[currentIndex] = dialog.profile();
    ConfigStore::normalize(&data_);
    rebuildHosts();
    rebuildJumps();
    rebuildVault();
}

void SettingsDialog::deleteProfile(int index)
{
    if (index < 0 || index >= data_.profiles.size())
        return;
    const SshProfile profile = data_.profiles.at(index);
    int referencedTunnels = 0;
    int activeTunnels = 0;
    for (const SshTunnel &tunnel : data_.tunnels) {
        if (tunnel.profileId != profile.id)
            continue;
        ++referencedTunnels;
        if (tunnelManager_ && tunnelManager_->isActive(tunnel.id))
            ++activeTunnels;
    }
    QString text;
    if (referencedTunnels > 0) {
        text = QCoreApplication::translate("zetty",
            "SSH 主机“%1”正被 %2 条 SSH 隧道引用。删除主机会同时删除这些隧道%3；"
            "已经打开的会话不会立即断开，但重启后将不再恢复该主机的窗格。是否继续？")
                   .arg(profile.name)
                   .arg(referencedTunnels)
                   .arg(activeTunnels > 0
                            ? QCoreApplication::translate("zetty", "，其中 %1 条正在运行的隧道将在保存后停止")
                                  .arg(activeTunnels)
                            : QString());
    } else {
        text = QCoreApplication::translate("zetty",
            "确定删除 SSH 主机“%1”吗？已经打开的会话不会立即断开，但重启后将不再恢复该主机的窗格。")
                   .arg(profile.name);
    }
    QPointer<SettingsDialog> self(this);
    if (!confirm(this, QCoreApplication::translate("zetty", "删除 SSH 主机"), text, QCoreApplication::translate("zetty", "删除"))
        || !self) {
        return;
    }
    int currentIndex = -1;
    for (int i = 0; i < data_.profiles.size(); ++i) {
        if (data_.profiles.at(i).id == profile.id) {
            currentIndex = i;
            break;
        }
    }
    if (currentIndex < 0)
        return;
    data_.profiles.removeAt(currentIndex);
    for (int i = data_.tunnels.size() - 1; i >= 0; --i) {
        if (data_.tunnels.at(i).profileId == profile.id)
            data_.tunnels.removeAt(i);
    }
    ConfigStore::normalize(&data_);
    rebuildHosts();
    rebuildJumps();
    rebuildVault();
}

void SettingsDialog::addJumpHost()
{
    JumpHost fresh;
    QPointer<SettingsDialog> self(this);
    JumpHostEditorDialog dialog(fresh, nullptr, data_.credentialIdentities);
    dialog.setCenterAnchor(this);
    if (dialog.exec() != QDialog::Accepted || !self)
        return;
    JumpHost jump = dialog.jumpHost();
    if (jump.id.isEmpty())
        jump.id = ConfigStore::newId();
    data_.jumpHosts.append(jump);
    ConfigStore::normalize(&data_);
    rebuildHosts();
    rebuildJumps();
    rebuildVault();
}

void SettingsDialog::editJumpHost(int index)
{
    if (index < 0 || index >= data_.jumpHosts.size())
        return;
    QPointer<SettingsDialog> self(this);
    const QString jumpId = data_.jumpHosts.at(index).id;
    JumpHostEditorDialog dialog(data_.jumpHosts.at(index), nullptr,
                                data_.credentialIdentities);
    dialog.setCenterAnchor(this);
    if (dialog.exec() != QDialog::Accepted || !self)
        return;
    int currentIndex = -1;
    for (int i = 0; i < data_.jumpHosts.size(); ++i) {
        if (data_.jumpHosts.at(i).id == jumpId) {
            currentIndex = i;
            break;
        }
    }
    if (currentIndex < 0)
        return;
    data_.jumpHosts[currentIndex] = dialog.jumpHost();
    ConfigStore::normalize(&data_);
    rebuildHosts();
    rebuildJumps();
    rebuildVault();
}

void SettingsDialog::deleteJumpHost(int index)
{
    if (index < 0 || index >= data_.jumpHosts.size())
        return;
    const JumpHost jump = data_.jumpHosts.at(index);
    int usedBy = 0;
    for (const SshProfile &profile : data_.profiles) {
        if (profile.jumpHostIds.contains(jump.id))
            ++usedBy;
    }
    const QString text = usedBy > 0
        ? QCoreApplication::translate("zetty", "跳板机“%1”正被 %2 个 SSH 主机使用。删除后会同时从这些主机的跳板链中移除，是否继续？")
              .arg(jump.name).arg(usedBy)
        : QCoreApplication::translate("zetty", "确定删除跳板机“%1”吗？").arg(jump.name);
    QPointer<SettingsDialog> self(this);
    if (!confirm(this, QCoreApplication::translate("zetty", "删除跳板机"), text, QCoreApplication::translate("zetty", "删除"))
        || !self) {
        return;
    }
    int currentIndex = -1;
    for (int i = 0; i < data_.jumpHosts.size(); ++i) {
        if (data_.jumpHosts.at(i).id == jump.id) {
            currentIndex = i;
            break;
        }
    }
    if (currentIndex < 0)
        return;
    data_.jumpHosts.removeAt(currentIndex);
    for (SshProfile &profile : data_.profiles)
        profile.jumpHostIds.removeAll(jump.id);
    ConfigStore::normalize(&data_);
    rebuildHosts();
    rebuildJumps();
    rebuildVault();
}

} // namespace zetty
