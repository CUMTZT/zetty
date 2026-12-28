#include "ui/MainWindow.h"

#include "Version.h"
#include "core/ConfigStore.h"
#include "core/CredentialVaultKey.h"
#include "core/Logging.h"
#include "core/ProxyBridge.h"
#include "core/SecretBuffer.h"
#include "core/SecureMemory.h"
#include "core/SessionLauncher.h"
#include "core/SftpClient.h"
#include "core/ShortcutModel.h"
#include "core/SplitTreeModel.h"
#include "core/SshEndpointKey.h"
#include "core/SshTunnelManager.h"
#include "core/SshValidation.h"
#include "ui/Editors.h"
#include "ui/FramedWindow.h"
#include "ui/HomePage.h"
#include "ui/IconPainter.h"
#include "ui/ProfileSelectorDialog.h"
#include "ui/SettingsDialog.h"
#include "ui/ShortcutUtils.h"
#include "ui/Theme.h"
#include "ui/TitleBar.h"
#include "ui/TunnelDialogs.h"
#include "ui/ZDialog.h"
#include "ui/ZTabBar.h"

#include <memory>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QUrl>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QVector>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTextEdit>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace zerminal {

Pane *MainWindow::createBlankPane(const SessionRequest &request)
{
    auto *pane = new Pane(request);
    QPointer<MainWindow> self(this);
    pane->setPromptHandler([self](const SshPromptRequest &prompt,
                                  SshPromptResponseCallback callback,
                                  SshPromptCancelledCallback isCancelled) {
        if (self) {
            self->promptService_.handleAsync(prompt, std::move(callback),
                                             std::move(isCancelled));
        } else if (callback) {
            callback(SshPromptResponse());
        }
    });
    connect(pane, &Pane::sftpRequested, this, &MainWindow::openSftpPanel);
    connect(pane, &Pane::openRemoteTerminalRequested, this,
            &MainWindow::openTerminalAtRemoteDirectory);
    connect(pane, &Pane::openLocalDirectoryRequested, this,
            &MainWindow::openLocalDirectoryInFileManager);
    connect(pane, &Pane::sftpSettingsChanged, this,
            [this](const SftpSettings &settings) {
                data_.sftp = settings;
                for (TabPage *tab : tabs_) {
                    for (Pane *pane : tab->panes())
                        pane->applySftpSettings(settings);
                }
                scheduleSave();
            });
    connect(pane, &Pane::closeRequested, this,
            [this, pane](Pane *) { cancelAutoReconnect(pane, false); });
    connect(pane->view(), &TerminalView::sessionEstablished, this,
            [this, pane]() { onPaneSessionEstablished(pane); });
    connect(pane->view(), &TerminalView::sessionEndedUnexpectedly, this,
            [this, pane](bool wasEstablished) {
                onPaneSessionEndedUnexpectedly(pane, wasEstablished);
            });
    pane->applySettings(data_.appearance, data_.terminal);
    pane->applyShortcutSettings(data_.shortcuts);
    pane->applySftpSettings(data_.sftp);
    pane->setSftpReconnectPolicy(data_.session.autoReconnectOnDisconnect,
                                 data_.session.reconnectAttempts,
                                 qBound(1, data_.session.reconnectInterval, 60) * 1000);
    return pane;
}

LaunchResult MainWindow::createLaunch(const SessionRequest &request,
                                      const QString &localWorkingDirectory)
{
    QString proxyAuthPath;
    std::shared_ptr<QFile> proxyAuthKeepAlive;
    if (!request.isLocal) {
        const SshProfile *profile = configRepository_.findProfile(request.profileId);
        if (profile && profile->backend == SshBackend::OpenSsh) {
            const ProxyConfig effectiveProxy =
                request.hasProxyOverride ? request.proxyOverride : profile->proxy;
            if (effectiveProxy.isEnabled() && effectiveProxy.authEnabled) {
                SshPromptRequest prompt;
                prompt.type = SshPromptRequest::Type::ProxyPassword;
                prompt.vaultKey = CredentialVaultKey::profile(
                    profile->id, CredentialVaultKey::Kind::ProxyPassword);
                prompt.hopTitle = QStringLiteral("代理服务器");
                prompt.host = effectiveProxy.host;
                prompt.port = effectiveProxy.port;
                prompt.user = effectiveProxy.username;
                SshPromptResponse response = promptService_.handleSync(prompt);
                if (!response.accepted) {
                    cleanseString(&response.secret);
                    LaunchResult cancelled;
                    cancelled.ok = false;
                    cancelled.error = QStringLiteral("已取消输入代理密码");
                    return cancelled;
                }
                QString secret = std::move(response.secret);
                StringCleanser secretCleanser(&secret);
                QByteArray utf8 = secret.toUtf8();
                ByteArrayCleanser utf8Cleanser(&utf8);
                SecretBuffer buffer;
                buffer.assign(utf8.constData(), utf8.size());
                QString authError;
                proxyAuthKeepAlive = materializeProxyAuthFile(buffer, &proxyAuthPath, &authError);
                if (!proxyAuthKeepAlive) {
                    LaunchResult failed;
                    failed.ok = false;
                    failed.error = authError;
                    return failed;
                }
            }
        }
    }
    return SessionLauncher::create(request, configRepository_,
                                   QStringLiteral(ZERMINAL_VERSION_STRING),
                                   proxyAuthPath, proxyAuthKeepAlive,
                                   localWorkingDirectory);
}

bool MainWindow::openNewTab(const SessionRequest &request, QString *errorOut,
                            const QString &sftpInitialDirectory)
{
    const LaunchResult launch = createLaunch(request);
    if (!launch.ok) {
        if (errorOut)
            *errorOut = launch.error;
        return false;
    }
    Pane *pane = createBlankPane(request);
    if (!sftpInitialDirectory.isEmpty()) {
        for (int i = pendingSftpOpens_.size() - 1; i >= 0; --i) {
            if (!pendingSftpOpens_.at(i).first)
                pendingSftpOpens_.removeAt(i);
        }
        pendingSftpOpens_.append(
            qMakePair(QPointer<Pane>(pane), sftpInitialDirectory));
    }
    auto *page = new TabPage(pane, stack_);
    addTabPage(page, true);
    pane->startSession(launch.spec);
    return true;
}

void MainWindow::newLocalTab()
{
    QString error;
    if (!openNewTab(SessionRequest::local(), &error))
        showError(QStringLiteral("无法新建终端"), error);
}

void MainWindow::openProfileTab(const QString &profileId)
{
    bool found = false;
    for (const SshProfile &profile : data_.profiles) {
        if (profile.id == profileId) {
            found = true;
            break;
        }
    }
    if (!found) {
        showError(QStringLiteral("无法打开 SSH 主机"),
                  QStringLiteral("该 SSH 主机配置已不存在，请从“配置与连接”中重新选择。"));
        return;
    }
    QString error;
    if (!openNewTab(SessionRequest::ssh(profileId), &error)) {
        showError(QStringLiteral("无法打开 SSH 主机"), error);
        return;
    }
    ConfigStore::rememberRecentProfile(&data_, profileId);
    scheduleSave();
}

void MainWindow::closeCurrentPane()
{
    TabPage *tab = currentTab();
    if (!tab)
        return;
    if (Pane *pane = tab->activePane()) {
        cancelAutoReconnect(pane, false);
        tab->closePane(pane);
    }
}

void MainWindow::splitCurrentPane(Qt::Orientation orientation)
{
    TabPage *tab = currentTab();
    if (!tab)
        return;
    Pane *source = tab->activePane();
    if (!source)
        return;
    onSplitRequested(tab, source, orientation, source->request());
}

void MainWindow::onSplitRequested(TabPage *tab, Pane *source, Qt::Orientation orientation,
                                  SessionRequest request)
{
    if (!tab || !source)
        return;
    const LaunchResult launch = createLaunch(request);
    if (!launch.ok) {
        showError(QStringLiteral("无法分割窗格"), launch.error);
        return;
    }
    Pane *newPane = createBlankPane(request);
    tab->insertPane(source, newPane, orientation);
    newPane->startSession(launch.spec);
    if (currentTab() == tab)
        newPane->focusTerminal();
    scheduleSave();
}

void MainWindow::onReconnectRequested(Pane *pane)
{
    if (!pane)
        return;
    QPointer<MainWindow> self(this);
    QPointer<Pane> target(pane);
    if (target->hasPendingSftpEdits()
        && !ZDialog::confirm(
            this, QStringLiteral("重新连接"),
            QStringLiteral("当前会话仍有尚未上传完成的本地修改。\n"
                           "重新连接将关闭 SFTP 侧栏并停止自动上传。\n\n继续重新连接？"),
            QStringLiteral("重新连接"))) {
        return;
    }
    if (!self || !target)
        return;
    self->cancelAutoReconnect(target.data(), true);
    TabPage *owner = nullptr;
    for (TabPage *tab : self->tabs_) {
        if (tab && tab->panes().contains(target.data())) {
            owner = tab;
            break;
        }
    }
    if (!owner)
        return;
    const LaunchResult launch = createLaunch(target->request());
    if (!launch.ok) {
        self->showError(QStringLiteral("无法重新连接"), launch.error);
        return;
    }
    target->startSession(launch.spec);
    if (self->currentTab() == owner)
        target->focusTerminal();
    self->scheduleSave();
}

void MainWindow::onReconnectWithProxyRequested(Pane *pane)
{
    if (!pane)
        return;
    QPointer<MainWindow> self(this);
    QPointer<Pane> target(pane);
    const bool isLocal = target->request().isLocal;
    const SshProfile *profile = isLocal
        ? nullptr
        : configRepository_.findProfile(target->request().profileId);
    if (!isLocal && !profile) {
        showError(QStringLiteral("无法通过代理重连"),
                  QStringLiteral("找不到对应的 SSH 主机配置（可能已被删除）。"));
        return;
    }

    ProxyConfig initial;
    if (target->request().hasProxyOverride && target->request().proxyOverride.isEnabled()) {
        initial = target->request().proxyOverride;
    } else if (profile && profile->proxy.isEnabled()) {
        initial = profile->proxy;
    } else {
        initial.type = data_.terminal.localProxyType != ProxyType::None
            ? data_.terminal.localProxyType
            : (isLocal ? ProxyType::Http : ProxyType::Socks5);
        initial.host = data_.terminal.localProxyHost.isEmpty()
            ? QStringLiteral("127.0.0.1")
            : data_.terminal.localProxyHost;
        initial.port = data_.terminal.localProxyPort > 0
            ? data_.terminal.localProxyPort
            : (initial.type == ProxyType::Http ? 17891 : 1080);
    }

    ZDialog dialog(isLocal ? QStringLiteral("通过临时代理重新打开")
                           : QStringLiteral("通过临时代理重新连接"));
    dialog.setCenterAnchor(this);
    dialog.setFixedWidth(440);
    auto *subtitle = new QLabel(
        isLocal
            ? QStringLiteral("仅对当前本地终端注入 http_proxy / https_proxy / all_proxy，不修改全局设置。")
            : QStringLiteral("仅对当前 SSH 窗格及其 SFTP 侧栏生效，不修改已保存的主机配置。"),
        &dialog);
    subtitle->setProperty("role", "subtitle");
    subtitle->setWordWrap(true);
    dialog.bodyLayout()->addWidget(subtitle);

    auto *errorLabel = new QLabel(&dialog);
    errorLabel->setProperty("role", "error");
    errorLabel->setWordWrap(true);
    errorLabel->hide();
    dialog.bodyLayout()->addWidget(errorLabel);

    auto *grid = new QGridLayout();
    grid->setHorizontalSpacing(12);
    grid->setVerticalSpacing(10);
    grid->setColumnStretch(1, 1);

    auto *typeLabel = new QLabel(QStringLiteral("代理类型"), &dialog);
    typeLabel->setProperty("role", "fieldLabel");
    auto *typeCombo = new QComboBox(&dialog);
    typeCombo->addItem(QStringLiteral("SOCKS5"), proxyTypeToString(ProxyType::Socks5));
    typeCombo->addItem(QStringLiteral("HTTP（CONNECT）"), proxyTypeToString(ProxyType::Http));
    typeCombo->setCurrentIndex(qMax(0, typeCombo->findData(proxyTypeToString(initial.type))));
    grid->addWidget(typeLabel, 0, 0);
    grid->addWidget(typeCombo, 0, 1);

    auto *endpointLabel = new QLabel(QStringLiteral("代理地址"), &dialog);
    endpointLabel->setProperty("role", "fieldLabel");
    auto *endpointRow = new QHBoxLayout();
    endpointRow->setSpacing(8);
    auto *hostEdit = new QLineEdit(initial.host, &dialog);
    hostEdit->setPlaceholderText(QStringLiteral("127.0.0.1"));
    auto *portSpin = new QSpinBox(&dialog);
    portSpin->setRange(1, 65535);
    portSpin->setValue(qBound(1, initial.port > 0 ? initial.port : defaultProxyPort(initial.type), 65535));
    endpointRow->addWidget(hostEdit, 1);
    endpointRow->addWidget(portSpin);
    grid->addWidget(endpointLabel, 1, 0);
    grid->addLayout(endpointRow, 1, 1);

    auto *authCheck = new QCheckBox(QStringLiteral("使用用户名/密码认证"), &dialog);
    authCheck->setChecked(!isLocal && initial.authEnabled);
    authCheck->setVisible(!isLocal);
    grid->addWidget(authCheck, 2, 1);

    auto *userLabel = new QLabel(QStringLiteral("代理用户名"), &dialog);
    userLabel->setProperty("role", "fieldLabel");
    auto *userEdit = new QLineEdit(initial.username, &dialog);
    userEdit->setMaxLength(255);
    grid->addWidget(userLabel, 3, 0);
    grid->addWidget(userEdit, 3, 1);
    dialog.bodyLayout()->addLayout(grid);

    auto syncAuth = [isLocal, authCheck, userLabel, userEdit]() {
        const bool show = !isLocal && authCheck->isChecked();
        userLabel->setVisible(show);
        userEdit->setVisible(show);
        userEdit->setEnabled(show);
    };
    syncAuth();
    QObject::connect(authCheck, &QCheckBox::toggled, &dialog, [syncAuth](bool) { syncAuth(); });
    QObject::connect(typeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
                     &dialog, [isLocal, typeCombo, portSpin](int) {
                         const ProxyType next =
                             proxyTypeFromString(typeCombo->currentData().toString());
                         const int httpDefault = isLocal ? 17891 : 8080;
                         if (next == ProxyType::Http && portSpin->value() == 1080)
                             portSpin->setValue(httpDefault);
                         else if (next == ProxyType::Socks5
                                  && (portSpin->value() == 8080 || portSpin->value() == 17891)) {
                             portSpin->setValue(1080);
                         }
                     });

    ProxyConfig chosen;
    dialog.footerLayout()->addStretch(1);
    auto *cancelButton = new QPushButton(QStringLiteral("取消"), &dialog);
    auto *okButton = new QPushButton(isLocal ? QStringLiteral("重新打开")
                                             : QStringLiteral("重新连接"),
                                     &dialog);
    okButton->setProperty("role", "primary");
    okButton->setDefault(true);
    dialog.footerLayout()->addWidget(cancelButton);
    dialog.footerLayout()->addWidget(okButton);
    QObject::connect(cancelButton, &QPushButton::clicked, &dialog, &QDialog::reject);
    QObject::connect(okButton, &QPushButton::clicked, &dialog, [&]() {
        ProxyConfig cfg;
        cfg.type = proxyTypeFromString(typeCombo->currentData().toString());
        cfg.host = normalizeProxyHost(hostEdit->text());
        cfg.port = portSpin->value();
        cfg.authEnabled = !isLocal && authCheck->isChecked();
        cfg.username = userEdit->text().trimmed();
        if (!isValidProxyHost(cfg.host)) {
            errorLabel->setText(QStringLiteral("代理地址不能为空，不能包含空格或 @，且不能以 - 开头。"));
            errorLabel->show();
            hostEdit->setFocus();
            return;
        }
        if (cfg.authEnabled && !isValidProxyUsername(cfg.username, cfg.type)) {
            errorLabel->setText(cfg.type == ProxyType::Http
                                    ? QStringLiteral("HTTP 代理用户名不能为空，且不能包含冒号或换行符。")
                                    : QStringLiteral("SOCKS5 代理用户名长度必须为 1–255 字节。"));
            errorLabel->show();
            userEdit->setFocus();
            return;
        }
        if (!cfg.authEnabled)
            cfg.username.clear();
        chosen = cfg;
        dialog.accept();
    });

    if (dialog.exec() != QDialog::Accepted || !self || !target)
        return;

    if (!isLocal && target->hasPendingSftpEdits()
        && !ZDialog::confirm(
            self.data(), QStringLiteral("通过代理重新连接"),
            QStringLiteral("当前会话仍有尚未上传完成的本地修改。\n"
                           "重新连接将关闭 SFTP 侧栏并停止自动上传。\n\n继续重新连接？"),
            QStringLiteral("重新连接"))) {
        return;
    }
    if (!self || !target)
        return;

    self->cancelAutoReconnect(target.data(), true);
    TabPage *owner = nullptr;
    for (TabPage *tab : self->tabs_) {
        if (tab && tab->panes().contains(target.data())) {
            owner = tab;
            break;
        }
    }
    if (!owner)
        return;

    SessionRequest request = target->request();
    request.hasProxyOverride = true;
    request.proxyOverride = chosen;
    const QString localDirectory =
        isLocal && target->view() ? target->view()->localWorkingDirectory() : QString();
    const LaunchResult launch = self->createLaunch(request, localDirectory);
    if (!launch.ok) {
        self->showError(QStringLiteral("无法通过代理重连"), launch.error);
        return;
    }
    target->startSession(launch.spec);
    if (self->currentTab() == owner)
        target->focusTerminal();
}

void MainWindow::onReconnectWithoutProxyRequested(Pane *pane)
{
    if (!pane || !pane->request().hasProxyOverride)
        return;
    QPointer<MainWindow> self(this);
    QPointer<Pane> target(pane);
    const bool isLocal = target->request().isLocal;
    if (!isLocal && target->hasPendingSftpEdits()
        && !ZDialog::confirm(
            this, QStringLiteral("恢复原配置重新连接"),
            QStringLiteral("当前会话仍有尚未上传完成的本地修改。\n"
                           "重新连接将关闭 SFTP 侧栏并停止自动上传。\n\n继续重新连接？"),
            QStringLiteral("重新连接"))) {
        return;
    }
    if (!self || !target)
        return;
    self->cancelAutoReconnect(target.data(), true);
    TabPage *owner = nullptr;
    for (TabPage *tab : self->tabs_) {
        if (tab && tab->panes().contains(target.data())) {
            owner = tab;
            break;
        }
    }
    if (!owner)
        return;

    SessionRequest request = target->request();
    request.hasProxyOverride = false;
    request.proxyOverride = ProxyConfig{};
    const QString localDirectory =
        isLocal && target->view() ? target->view()->localWorkingDirectory() : QString();
    const LaunchResult launch = self->createLaunch(request, localDirectory);
    if (!launch.ok) {
        self->showError(QStringLiteral("无法重新连接"), launch.error);
        return;
    }
    target->startSession(launch.spec);
    if (self->currentTab() == owner)
        target->focusTerminal();
}

void MainWindow::onPaneSessionEstablished(Pane *pane)
{
    if (!pane || closing_ || exitPromptsBlocked_)
        return;
    cancelAutoReconnect(pane, true);
    retryPendingTunnelsForProfile(pane->request().profileId);
    for (int i = 0; i < pendingSftpOpens_.size(); ++i) {
        if (!pendingSftpOpens_.at(i).first) {
            pendingSftpOpens_.removeAt(i);
            --i;
            continue;
        }
        if (pendingSftpOpens_.at(i).first != pane)
            continue;
        const QString directory = pendingSftpOpens_.at(i).second;
        pendingSftpOpens_.removeAt(i);
        openSftpPanelAt(pane, directory);
        break;
    }
}

void MainWindow::onPaneSessionEndedUnexpectedly(Pane *pane, bool wasEstablished)
{
    autoReconnect_.handleSessionEndedUnexpectedly(pane, wasEstablished);
}

void MainWindow::scheduleAutoReconnect(Pane *pane)
{
    autoReconnect_.schedule(pane);
}

void MainWindow::cancelAutoReconnect(Pane *pane, bool clearStatus)
{
    autoReconnect_.cancel(pane, clearStatus);
}

void MainWindow::cancelAllAutoReconnects(bool clearStatus)
{
    autoReconnect_.cancelAll(clearStatus);
}

void MainWindow::openSftpPanel(Pane *pane)
{
    if (!pane)
        return;
    openSftpPanelAt(pane, pane->currentDirectory(), true);
}

void MainWindow::openSftpPanelAt(Pane *pane, const QString &remoteDirectory,
                                 bool navigateIfOpen)
{
    if (!pane || pane->request().isLocal)
        return;
    const LaunchSpec launch = pane->view()->launchSpec();
    if (!launch.hasSshSnapshot) {
        showError(QStringLiteral("无法打开 SFTP"),
                  QStringLiteral("当前会话没有可用的 SSH 连接信息，请先重新连接后再打开 SFTP。"));
        return;
    }
    SftpLaunchSpec spec =
        sftpLaunchSpecForSession(launch, remoteDirectory);
    spec.autoReconnect = data_.session.autoReconnectOnDisconnect;
    spec.reconnectMaxAttempts = qBound(1, data_.session.reconnectAttempts, 10);
    spec.reconnectIntervalMs =
        qBound(1, data_.session.reconnectInterval, 60) * 1000;
    pane->openSftpPanel(spec, navigateIfOpen);
}

void MainWindow::openTerminalAtRemoteDirectory(Pane *pane, const QString &remoteDirectory)
{
    if (!pane || pane->request().isLocal)
        return;
    if (pane->request().profileId.isEmpty()
        || !isValidSessionRemoteDirectory(remoteDirectory)) {
        showError(QStringLiteral("无法在终端中打开目录"),
                  QStringLiteral("当前 SSH 会话没有可用的主机配置，或远端目录无效。"));
        return;
    }
    SessionRequest request = SessionRequest::ssh(pane->request().profileId);
    request.remoteDirectory = remoteDirectory;
    QString error;
    // Open a clean terminal tab without spawning a second SFTP sidebar; the
    // saved remoteDirectory still lets manual SFTP open land in the same path.
    if (!openNewTab(request, &error))
        showError(QStringLiteral("无法在终端中打开目录"), error);
}

void MainWindow::openLocalDirectoryInFileManager(const QString &localDirectory)
{
    const QString directory = localDirectory.trimmed().isEmpty()
        ? QString()
        : QDir::cleanPath(localDirectory);
    const QFileInfo info(directory);
    if (directory.isEmpty() || !info.exists() || !info.isDir()) {
        showError(QStringLiteral("无法打开文件管理器"),
                  QStringLiteral("当前本地目录不存在或不可用。"));
        return;
    }
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(directory))) {
        showError(QStringLiteral("无法打开文件管理器"),
                  QStringLiteral("系统无法打开目录：%1").arg(directory));
    }
}

void MainWindow::focusPaneDirection(Qt::ArrowType direction)
{
    if (TabPage *tab = currentTab())
        tab->focusPaneInDirection(direction);
}


LaunchSpec MainWindow::fallbackLaunchSpec(const SessionRequest &request,
                                          const QString &reason) const
{
    LaunchSpec spec;
    spec.request = request;
    spec.isLocal = request.isLocal;
    if (request.isLocal) {
        spec.displayName = QStringLiteral("本地终端");
        spec.detail = QStringLiteral("会话恢复失败：%1").arg(reason);
        spec.backend = LaunchBackend::Process;
        return spec;
    }
    spec.displayName = QStringLiteral("SSH 会话");
    spec.detail = QStringLiteral("会话恢复失败：%1").arg(reason);
    spec.backend = LaunchBackend::Process;
    for (const SshProfile &profile : data_.profiles) {
        if (profile.id != request.profileId)
            continue;
        spec.displayName = profile.name;
        spec.backend = profile.backend == SshBackend::Builtin
            ? LaunchBackend::BuiltinSsh : LaunchBackend::Process;
        for (const QString &jumpId : profile.jumpHostIds) {
            for (const JumpHost &jump : data_.jumpHosts) {
                if (jump.id == jumpId)
                    spec.jumpHostNames.append(jump.name);
            }
        }
        break;
    }
    return spec;
}

void MainWindow::collectLeafRequests(const SessionNodeState &node,
                                     QVector<SessionRequest> *out) const
{
    SplitTreeModel::collectLeafRequests(node, out);
}

void MainWindow::performStartup()
{
    if (!startupProfile_.isEmpty()) {
        const SshProfile *found = nullptr;
        for (const SshProfile &profile : data_.profiles) {
            if (profile.name.compare(startupProfile_, Qt::CaseInsensitive) == 0
                || profile.id == startupProfile_) {
                found = &profile;
                break;
            }
        }
        if (found) {
            QString error;
            if (!openNewTab(SessionRequest::ssh(found->id), &error))
                showError(QStringLiteral("无法打开指定的 SSH 主机"), error);
        } else {
            showError(QStringLiteral("找不到 SSH 主机"),
                      QStringLiteral("未找到名为“%1”的 SSH 主机配置。").arg(startupProfile_));
        }
        if (tabs_.isEmpty())
            showHomePage();
        return;
    }

    if (restoreAllowed_ && data_.session.restoreOnStartup
        && !data_.savedSession.tabs.isEmpty()) {
        restoreSavedSession();
        if (tabs_.isEmpty())
            showHomePage();
        if (!pendingBuiltinStarts_.isEmpty())
            startNextPendingBuiltin();
        return;
    }

    showHomePage();
}

void MainWindow::restoreSavedSession()
{
    struct PaneLaunch {
        Pane *pane = nullptr;
        LaunchSpec spec;
        QString error;
        bool valid = false;
        bool local = true;
    };

    for (const SessionTabState &savedTab : data_.savedSession.tabs) {
        QVector<SessionRequest> requests;
        collectLeafRequests(savedTab.root, &requests);
        if (requests.isEmpty())
            continue;

        QVector<Pane *> orderedPanes;
        QVector<PaneLaunch> launches;
        for (const SessionRequest &request : requests) {
            const LaunchResult result = createLaunch(request);
            PaneLaunch info;
            info.local = request.isLocal;
            info.pane = createBlankPane(request);
            if (result.ok) {
                info.spec = result.spec;
                info.valid = true;
            } else {
                info.spec = fallbackLaunchSpec(request, result.error);
                info.error = result.error;
                info.valid = false;
            }
            orderedPanes.append(info.pane);
            launches.append(info);
        }
        auto *page = new TabPage(savedTab.root, orderedPanes, stack_);
        page->setCustomTitle(savedTab.customTitle);
        addTabPage(page, false);

        for (const PaneLaunch &launch : launches) {
            if (!launch.pane)
                continue;
            if (!launch.valid) {
                launch.pane->showDisconnected(launch.spec, launch.error);
                continue;
            }
            if (!launch.local && !data_.session.autoReconnectSsh) {
                launch.pane->showDisconnected(
                    launch.spec,
                    QStringLiteral("已恢复的 SSH 会话未自动重连，点击“重新连接”。"));
                continue;
            }
            if (launch.spec.backend == LaunchBackend::BuiltinSsh) {
                pendingBuiltinStarts_.append(qMakePair(QPointer<Pane>(launch.pane), launch.spec));
                continue;
            }
            launch.pane->startSession(launch.spec);
        }
    }

    if (tabs_.isEmpty())
        return;
    const int active = qBound(0, data_.savedSession.activeTab, tabs_.size() - 1);
    currentTab_ = -1;
    refreshTabBar();
    setCurrentTab(active);
    scheduleSave();
}

void MainWindow::startNextPendingBuiltin()
{
    if (startingBuiltin_ || closing_ || exitPromptsBlocked_)
        return;
    while (!pendingBuiltinStarts_.isEmpty()) {
        const auto item = pendingBuiltinStarts_.takeFirst();
        Pane *pane = item.first.data();
        if (!pane)
            continue;
        startingBuiltin_ = true;
        QPointer<Pane> guard(pane);
        QPointer<TerminalView> view = pane->view();
        pane->startSession(item.second);
        auto finish = std::make_shared<bool>(false);
        auto connections = std::make_shared<QVector<QMetaObject::Connection>>();
        auto advance = [this, finish, connections]() {
            if (*finish)
                return;
            *finish = true;
            for (const QMetaObject::Connection &connection : *connections)
                QObject::disconnect(connection);
            connections->clear();
            startingBuiltin_ = false;
            QTimer::singleShot(0, this, &MainWindow::startNextPendingBuiltin);
        };
        if (!view || view->state() != TerminalView::State::Starting) {
            advance();
            return;
        }
        connections->append(connect(view.data(), &TerminalView::stateChanged, this,
                [guard, view, advance]() {
            if (!guard || !view || view->state() != TerminalView::State::Starting)
                advance();
        }));
        connections->append(connect(view.data(), &QObject::destroyed, this,
                [advance]() { advance(); }));
        return;
    }
}

void MainWindow::refreshSavedSession()
{
    SessionLayoutState state;
    for (TabPage *tab : tabs_) {
        if (tab->panes().isEmpty())
            continue;
        SessionTabState saved;
        saved.root = tab->layoutState();
        saved.customTitle = tab->customTitle();
        state.tabs.append(saved);
    }
    state.activeTab = tabs_.isEmpty() || currentTab_ < 0 ? 0
                                                        : qBound(0, currentTab_, tabs_.size() - 1);
    data_.savedSession = state;
}

void MainWindow::scheduleSave()
{
    if (closing_)
        return;
    if (saveTimer_)
        saveTimer_->start();
}

void MainWindow::saveNow(bool showErrors)
{
    if (saveTimer_)
        saveTimer_->stop();
    refreshSavedSession();

    QRect normal = (isMaximized() || isFullScreen() || isMinimized()) ? normalGeometry()
                                                                        : geometry();
    if (normal.isValid() && normal.width() > 0 && normal.height() > 0) {
        data_.window.hasGeometry = true;
        data_.window.x = normal.x();
        data_.window.y = normal.y();
        data_.window.width = normal.width();
        data_.window.height = normal.height();
        data_.window.maximized = isMaximized() || isFullScreen();
    }

    ConfigStore::normalize(&data_);
    QString error;
    if (!ConfigStore::save(configDir_, data_, &error)) {
        if (showErrors)
            showError(QStringLiteral("无法保存配置"), error);
        else
            qWarning("zerminal: %s", qPrintable(error));
    }
}

} // namespace zerminal
