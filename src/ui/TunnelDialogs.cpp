#include "ui/TunnelDialogs.h"

#include "app/ConfigRepository.h"
#include "core/ConfigStore.h"
#include "core/SshTunnelManager.h"
#include "core/SshValidation.h"
#include "ui/IconButton.h"
#include "ui/IconPainter.h"
#include "ui/Theme.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFrame>
#include <QFontMetrics>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QVBoxLayout>
#include <QCoreApplication>

namespace zetty {

namespace {

QString bracketedHost(const QString &host)
{
    if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('[')))
        return QStringLiteral("[%1]").arg(host);
    return host;
}

QString listenText(const SshTunnel &tunnel)
{
    QString text;
    if (!tunnel.listenAddress.isEmpty())
        text = bracketedHost(tunnel.listenAddress) + QLatin1Char(':');
    text += QString::number(tunnel.listenPort);
    return text;
}

QString tunnelSummary(const SshTunnel &tunnel)
{
    if (tunnel.type == TunnelType::Dynamic)
        return QCoreApplication::translate("zetty", "动态 SOCKS %1").arg(listenText(tunnel));
    const QString target = bracketedHost(tunnel.targetHost) + QLatin1Char(':')
        + QString::number(tunnel.targetPort);
    if (tunnel.type == TunnelType::Remote)
        return QCoreApplication::translate("zetty", "远程 %1 → %2").arg(listenText(tunnel), target);
    return QCoreApplication::translate("zetty", "本地 %1 → %2").arg(listenText(tunnel), target);
}

QString defaultTunnelName(const SshTunnel &tunnel)
{
    if (tunnel.type == TunnelType::Dynamic)
        return QStringLiteral("SOCKS %1").arg(tunnel.listenPort);
    if (tunnel.type == TunnelType::Remote)
        return QCoreApplication::translate("zetty", "远程转发 %1").arg(tunnel.listenPort);
    return QCoreApplication::translate("zetty", "本地转发 %1").arg(tunnel.listenPort);
}

QLabel *fieldLabel(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setProperty("role", "fieldLabel");
    return label;
}

QLabel *hintLabel(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setProperty("role", "hint");
    label->setWordWrap(true);
    return label;
}

void clearLayout(QVBoxLayout *layout)
{
    if (!layout)
        return;
    while (QLayoutItem *item = layout->takeAt(0)) {
        if (QWidget *widget = item->widget()) {
            widget->hide();
            widget->deleteLater();
        }
        delete item;
    }
}

} // namespace

TunnelEditorDialog::TunnelEditorDialog(const SshTunnel &tunnel,
                                       const QVector<SshProfile> &profiles,
                                       QWidget *parent)
    : ZDialog(tunnel.id.isEmpty() ? QCoreApplication::translate("zetty", "新建 SSH 隧道")
                                  : QCoreApplication::translate("zetty", "编辑 SSH 隧道"),
              parent)
    , result_(tunnel)
{
    setObjectName(QStringLiteral("tunnelEditorDialog"));
    setFixedWidth(560);

    auto *formWidget = new QWidget(this);
    auto *form = new QGridLayout(formWidget);
    form->setContentsMargins(0, 0, 0, 0);
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(10);
    int row = 0;

    nameEdit_ = new QLineEdit(formWidget);
    nameEdit_->setObjectName(QStringLiteral("tunnelNameEdit"));
    nameEdit_->setMaxLength(64);
    nameEdit_->setText(tunnel.name);
    nameEdit_->setPlaceholderText(QCoreApplication::translate("zetty", "留空自动生成"));
    {
        QLabel *label = fieldLabel(QCoreApplication::translate("zetty", "名称"), formWidget);
        label->setBuddy(nameEdit_);
        form->addWidget(label, row, 0, Qt::AlignLeft | Qt::AlignVCenter);
        form->addWidget(nameEdit_, row++, 1);
    }

    profileCombo_ = new QComboBox(formWidget);
    profileCombo_->setObjectName(QStringLiteral("tunnelProfileCombo"));
    int selectedProfile = -1;
    for (const SshProfile &profile : profiles) {
        QString label = profile.name == profile.host
            ? profile.name
            : QStringLiteral("%1 — %2").arg(profile.name, profile.host);
        if (profile.backend == SshBackend::Builtin)
            label += QCoreApplication::translate("zetty", "（内置 SSH）");
        profileCombo_->addItem(label, profile.id);
        profileCombo_->setItemData(profileCombo_->count() - 1,
                                   sshBackendToString(profile.backend),
                                   Qt::UserRole + 1);
        if (profile.id == tunnel.profileId)
            selectedProfile = profileCombo_->count() - 1;
    }
    if (profileCombo_->count() == 0) {
        profileCombo_->addItem(QCoreApplication::translate("zetty", "没有可用的 SSH 主机"), QString());
        profileCombo_->setEnabled(false);
    } else if (selectedProfile >= 0) {
        profileCombo_->setCurrentIndex(selectedProfile);
    }
    {
        QLabel *label = fieldLabel(QCoreApplication::translate("zetty", "SSH 主机"), formWidget);
        label->setBuddy(profileCombo_);
        form->addWidget(label, row, 0, Qt::AlignLeft | Qt::AlignVCenter);
        form->addWidget(profileCombo_, row++, 1);
    }

    typeCombo_ = new QComboBox(formWidget);
    typeCombo_->setObjectName(QStringLiteral("tunnelTypeCombo"));
    typeCombo_->addItem(QCoreApplication::translate("zetty", "本地转发（-L）"),
                        tunnelTypeToString(TunnelType::Local));
    typeCombo_->addItem(QCoreApplication::translate("zetty", "远程转发（-R）"),
                        tunnelTypeToString(TunnelType::Remote));
    typeCombo_->addItem(QCoreApplication::translate("zetty", "动态 SOCKS（-D）"),
                        tunnelTypeToString(TunnelType::Dynamic));
    const int typeIndex = typeCombo_->findData(tunnelTypeToString(tunnel.type));
    typeCombo_->setCurrentIndex(typeIndex >= 0 ? typeIndex : 0);
    {
        QLabel *label = fieldLabel(QCoreApplication::translate("zetty", "类型"), formWidget);
        label->setBuddy(typeCombo_);
        form->addWidget(label, row, 0, Qt::AlignLeft | Qt::AlignVCenter);
        form->addWidget(typeCombo_, row++, 1);
    }

    listenAddressLabel_ = fieldLabel(QCoreApplication::translate("zetty", "监听地址"), formWidget);
    listenAddressEdit_ = new QLineEdit(formWidget);
    listenAddressEdit_->setObjectName(QStringLiteral("tunnelListenAddressEdit"));
    listenAddressEdit_->setText(tunnel.listenAddress);
    listenAddressEdit_->setPlaceholderText(
        QCoreApplication::translate("zetty", "留空使用默认绑定地址（通常为 127.0.0.1）"));
    listenAddressLabel_->setBuddy(listenAddressEdit_);
    form->addWidget(listenAddressLabel_, row, 0, Qt::AlignLeft | Qt::AlignVCenter);
    form->addWidget(listenAddressEdit_, row++, 1);

    listenPortLabel_ = fieldLabel(QCoreApplication::translate("zetty", "监听端口"), formWidget);
    listenPortSpin_ = new QSpinBox(formWidget);
    listenPortSpin_->setObjectName(QStringLiteral("tunnelListenPortSpin"));
    listenPortSpin_->setRange(1, 65535);
    listenPortSpin_->setValue(tunnel.listenPort > 0 ? tunnel.listenPort : 8080);
    listenPortLabel_->setBuddy(listenPortSpin_);
    form->addWidget(listenPortLabel_, row, 0, Qt::AlignLeft | Qt::AlignVCenter);
    form->addWidget(listenPortSpin_, row++, 1);

    targetHostLabel_ = fieldLabel(QCoreApplication::translate("zetty", "目标主机"), formWidget);
    targetHostEdit_ = new QLineEdit(formWidget);
    targetHostEdit_->setObjectName(QStringLiteral("tunnelTargetHostEdit"));
    QString targetHost = tunnel.targetHost;
    if (tunnel.id.isEmpty() && targetHost.trimmed().isEmpty())
        targetHost = QStringLiteral("127.0.0.1");
    targetHostEdit_->setText(targetHost);
    targetHostEdit_->setPlaceholderText(QCoreApplication::translate("zetty", "例如 127.0.0.1 或 db.internal"));
    targetHostLabel_->setBuddy(targetHostEdit_);
    form->addWidget(targetHostLabel_, row, 0, Qt::AlignLeft | Qt::AlignVCenter);
    form->addWidget(targetHostEdit_, row++, 1);

    targetPortLabel_ = fieldLabel(QCoreApplication::translate("zetty", "目标端口"), formWidget);
    targetPortSpin_ = new QSpinBox(formWidget);
    targetPortSpin_->setObjectName(QStringLiteral("tunnelTargetPortSpin"));
    targetPortSpin_->setRange(1, 65535);
    targetPortSpin_->setValue(tunnel.targetPort > 0 ? tunnel.targetPort : 80);
    targetPortLabel_->setBuddy(targetPortSpin_);
    form->addWidget(targetPortLabel_, row, 0, Qt::AlignLeft | Qt::AlignVCenter);
    form->addWidget(targetPortSpin_, row++, 1);

    socksAuthCheck_ = new QCheckBox(QCoreApplication::translate("zetty", "使用 SOCKS5 用户名/密码认证"), formWidget);
    socksAuthCheck_->setObjectName(QStringLiteral("tunnelSocksAuthCheck"));
    socksAuthCheck_->setChecked(!tunnel.socksUsername.trimmed().isEmpty());
    socksAuthCheck_->setToolTip(
        QCoreApplication::translate("zetty", "仅支持内置 SSH 动态隧道；密码在启动时输入，可选择保存到密码保险库。"));
    form->addWidget(socksAuthCheck_, row++, 0, 1, 2);

    socksAuthHint_ = hintLabel(
        QCoreApplication::translate("zetty", "仅内置 SSH 隧道支持 SOCKS5 用户名/密码认证；密码在启动时输入，"
                       "可选择保存到密码保险库。"),
        formWidget);
    socksAuthHint_->setObjectName(QStringLiteral("tunnelSocksAuthHint"));
    form->addWidget(socksAuthHint_, row++, 0, 1, 2);

    socksUsernameLabel_ = fieldLabel(QCoreApplication::translate("zetty", "SOCKS5 用户名"), formWidget);
    socksUsernameEdit_ = new QLineEdit(formWidget);
    socksUsernameEdit_->setObjectName(QStringLiteral("tunnelSocksUsernameEdit"));
    socksUsernameEdit_->setMaxLength(255);
    socksUsernameEdit_->setText(tunnel.socksUsername);
    socksUsernameLabel_->setBuddy(socksUsernameEdit_);
    form->addWidget(socksUsernameLabel_, row, 0, Qt::AlignLeft | Qt::AlignVCenter);
    form->addWidget(socksUsernameEdit_, row++, 1);

    autoStartCheck_ = new QCheckBox(QCoreApplication::translate("zetty", "启动应用时自动启动此隧道"), formWidget);
    autoStartCheck_->setObjectName(QStringLiteral("tunnelAutoStartCheck"));
    autoStartCheck_->setChecked(tunnel.autoStart);
    autoStartCheck_->setToolTip(
        QCoreApplication::translate("zetty", "应用启动后尝试启动；内置 SSH 会按需弹出认证提示。"));
    form->addWidget(autoStartCheck_, row++, 0, 1, 2);

    error_ = new QLabel(formWidget);
    error_->setObjectName(QStringLiteral("tunnelEditorError"));
    error_->setProperty("role", QStringLiteral("danger"));
    error_->setWordWrap(true);
    error_->hide();
    form->addWidget(error_, row++, 0, 1, 2);

    bodyLayout()->addWidget(formWidget);
    bodyLayout()->addStretch(1);
    QPushButton *primary = nullptr;
    {
        auto *cancel = new QPushButton(QCoreApplication::translate("zetty", "取消"), this);
        cancel->setProperty("role", QStringLiteral("ghost"));
        cancel->setAutoDefault(false);
        primary = new QPushButton(QCoreApplication::translate("zetty", "保存"), this);
        primary->setProperty("role", QStringLiteral("primary"));
        primary->setDefault(true);
        footerLayout()->addStretch(1);
        footerLayout()->addWidget(cancel);
        footerLayout()->addWidget(primary);
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    }
    connect(primary, &QPushButton::clicked, this, &TunnelEditorDialog::submit);
    connect(typeCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) {
                updateTypeUi();
                error_->hide();
            });
    connect(profileCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) {
                updateTypeUi();
                error_->hide();
            });
    connect(socksAuthCheck_, &QCheckBox::toggled, this, [this]() {
        updateTypeUi();
        error_->hide();
    });
    connect(listenAddressEdit_, &QLineEdit::textChanged, this, [this]() { error_->hide(); });
    connect(targetHostEdit_, &QLineEdit::textChanged, this, [this]() { error_->hide(); });
    if (tunnel.profileId.trimmed().isEmpty())
        profileCombo_->setCurrentIndex(profileCombo_->count() > 0 ? 0 : -1);
    if (!tunnel.profileId.trimmed().isEmpty() && selectedProfile < 0) {
        error_->setText(QCoreApplication::translate("zetty", "原 SSH 主机不存在，请重新选择。"));
        error_->show();
    }
    updateTypeUi();
}

void TunnelEditorDialog::updateTypeUi()
{
    const TunnelType type =
        tunnelTypeFromString(typeCombo_->currentData().toString());
    const bool dynamic = type == TunnelType::Dynamic;
    const bool remote = type == TunnelType::Remote;
    listenAddressLabel_->setText(remote ? QCoreApplication::translate("zetty", "远端监听地址")
                                        : QCoreApplication::translate("zetty", "本地监听地址"));
    listenPortLabel_->setText(remote ? QCoreApplication::translate("zetty", "远端监听端口")
                                     : QCoreApplication::translate("zetty", "本地监听端口"));
    targetHostLabel_->setVisible(!dynamic);
    targetHostEdit_->setVisible(!dynamic);
    targetPortLabel_->setVisible(!dynamic);
    targetPortSpin_->setVisible(!dynamic);

    socksAuthCheck_->setVisible(dynamic);
    socksAuthHint_->setVisible(dynamic);
    const bool socksAuth = dynamic && socksAuthCheck_->isChecked();
    socksUsernameLabel_->setVisible(socksAuth);
    socksUsernameEdit_->setVisible(socksAuth);
    socksUsernameEdit_->setEnabled(socksAuth);
    const bool builtinProfile =
        sshBackendFromString(
            profileCombo_->currentData(Qt::UserRole + 1).toString())
        == SshBackend::Builtin;
    if (socksAuthCheck_->isChecked()) {
        socksAuthHint_->setText(
            builtinProfile
                ? QCoreApplication::translate("zetty", "密码在启动隧道时输入，可选择保存到密码保险库；未保存时每次启动都会询问。")
                : QCoreApplication::translate("zetty", "仅内置 SSH 隧道支持 SOCKS5 用户名/密码认证；"
                                 "OpenSSH 的 -D 不提供本地 SOCKS5 认证。"));
    } else {
        socksAuthHint_->setText(
            QCoreApplication::translate("zetty", "启用后客户端连接需要 SOCKS5 用户名/密码认证；仅内置 SSH 隧道支持。"));
    }
}

void TunnelEditorDialog::submit()
{
    const QString profileId = profileCombo_->currentData().toString();
    if (profileId.isEmpty()) {
        error_->setText(QCoreApplication::translate("zetty", "请选择一个 SSH 主机。"));
        error_->show();
        profileCombo_->setFocus();
        return;
    }
    const TunnelType type =
        tunnelTypeFromString(typeCombo_->currentData().toString());
    const QString listenAddress = listenAddressEdit_->text().trimmed();
    if (!isValidSshBindAddress(listenAddress)) {
        error_->setText(
            QCoreApplication::translate("zetty", "监听地址不能包含空格或 @，且不能以 - 开头。"));
        error_->show();
        listenAddressEdit_->setFocus();
        return;
    }
    if (type != TunnelType::Dynamic) {
        const QString targetHost = targetHostEdit_->text().trimmed();
        if (!isValidSshHost(targetHost)) {
            error_->setText(
                QCoreApplication::translate("zetty", "目标主机不能为空、包含空格或 @，且不能以 - 开头。"));
            error_->show();
            targetHostEdit_->setFocus();
            return;
        }
    }

    QString socksUsername;
    if (type == TunnelType::Dynamic && socksAuthCheck_->isChecked()) {
        socksUsername = socksUsernameEdit_->text().trimmed();
        if (socksUsername.isEmpty()) {
            error_->setText(QCoreApplication::translate("zetty", "请填写 SOCKS5 用户名。"));
            error_->show();
            socksUsernameEdit_->setFocus();
            return;
        }
        if (socksUsername.toUtf8().size() > 255) {
            error_->setText(QCoreApplication::translate("zetty", "SOCKS5 用户名不能超过 255 字节。"));
            error_->show();
            socksUsernameEdit_->setFocus();
            return;
        }
        if (sshBackendFromString(
                profileCombo_->currentData(Qt::UserRole + 1).toString())
            != SshBackend::Builtin) {
            error_->setText(
                QCoreApplication::translate("zetty", "SOCKS5 用户名/密码认证仅支持内置 SSH 隧道。"));
            error_->show();
            profileCombo_->setFocus();
            return;
        }
    }

    SshTunnel result = result_;
    result.profileId = profileId;
    result.type = type;
    result.listenAddress = listenAddress;
    result.listenPort = listenPortSpin_->value();
    result.autoStart = autoStartCheck_->isChecked();
    result.socksUsername = socksUsername;
    if (type == TunnelType::Dynamic) {
        result.targetHost.clear();
        result.targetPort = 0;
    } else {
        result.targetHost = targetHostEdit_->text().trimmed();
        result.targetPort = targetPortSpin_->value();
    }
    result.name = nameEdit_->text().trimmed();
    if (result.name.isEmpty())
        result.name = defaultTunnelName(result);
    result_ = result;
    accept();
}

TunnelManagerDialog::TunnelManagerDialog(ConfigRepository *configRepository,
                                         SshTunnelManager *manager,
                                         std::function<void()> saveCallback, QWidget *parent)
    : ZDialog(QCoreApplication::translate("zetty", "SSH 隧道"), parent)
    , configRepository_(configRepository)
    , manager_(manager)
    , saveCallback_(std::move(saveCallback))
{
    setObjectName(QStringLiteral("tunnelManagerDialog"));
    setWindowModality(Qt::NonModal);
    setModal(false);
    resize(840, 600);
    bodyLayout()->addWidget(hintLabel(
        QCoreApplication::translate("zetty", "配置本地转发（-L）、远程转发（-R）或 SOCKS 动态转发（-D）。支持 OpenSSH "
                       "与内置 SSH 后端主机；OpenSSH 交互认证失败时会自动打开对应主机终端并在"
                       "认证完成后重试，"
                       "内置 SSH 会在启动时按需弹出认证提示。内置动态转发可选 SOCKS5 用户名/密码认证，"
                       "密码在启动时输入并可保存到密码保险库。本窗口可与终端同时使用；启用“启动应用时"
                       "自动启动”的隧道会在应用启动后尝试连接。"),
        this));

    auto *actions = new QWidget(this);
    auto *actionsLayout = new QHBoxLayout(actions);
    actionsLayout->setContentsMargins(0, 0, 0, 0);
    actionsLayout->addStretch(1);
    auto *add = new QPushButton(QCoreApplication::translate("zetty", "新建隧道"), actions);
    add->setObjectName(QStringLiteral("addTunnelButton"));
    add->setProperty("role", QStringLiteral("primarySmall"));
    add->setAutoDefault(false);
    actionsLayout->addWidget(add);
    connect(add, &QPushButton::clicked, this, &TunnelManagerDialog::addTunnel);
    bodyLayout()->addWidget(actions);

    scroll_ = new QScrollArea(this);
    scroll_->setWidgetResizable(true);
    scroll_->setFrameShape(QFrame::NoFrame);
    container_ = new QWidget(scroll_);
    tunnelsLayout_ = new QVBoxLayout(container_);
    tunnelsLayout_->setContentsMargins(0, 0, 0, 0);
    tunnelsLayout_->setSpacing(8);
    scroll_->setWidget(container_);
    bodyLayout()->addWidget(scroll_, 1);

    auto *closeButton = new QPushButton(QCoreApplication::translate("zetty", "关闭"), this);
    closeButton->setProperty("role", QStringLiteral("primary"));
    closeButton->setDefault(true);
    footerLayout()->addStretch(1);
    footerLayout()->addWidget(closeButton);
    connect(closeButton, &QPushButton::clicked, this, [this]() { close(); });

    if (manager_) {
        connect(manager_, &SshTunnelManager::tunnelStateChanged, this,
                [this](const QString &) { rebuildTunnels(); });
    }
    if (configRepository_) {
        connect(configRepository_, &ConfigRepository::tunnelsChanged, this,
                [this]() { rebuildTunnels(); });
    }
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            [this]() { rebuildTunnels(); });
    rebuildTunnels();
}

const AppConfigData *TunnelManagerDialog::configData() const
{
    return configRepository_ ? &configRepository_->data() : nullptr;
}

void TunnelManagerDialog::refresh()
{
    rebuildTunnels();
}

QString TunnelManagerDialog::profileName(const QString &profileId) const
{
    const SshProfile *profile =
        configRepository_ ? configRepository_->findProfile(profileId) : nullptr;
    return profile ? profile->name : QCoreApplication::translate("zetty", "未知主机");
}

void TunnelManagerDialog::rebuildTunnels()
{
    const AppConfigData *config = configData();
    if (!tunnelsLayout_ || !config)
        return;
    clearLayout(tunnelsLayout_);
    if (config->tunnels.isEmpty()) {
        tunnelsLayout_->addWidget(hintLabel(
            QCoreApplication::translate("zetty", "尚未配置 SSH 隧道。点击“新建隧道”添加本地转发、远程转发或 SOCKS 动态转发。"),
            container_));
        return;
    }

    for (const SshTunnel &tunnel : config->tunnels) {
        auto *row = new QFrame(container_);
        row->setProperty("role", "rowCard");
        auto *layout = new QHBoxLayout(row);
        layout->setContentsMargins(14, 10, 8, 10);
        layout->setSpacing(12);

        auto *icon = new QLabel(row);
        icon->setPixmap(makeIcon(IconType::Link, theme().textSecondary, 20).pixmap(20));
        layout->addWidget(icon);

        auto *textLayout = new QVBoxLayout;
        textLayout->setContentsMargins(0, 0, 0, 0);
        textLayout->setSpacing(2);
        auto *title = new QLabel(
            tunnel.name.trimmed().isEmpty() ? defaultTunnelName(tunnel) : tunnel.name, row);
        title->setFont(uiFont(13, QFont::DemiBold));
        title->setWordWrap(true);
        QString profileText = profileName(tunnel.profileId);
        if (const SshProfile *profile = configRepository_
                ? configRepository_->findProfile(tunnel.profileId)
                : nullptr) {
            if (profile->backend == SshBackend::Builtin)
                profileText += QCoreApplication::translate("zetty", "（内置 SSH）");
        }
        QString subtitleText =
            QStringLiteral("%1  ·  %2").arg(profileText, tunnelSummary(tunnel));
        if (tunnel.type == TunnelType::Dynamic
            && !tunnel.socksUsername.trimmed().isEmpty()) {
            subtitleText += QCoreApplication::translate("zetty", "  ·  SOCKS5 认证");
        }
        if (tunnel.autoStart)
            subtitleText += QCoreApplication::translate("zetty", "  ·  启动时自动连接");
        auto *subtitle = new QLabel(subtitleText, row);
        subtitle->setProperty("role", QStringLiteral("hint"));
        subtitle->setWordWrap(true);
        textLayout->addWidget(title);
        textLayout->addWidget(subtitle);
        layout->addLayout(textLayout, 1);

        SshTunnelManager::State state = SshTunnelManager::State::Stopped;
        QString statusText = QCoreApplication::translate("zetty", "已停止");
        QString statusColor = theme().textMuted.name();
        if (manager_) {
            state = manager_->state(tunnel.id);
            if (state == SshTunnelManager::State::Starting) {
                statusText = QCoreApplication::translate("zetty", "启动中…");
                statusColor = theme().warning.name();
            } else if (state == SshTunnelManager::State::Running) {
                statusText = QCoreApplication::translate("zetty", "运行中");
                statusColor = theme().success.name();
            } else if (state == SshTunnelManager::State::Failed) {
                const QString error = manager_->lastError(tunnel.id);
                statusText = error.isEmpty() ? QCoreApplication::translate("zetty", "启动失败")
                                             : QCoreApplication::translate("zetty", "失败：") + error;
                statusColor = theme().danger.name();
            }
        }
        auto *status = new QLabel(row);
        status->setProperty("role", QStringLiteral("hint"));
        status->setToolTip(statusText);
        status->setText(QFontMetrics(uiFont(12)).elidedText(
            statusText, Qt::ElideRight, 300));
        status->setStyleSheet(QStringLiteral("color: %1; font-size: 12px;").arg(statusColor));
        status->setMinimumWidth(80);
        layout->addWidget(status, 0, Qt::AlignVCenter);

        const bool active = state == SshTunnelManager::State::Starting
            || state == SshTunnelManager::State::Running;
        auto *toggle = new QPushButton(active ? QCoreApplication::translate("zetty", "停止") : QCoreApplication::translate("zetty", "启动"), row);
        toggle->setObjectName(QStringLiteral("tunnelToggleButton"));
        toggle->setProperty("role", "small");
        toggle->setAutoDefault(false);
        toggle->setMinimumWidth(58);
        toggle->setEnabled(manager_ != nullptr);
        toggle->setAccessibleName(active ? QCoreApplication::translate("zetty", "停止隧道") : QCoreApplication::translate("zetty", "启动隧道"));
        connect(toggle, &QPushButton::clicked, this,
                [this, tunnelId = tunnel.id]() { toggleTunnel(tunnelId); });
        layout->addWidget(toggle, 0, Qt::AlignVCenter);

        auto *edit = new IconButton(IconType::Edit, IconButton::Variant::Normal,
                                    QSize(28, 28), row);
        edit->setToolTip(active ? QCoreApplication::translate("zetty", "请先停止隧道再编辑")
                                : QCoreApplication::translate("zetty", "编辑 SSH 隧道"));
        edit->setAccessibleName(QCoreApplication::translate("zetty", "编辑隧道"));
        edit->setEnabled(!active);
        connect(edit, &QAbstractButton::clicked, this,
                [this, tunnelId = tunnel.id]() { editTunnel(tunnelId); });
        layout->addWidget(edit, 0, Qt::AlignVCenter);

        auto *remove = new IconButton(IconType::Trash, IconButton::Variant::Danger,
                                      QSize(28, 28), row);
        remove->setToolTip(QCoreApplication::translate("zetty", "删除 SSH 隧道"));
        remove->setAccessibleName(QCoreApplication::translate("zetty", "删除隧道"));
        connect(remove, &QAbstractButton::clicked, this,
                [this, tunnelId = tunnel.id]() { deleteTunnel(tunnelId); });
        layout->addWidget(remove, 0, Qt::AlignVCenter);

        tunnelsLayout_->addWidget(row);
    }
    tunnelsLayout_->addStretch(1);
}

bool TunnelManagerDialog::startTunnel(const SshTunnel &tunnel)
{
    const AppConfigData *config = configData();
    if (!config || !configRepository_ || !manager_)
        return false;
    const SshProfile *profile = configRepository_->findProfile(tunnel.profileId);
    if (!profile) {
        ZDialog::warning(this, QCoreApplication::translate("zetty", "无法启动隧道"),
                         QCoreApplication::translate("zetty", "该隧道引用的 SSH 主机已不存在。"));
        return false;
    }
    for (const QString &jumpId : profile->jumpHostIds) {
        if (!configRepository_->findJumpHost(jumpId)) {
            ZDialog::warning(this, QCoreApplication::translate("zetty", "无法启动隧道"),
                             QCoreApplication::translate("zetty", "该主机引用的跳板机配置不完整。"));
            return false;
        }
    }
    SshTunnelManager *manager = manager_.data();
    return manager && manager->startTunnel(tunnel, *config);
}

void TunnelManagerDialog::toggleTunnel(const QString &tunnelId)
{
    SshTunnelManager *manager = manager_.data();
    if (!configRepository_ || !manager)
        return;
    if (manager->isActive(tunnelId)) {
        manager->stopTunnel(tunnelId);
        return;
    }
    if (const SshTunnel *tunnel = configRepository_->findTunnel(tunnelId))
        startTunnel(*tunnel);
}

void TunnelManagerDialog::addTunnel()
{
    const AppConfigData *config = configData();
    if (!config || !configRepository_)
        return;
    const QVector<SshProfile> profiles = config->profiles;
    if (profiles.isEmpty()) {
        ZDialog::information(
            this, QCoreApplication::translate("zetty", "无法新建隧道"),
            QCoreApplication::translate("zetty", "请先在“SSH 主机”设置中添加一个 SSH 主机。"));
        return;
    }

    SshTunnel fresh;
    fresh.type = TunnelType::Local;
    fresh.listenPort = 8080;
    fresh.targetHost = QStringLiteral("127.0.0.1");
    fresh.targetPort = 80;
    fresh.profileId = profiles.first().id;
    QPointer<TunnelManagerDialog> self(this);
    TunnelEditorDialog dialog(fresh, profiles);
    dialog.setCenterAnchor(this);
    if (dialog.exec() != QDialog::Accepted || !self)
        return;
    SshTunnel tunnel = dialog.tunnel();
    if (tunnel.id.isEmpty())
        tunnel.id = ConfigStore::newId();
    const bool changed = self->configRepository_
        && self->configRepository_->addTunnel(tunnel);
    if (changed && self && self->saveCallback_)
        self->saveCallback_();
}

void TunnelManagerDialog::editTunnel(const QString &tunnelId)
{
    if (!configRepository_)
        return;
    if (manager_ && manager_->isActive(tunnelId)) {
        ZDialog::information(this, QCoreApplication::translate("zetty", "无法编辑隧道"),
                             QCoreApplication::translate("zetty", "请先停止该隧道再编辑。"));
        return;
    }
    const SshTunnel *existing = configRepository_->findTunnel(tunnelId);
    if (!existing)
        return;
    const SshTunnel original = *existing;
    const QVector<SshProfile> profiles = configRepository_->data().profiles;
    QPointer<TunnelManagerDialog> self(this);
    TunnelEditorDialog dialog(original, profiles);
    dialog.setCenterAnchor(this);
    if (dialog.exec() != QDialog::Accepted || !self)
        return;
    if (self->manager_ && self->manager_->isActive(tunnelId))
        return;
    bool changed = false;
    if (self->configRepository_ && self->configRepository_->findTunnel(tunnelId)) {
        SshTunnel updated = dialog.tunnel();
        if (updated.id.isEmpty())
            updated.id = tunnelId;
        changed = self->configRepository_->updateTunnel(tunnelId, updated);
    }
    if (changed && self && self->saveCallback_)
        self->saveCallback_();
}

void TunnelManagerDialog::deleteTunnel(const QString &tunnelId)
{
    if (!configRepository_)
        return;
    const SshTunnel *existing = configRepository_->findTunnel(tunnelId);
    if (!existing)
        return;
    const SshTunnel tunnel = *existing;
    const bool active = manager_ && manager_->isActive(tunnelId);
    const QString message = active
        ? QCoreApplication::translate("zetty", "确定删除 SSH 隧道“%1”吗？\n\n该隧道正在运行，删除前会先停止。").arg(tunnel.name)
        : QCoreApplication::translate("zetty", "确定删除 SSH 隧道“%1”吗？").arg(tunnel.name);
    QPointer<TunnelManagerDialog> self(this);
    if (!ZDialog::confirm(this, QCoreApplication::translate("zetty", "删除 SSH 隧道"), message,
                          QCoreApplication::translate("zetty", "删除"))
        || !self) {
        return;
    }
    if (!self->configRepository_ || !self->configRepository_->findTunnel(tunnelId))
        return;
    if (self->manager_)
        self->manager_->stopTunnel(tunnelId);
    if (!self)
        return;
    const bool changed = self->configRepository_
        && self->configRepository_->removeTunnel(tunnelId);
    if (changed && self && self->saveCallback_)
        self->saveCallback_();
}

} // namespace zetty
