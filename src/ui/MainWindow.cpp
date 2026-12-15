#include "ui/MainWindow.h"

#include "Version.h"
#include "core/ConfigStore.h"
#include "core/SessionLauncher.h"
#include "core/SftpClient.h"
#include "ui/Editors.h"
#include "ui/FramedWindow.h"
#include "ui/IconPainter.h"
#include "ui/ProfileSelectorDialog.h"
#include "ui/SettingsDialog.h"
#include "ui/Theme.h"
#include "ui/TitleBar.h"
#include "ui/ZTabBar.h"

#include <QApplication>
#include <QCloseEvent>
#include <QDir>
#include <QEvent>
#include <QGuiApplication>
#include <QIcon>
#include <QKeySequence>
#include <QLabel>
#include <QMessageBox>
#include <QScreen>
#include <QShortcut>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>

namespace zerminal {

MainWindow::MainWindow(const QString &configDir, const AppConfigData &config,
                       const QString &startupProfile, bool restoreAllowed, QWidget *parent)
    : QWidget(parent)
    , configDir_(QDir::cleanPath(configDir))
    , data_(config)
    , vault_(CredentialVault::vaultFilePath(QDir::cleanPath(configDir)))
    , startupProfile_(startupProfile)
    , restoreAllowed_(restoreAllowed)
{
    setWindowFlags(Qt::Window | Qt::FramelessWindowHint);
    setWindowTitle(QStringLiteral("zerminal"));
    setWindowIcon(QIcon(QStringLiteral(":/icons/zerminal.png")));
    setMinimumSize(820, 560);
    setAttribute(Qt::WA_DeleteOnClose, false);

    ConfigStore::normalize(&data_);
    ThemeManager::instance().setTheme(data_.appearance.themeId);
    buildUi();
    buildShortcuts();
    applyInitialGeometry();
    updateWindowTitle();

    saveTimer_ = new QTimer(this);
    saveTimer_->setSingleShot(true);
    saveTimer_->setInterval(700);
    connect(saveTimer_, &QTimer::timeout, this, [this]() { saveNow(false); });

    QTimer::singleShot(0, this, &MainWindow::performStartup);
}

MainWindow::~MainWindow() = default;

void MainWindow::buildUi()
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    frame_ = new FramedWindow(this);
    root->addWidget(frame_);

    auto *content = new QWidget(frame_);
    content->setAutoFillBackground(false);
    auto *contentLayout = new QVBoxLayout(content);
    contentLayout->setContentsMargins(0, 0, 0, 0);
    contentLayout->setSpacing(0);

    titleBar_ = new TitleBar(content);
    contentLayout->addWidget(titleBar_);

    stack_ = new QStackedWidget(content);
    stack_->setAutoFillBackground(false);
    contentLayout->addWidget(stack_, 1);
    frame_->setContent(content);

    connect(titleBar_, &TitleBar::newTabRequested, this, &MainWindow::newLocalTab);
    connect(titleBar_, &TitleBar::profilesRequested, this, &MainWindow::showProfilesMenu);
    connect(titleBar_, &TitleBar::settingsRequested, this,
            [this]() { showSettings(QStringLiteral("appearance")); });
    connect(titleBar_, &TitleBar::minimizeRequested, this, &QWidget::showMinimized);
    connect(titleBar_, &TitleBar::maximizeToggleRequested, this, &MainWindow::toggleMaximize);
    connect(titleBar_, &TitleBar::closeRequested, this, &QWidget::close);
    connect(titleBar_->tabBar(), &ZTabBar::tabSelected, this, &MainWindow::setCurrentTab);
    connect(titleBar_->tabBar(), &ZTabBar::tabCloseRequested, this, &MainWindow::closeTab);
}

void MainWindow::buildShortcuts()
{
    auto addShortcut = [this](const char *sequence, auto callback) {
        auto *shortcut = new QShortcut(QKeySequence(QString::fromLatin1(sequence)), this);
        shortcut->setContext(Qt::WindowShortcut);
        connect(shortcut, &QShortcut::activated, this, callback);
    };

    addShortcut("Ctrl+Shift+T", [this]() { newLocalTab(); });
    addShortcut("Ctrl+Shift+W", [this]() { closeCurrentPane(); });
    addShortcut("Ctrl+Shift+E", [this]() { splitCurrentPane(Qt::Horizontal); });
    addShortcut("Ctrl+Shift+O", [this]() { splitCurrentPane(Qt::Vertical); });
    addShortcut("Ctrl+,", [this]() { showSettings(QStringLiteral("appearance")); });
    addShortcut("Ctrl+Tab", [this]() { nextTab(1); });
    addShortcut("Ctrl+Shift+Tab", [this]() { nextTab(-1); });
    addShortcut("Ctrl+PgDown", [this]() { nextTab(1); });
    addShortcut("Ctrl+PgUp", [this]() { nextTab(-1); });
    addShortcut("Ctrl+Shift+Left", [this]() { focusPaneDirection(Qt::LeftArrow); });
    addShortcut("Ctrl+Shift+Right", [this]() { focusPaneDirection(Qt::RightArrow); });
    addShortcut("Ctrl+Shift+Up", [this]() { focusPaneDirection(Qt::UpArrow); });
    addShortcut("Ctrl+Shift+Down", [this]() { focusPaneDirection(Qt::DownArrow); });
    addShortcut("Ctrl+Shift+=", [this]() { zoomFont(1); });
    addShortcut("Ctrl+Shift+-", [this]() { zoomFont(-1); });
    addShortcut("Ctrl+Shift+0", [this]() { resetFontSize(); });
}

void MainWindow::applyInitialGeometry()
{
    QScreen *screen = QGuiApplication::primaryScreen();
    if (data_.window.hasGeometry) {
        QRect r(data_.window.x, data_.window.y, data_.window.width, data_.window.height);
        QScreen *target = QGuiApplication::screenAt(r.center());
        if (!target)
            target = screen;
        if (target) {
            const QRect avail = target->availableGeometry();
            const int w = qMin(qMax(r.width(), minimumWidth()), avail.width());
            const int h = qMin(qMax(r.height(), minimumHeight()), avail.height());
            const int x = qBound(avail.left(), r.x(), avail.left() + qMax(0, avail.width() - w));
            const int y = qBound(avail.top(), r.y(), avail.top() + qMax(0, avail.height() - h));
            setGeometry(x, y, w, h);
            return;
        }
    }
    if (screen) {
        const QRect avail = screen->availableGeometry();
        const int w = qMin(1180, avail.width());
        const int h = qMin(760, avail.height());
        resize(w, h);
        move(avail.left() + (avail.width() - w) / 2, avail.top() + (avail.height() - h) / 2);
    } else {
        resize(1180, 760);
    }
}

void MainWindow::showWindow()
{
    show();
    if (data_.window.maximized)
        showMaximized();
    raise();
    activateWindow();
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (!closing_) {
        closing_ = true;
        if (saveTimer_)
            saveTimer_->stop();
        saveNow(false);
    }
    event->accept();
}

void MainWindow::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::WindowStateChange) {
        const bool maximized = isMaximized() || isFullScreen();
        if (frame_)
            frame_->setMaximizedState(maximized);
        if (titleBar_)
            titleBar_->setMaximized(isMaximized());
    }
}

TabPage *MainWindow::currentTab() const
{
    if (currentTab_ < 0 || currentTab_ >= tabs_.size())
        return nullptr;
    return tabs_.at(currentTab_);
}

int MainWindow::indexOfTab(TabPage *page) const
{
    return tabs_.indexOf(page);
}

void MainWindow::refreshTabBar()
{
    QVector<TabInfo> infos;
    infos.reserve(tabs_.size());
    for (TabPage *page : tabs_)
        infos.append(page->tabInfo());
    titleBar_->tabBar()->setTabs(infos, currentTab_);
    updateWindowTitle();
}

void MainWindow::refreshTab(TabPage *page)
{
    const int index = indexOfTab(page);
    if (index < 0)
        return;
    titleBar_->tabBar()->updateTab(index, page->tabInfo());
    if (index == currentTab_)
        updateWindowTitle();
}

void MainWindow::updateWindowTitle()
{
    TabPage *page = currentTab();
    if (!page) {
        setWindowTitle(QStringLiteral("zerminal"));
        return;
    }
    setWindowTitle(QStringLiteral("%1 — zerminal").arg(page->tabTitle()));
}

void MainWindow::connectTab(TabPage *page)
{
    connect(page, &TabPage::splitRequested, this,
            [this, page](Pane *source, Qt::Orientation orientation, SessionRequest request) {
                onSplitRequested(page, source, orientation, request);
            });
    connect(page, &TabPage::reconnectRequested, this, &MainWindow::onReconnectRequested);
    connect(page, &TabPage::closeRequested, this, [this](TabPage *tab) {
        const int index = indexOfTab(tab);
        if (index >= 0)
            closeTab(index);
    });
    connect(page, &TabPage::titleChanged, this, [this](TabPage *tab) { refreshTab(tab); });
    connect(page, &TabPage::stateChanged, this, [this](TabPage *tab) {
        refreshTab(tab);
        scheduleSave();
    });
}

void MainWindow::addTabPage(TabPage *page, bool select)
{
    if (!page)
        return;
    connectTab(page);
    tabs_.append(page);
    stack_->addWidget(page);
    refreshTabBar();
    if (select) {
        setCurrentTab(tabs_.size() - 1);
        scheduleSave();
    }
}

void MainWindow::setCurrentTab(int index)
{
    if (index < 0 || index >= tabs_.size())
        return;
    currentTab_ = index;
    stack_->setCurrentIndex(index);
    titleBar_->tabBar()->setCurrentIndex(index);
    updateWindowTitle();
    QPointer<TabPage> guard(tabs_.at(index));
    QTimer::singleShot(0, this, [this, guard]() {
        if (guard && tabs_.value(currentTab_) == guard.data() && guard->isVisible())
            guard->focusActivePane();
    });
}

void MainWindow::closeTab(int index)
{
    if (index < 0 || index >= tabs_.size())
        return;
    TabPage *page = tabs_.takeAt(index);
    disconnect(page, nullptr, this, nullptr);
    stack_->removeWidget(page);
    page->hide();
    page->deleteLater();
    if (tabs_.isEmpty()) {
        currentTab_ = -1;
        titleBar_->tabBar()->setTabs({}, -1);
        updateWindowTitle();
        close();
        return;
    }
    const bool wasCurrent = (index == currentTab_);
    int newCurrent = wasCurrent ? qMin(index, tabs_.size() - 1)
                                : (currentTab_ > index ? currentTab_ - 1 : currentTab_);
    currentTab_ = -1;
    refreshTabBar();
    setCurrentTab(newCurrent);
    scheduleSave();
}

Pane *MainWindow::createBlankPane(const SessionRequest &request)
{
    auto *pane = new Pane(request);
    pane->setPromptHandler([this](const SshPromptRequest &prompt) {
        return handleSshPrompt(prompt);
    });
    connect(pane, &Pane::sftpRequested, this, &MainWindow::openSftpPanel);
    pane->applySettings(data_.appearance, data_.terminal);
    return pane;
}

bool MainWindow::openNewTab(const SessionRequest &request, QString *errorOut)
{
    const LaunchResult launch = SessionLauncher::create(request, data_, QStringLiteral(ZERMINAL_VERSION_STRING));
    if (!launch.ok) {
        if (errorOut)
            *errorOut = launch.error;
        return false;
    }
    Pane *pane = createBlankPane(request);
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
    if (!openNewTab(SessionRequest::ssh(profileId), &error))
        showError(QStringLiteral("无法打开 SSH 主机"), error);
}

void MainWindow::closeCurrentPane()
{
    TabPage *tab = currentTab();
    if (!tab)
        return;
    if (Pane *pane = tab->activePane())
        tab->closePane(pane);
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
    const LaunchResult launch = SessionLauncher::create(request, data_, QStringLiteral(ZERMINAL_VERSION_STRING));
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
    TabPage *owner = nullptr;
    for (TabPage *tab : tabs_) {
        if (tab->panes().contains(pane)) {
            owner = tab;
            break;
        }
    }
    if (!owner)
        return;
    const LaunchResult launch = SessionLauncher::create(pane->request(), data_,
                                                        QStringLiteral(ZERMINAL_VERSION_STRING));
    if (!launch.ok) {
        showError(QStringLiteral("无法重新连接"), launch.error);
        return;
    }
    pane->startSession(launch.spec);
    if (currentTab() == owner)
        pane->focusTerminal();
    scheduleSave();
}

void MainWindow::openSftpPanel(Pane *pane)
{
    if (!pane || pane->request().isLocal)
        return;
    const SshProfile *profile = nullptr;
    for (const SshProfile &candidate : data_.profiles) {
        if (candidate.id == pane->request().profileId) {
            profile = &candidate;
            break;
        }
    }
    if (!profile) {
        showError(QStringLiteral("无法打开 SFTP"), QStringLiteral("找不到对应的 SSH 主机配置"));
        return;
    }

    SftpLaunchSpec spec;
    spec.profile = *profile;
    spec.sshSettings = data_.ssh;
    spec.initialDirectory = pane->currentDirectory();
    for (const QString &jumpId : profile->jumpHostIds) {
        const JumpHost *found = nullptr;
        for (const JumpHost &jump : data_.jumpHosts) {
            if (jump.id == jumpId) {
                found = &jump;
                break;
            }
        }
        if (!found) {
            showError(QStringLiteral("无法打开 SFTP"),
                      QStringLiteral("SSH 主机“%1”引用的跳板机已不存在").arg(profile->name));
            return;
        }
        spec.jumpHosts.append(*found);
    }
    const QByteArray knownHostsOverride = qgetenv("ZERMINAL_KNOWN_HOSTS");
    if (!knownHostsOverride.isEmpty())
        spec.knownHostsPath = QString::fromLocal8Bit(knownHostsOverride);

    if (ConfigStore::normalizedSshBackend(profile->backend) == QLatin1String("builtin")) {
        QString error;
        if (!SessionLauncher::buildBuiltinPlan(*profile, data_, &spec.builtinPlan, &error)) {
            showError(QStringLiteral("无法打开 SFTP"), error);
            return;
        }
        spec.useSystemSftp = false;
    } else {
        spec.useSystemSftp = true;
    }
    pane->openSftpPanel(spec);
}

void MainWindow::focusPaneDirection(Qt::ArrowType direction)
{
    if (TabPage *tab = currentTab())
        tab->focusPaneInDirection(direction);
}

void MainWindow::nextTab(int delta)
{
    if (tabs_.size() <= 1)
        return;
    const int count = tabs_.size();
    setCurrentTab((currentTab_ + delta + count) % count);
}

void MainWindow::zoomFont(int delta)
{
    const int size = qBound(8, data_.appearance.fontSize + delta, 48);
    if (size == data_.appearance.fontSize)
        return;
    data_.appearance.fontSize = size;
    for (TabPage *tab : tabs_)
        tab->applySettings(data_.appearance, data_.terminal);
    scheduleSave();
}

void MainWindow::resetFontSize()
{
    if (data_.appearance.fontSize == 14)
        return;
    data_.appearance.fontSize = 14;
    for (TabPage *tab : tabs_)
        tab->applySettings(data_.appearance, data_.terminal);
    scheduleSave();
}

void MainWindow::toggleMaximize()
{
    if (isMaximized() || isFullScreen())
        showNormal();
    else
        showMaximized();
}

void MainWindow::showError(const QString &title, const QString &message)
{
    QMessageBox::warning(this, title, message);
}

void MainWindow::showSettings(const QString &page)
{
    SettingsDialog dialog(data_, &vault_, configDir_, this, page);
    const int result = dialog.exec();
    if (result == QDialog::Accepted)
        applySettingsData(dialog.data());
}

void MainWindow::showProfilesMenu()
{
    ProfileSelectorDialog dialog(data_.profiles, this);
    dialog.exec();
    switch (dialog.choice()) {
    case ProfileSelectorDialog::Choice::Profile:
        openProfileTab(dialog.profileId());
        break;
    case ProfileSelectorDialog::Choice::CreateProfile:
        createProfile();
        break;
    case ProfileSelectorDialog::Choice::ManageProfiles:
        showSettings(QStringLiteral("hosts"));
        break;
    case ProfileSelectorDialog::Choice::None:
        break;
    }
}

void MainWindow::applySettingsData(const AppConfigData &data)
{
    data_.appearance = data.appearance;
    data_.terminal = data.terminal;
    data_.ssh = data.ssh;
    data_.session = data.session;
    data_.profiles = data.profiles;
    data_.jumpHosts = data.jumpHosts;
    ConfigStore::normalize(&data_);
    ThemeManager::instance().setTheme(data_.appearance.themeId);
    for (TabPage *tab : tabs_)
        tab->applySettings(data_.appearance, data_.terminal);
    saveNow(true);
}

void MainWindow::createProfile()
{
    SshProfile fresh;
    ProfileEditorDialog dialog(fresh, data_.jumpHosts,
                               ConfigStore::profileGroupNames(data_.profiles), this);
    if (dialog.exec() != QDialog::Accepted)
        return;
    SshProfile profile = dialog.profile();
    if (profile.id.isEmpty())
        profile.id = ConfigStore::newId();
    data_.profiles.append(profile);
    ConfigStore::normalize(&data_);
    scheduleSave();
}

SshPromptResponse MainWindow::handleSshPrompt(const SshPromptRequest &request)
{
    if (request.type == SshPromptRequest::HostKeyUnknown) {
        HostKeyPromptDialog dialog(request, this);
        if (dialog.exec() == QDialog::Accepted)
            return dialog.response();
        return SshPromptResponse();
    }

    const bool passwordLike = request.type == SshPromptRequest::Password
        || request.type == SshPromptRequest::Passphrase;
    if (!request.vaultKey.isEmpty()) {
        if (vault_.exists() && !vault_.isUnlocked()) {
            VaultPasswordDialog unlock(VaultPasswordDialog::Mode::Unlock, &vault_, this);
            unlock.exec();
        }
        if (vault_.isUnlocked() && vault_.contains(request.vaultKey) && passwordLike) {
            SshPromptResponse response;
            response.accepted = true;
            response.secret = vault_.secret(request.vaultKey);
            return response;
        }
    }

    SecretPromptDialog dialog(request, this);
    if (dialog.exec() != QDialog::Accepted)
        return SshPromptResponse();
    SshPromptResponse response = dialog.response();
    if (response.remember && !request.vaultKey.isEmpty())
        saveVaultSecret(request.vaultKey, response.secret);
    return response;
}

bool MainWindow::saveVaultSecret(const QString &key, const QString &secret)
{
    if (!vault_.exists()) {
        VaultPasswordDialog create(VaultPasswordDialog::Mode::Create, &vault_, this);
        if (create.exec() != QDialog::Accepted)
            return false;
    }
    if (!vault_.isUnlocked()) {
        VaultPasswordDialog unlock(VaultPasswordDialog::Mode::Unlock, &vault_, this);
        if (unlock.exec() != QDialog::Accepted)
            return false;
    }
    QString error;
    const bool ok = vault_.setSecret(key, secret, &error);
    if (!ok && !error.isEmpty())
        showError(QStringLiteral("无法保存到密码保险库"), error);
    return ok;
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
        spec.backend = ConfigStore::normalizedSshBackend(profile.backend) == QLatin1String("builtin")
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
    if (!out)
        return;
    if (!node.isSplit) {
        out->append(node.request);
        return;
    }
    for (const SessionNodeState &child : node.children)
        collectLeafRequests(child, out);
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
            newLocalTab();
        return;
    }

    if (restoreAllowed_ && data_.session.restoreOnStartup
        && !data_.savedSession.tabs.isEmpty()) {
        restoreSavedSession();
        if (tabs_.isEmpty())
            newLocalTab();
        if (!pendingBuiltinStarts_.isEmpty())
            startNextPendingBuiltin();
        return;
    }

    newLocalTab();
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
            const LaunchResult result =
                SessionLauncher::create(request, data_, QStringLiteral(ZERMINAL_VERSION_STRING));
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
    if (startingBuiltin_)
        return;
    while (!pendingBuiltinStarts_.isEmpty()) {
        const auto item = pendingBuiltinStarts_.takeFirst();
        Pane *pane = item.first.data();
        if (!pane)
            continue;
        startingBuiltin_ = true;
        QPointer<Pane> guard(pane);
        pane->startSession(item.second);
        auto *timer = new QTimer(this);
        timer->setInterval(30);
        connect(timer, &QTimer::timeout, this, [this, timer, guard]() {
            if (!guard || guard->view()->state() != TerminalView::State::Starting) {
                timer->stop();
                timer->deleteLater();
                startingBuiltin_ = false;
                QTimer::singleShot(0, this, &MainWindow::startNextPendingBuiltin);
            }
        });
        timer->start();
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
