#include "ui/TemporaryProxyDialog.h"

#include "core/SshValidation.h"

#include <QCheckBox>
#include <QComboBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QCoreApplication>

namespace zetty {

TemporaryProxyDialog::TemporaryProxyDialog(bool local, const ProxyConfig &initial,
                                           QWidget *parent)
    : ZDialog(local ? QCoreApplication::translate("zetty", "通过临时代理重新打开")
                    : QCoreApplication::translate("zetty", "通过临时代理重新连接"),
              parent)
    , local_(local)
{
    setObjectName(QStringLiteral("temporaryProxyDialog"));
    setFixedWidth(440);

    auto *subtitle = new QLabel(
        local
            ? QCoreApplication::translate("zetty", "仅对当前本地终端注入 http_proxy / https_proxy / all_proxy，不修改全局设置。")
            : QCoreApplication::translate("zetty", "仅对当前 SSH 窗格及其 SFTP 侧栏生效，不修改已保存的主机配置。"),
        this);
    subtitle->setProperty("role", "subtitle");
    subtitle->setWordWrap(true);
    bodyLayout()->addWidget(subtitle);

    auto *errorLabel = new QLabel(this);
    errorLabel->setObjectName(QStringLiteral("temporaryProxyError"));
    errorLabel->setProperty("role", "error");
    errorLabel->setWordWrap(true);
    errorLabel->hide();
    bodyLayout()->addWidget(errorLabel);

    auto *grid = new QGridLayout();
    grid->setHorizontalSpacing(12);
    grid->setVerticalSpacing(10);
    grid->setColumnStretch(1, 1);

    auto *typeLabel = new QLabel(QCoreApplication::translate("zetty", "代理类型"), this);
    typeLabel->setProperty("role", "fieldLabel");
    auto *typeCombo = new QComboBox(this);
    typeCombo->setObjectName(QStringLiteral("temporaryProxyTypeCombo"));
    typeCombo->addItem(QStringLiteral("SOCKS5"), proxyTypeToString(ProxyType::Socks5));
    typeCombo->addItem(QStringLiteral("HTTP（CONNECT）"), proxyTypeToString(ProxyType::Http));
    typeCombo->setCurrentIndex(
        qMax(0, typeCombo->findData(proxyTypeToString(initial.type))));
    grid->addWidget(typeLabel, 0, 0);
    grid->addWidget(typeCombo, 0, 1);

    auto *endpointLabel = new QLabel(QCoreApplication::translate("zetty", "代理地址"), this);
    endpointLabel->setProperty("role", "fieldLabel");
    auto *endpointRow = new QHBoxLayout();
    endpointRow->setSpacing(8);
    auto *hostEdit = new QLineEdit(initial.host, this);
    hostEdit->setObjectName(QStringLiteral("temporaryProxyHostEdit"));
    hostEdit->setPlaceholderText(QStringLiteral("127.0.0.1"));
    auto *portSpin = new QSpinBox(this);
    portSpin->setObjectName(QStringLiteral("temporaryProxyPortSpin"));
    portSpin->setRange(1, 65535);
    portSpin->setValue(qBound(1, initial.port > 0
                                     ? initial.port
                                     : defaultProxyPort(initial.type),
                              65535));
    endpointRow->addWidget(hostEdit, 1);
    endpointRow->addWidget(portSpin);
    grid->addWidget(endpointLabel, 1, 0);
    grid->addLayout(endpointRow, 1, 1);

    auto *authCheck = new QCheckBox(QCoreApplication::translate("zetty", "使用用户名/密码认证"), this);
    authCheck->setObjectName(QStringLiteral("temporaryProxyAuthCheck"));
    authCheck->setChecked(!local && initial.authEnabled);
    authCheck->setVisible(!local);
    grid->addWidget(authCheck, 2, 1);

    auto *userLabel = new QLabel(QCoreApplication::translate("zetty", "代理用户名"), this);
    userLabel->setProperty("role", "fieldLabel");
    auto *userEdit = new QLineEdit(initial.username, this);
    userEdit->setObjectName(QStringLiteral("temporaryProxyUsernameEdit"));
    userEdit->setMaxLength(255);
    grid->addWidget(userLabel, 3, 0);
    grid->addWidget(userEdit, 3, 1);
    bodyLayout()->addLayout(grid);

    const auto syncAuth = [local = local_, authCheck, userLabel, userEdit]() {
        const bool show = !local && authCheck->isChecked();
        userLabel->setVisible(show);
        userEdit->setVisible(show);
        userEdit->setEnabled(show);
    };
    syncAuth();
    connect(authCheck, &QCheckBox::toggled, this,
            [syncAuth](bool) { syncAuth(); });
    connect(typeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [local = local_, typeCombo, portSpin](int) {
                const ProxyType next =
                    proxyTypeFromString(typeCombo->currentData().toString());
                const int httpDefault = local ? 17891 : 8080;
                if (next == ProxyType::Http && portSpin->value() == 1080)
                    portSpin->setValue(httpDefault);
                else if (next == ProxyType::Socks5
                         && (portSpin->value() == 8080 || portSpin->value() == 17891)) {
                    portSpin->setValue(1080);
                }
            });

    footerLayout()->addStretch(1);
    auto *cancelButton = new QPushButton(QCoreApplication::translate("zetty", "取消"), this);
    auto *okButton = new QPushButton(local ? QCoreApplication::translate("zetty", "重新打开")
                                           : QCoreApplication::translate("zetty", "重新连接"),
                                     this);
    okButton->setObjectName(QStringLiteral("temporaryProxyAcceptButton"));
    okButton->setProperty("role", "primary");
    okButton->setDefault(true);
    footerLayout()->addWidget(cancelButton);
    footerLayout()->addWidget(okButton);
    connect(cancelButton, &QPushButton::clicked, this, &QDialog::reject);
    connect(okButton, &QPushButton::clicked, this, [this, errorLabel, typeCombo,
                                                    hostEdit, portSpin, authCheck,
                                                    userEdit]() {
        ProxyConfig config;
        config.type = proxyTypeFromString(typeCombo->currentData().toString());
        config.host = normalizeProxyHost(hostEdit->text());
        config.port = portSpin->value();
        config.authEnabled = !local_ && authCheck->isChecked();
        config.username = userEdit->text().trimmed();
        if (!config.authEnabled)
            config.username.clear();
        const QString error = proxyConfigValidationError(config);
        if (!error.isEmpty()) {
            errorLabel->setText(error);
            errorLabel->show();
            if (!isValidProxyHost(config.host))
                hostEdit->setFocus();
            else if (!isValidSshPort(config.port))
                portSpin->setFocus();
            else
                userEdit->setFocus();
            return;
        }
        result_ = config;
        accept();
    });
}

} // namespace zetty
