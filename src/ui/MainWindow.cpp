#include "ui/MainWindow.h"

#include "Version.h"
#include "core/ConfigStore.h"
#include "core/Logging.h"
#include "core/SecureMemory.h"
#include "core/SessionLauncher.h"
#include "core/SftpClient.h"
#include "core/SplitTreeModel.h"
#include "core/SshEndpointKey.h"
#include "core/SshTunnelManager.h"
#include "ui/Editors.h"
#include "ui/FramedWindow.h"
#include "ui/HomePage.h"
#include "ui/HostTreeDrawer.h"
#include "ui/HostTreeSidebar.h"
#include "ui/IconPainter.h"
#include "ui/ProfileSelectorDialog.h"
#include "ui/SettingsDialog.h"
#include "ui/ShortcutUtils.h"
#include "ui/Theme.h"
#include "core/ShortcutModel.h"
#include "ui/TitleBar.h"
#include "ui/TunnelDialogs.h"
#include "ui/WorkspaceStatusBar.h"
#include "ui/WorkspaceToolBar.h"
#include "ui/ZDialog.h"
#include "ui/ZTabBar.h"

#include <QApplication>
#include <QAction>
#include <QCloseEvent>
#include <QDateTime>
#include <QDir>
#include <QEvent>
#include <QScopeGuard>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIcon>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScreen>
#include <QShortcut>
#include <QShowEvent>
#include <QSplitter>
#include <QStackedWidget>
#include <QTextEdit>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace zerminal {

MainWindow::MainWindow(const QString &configDir, const AppConfigData &config,
                       const QString &startupProfile, bool restoreAllowed, QWidget *parent)
    : QWidget(parent)
    , configDir_(QDir::cleanPath(configDir))
    , configRepository_(QDir::cleanPath(configDir), config, this)
    , data_(configRepository_.mutableData())
    , vault_(CredentialVault::vaultFilePath(QDir::cleanPath(configDir)))
    , promptService_(vault_, this)
    , startupProfile_(startupProfile)
    , restoreAllowed_(restoreAllowed)
    , autoReconnect_(this)
    , tunnelCoordinator_(&configRepository_, nullptr, this)
{
#ifdef Q_OS_MACOS
    // Keep the default native titlebar and traffic lights.  The custom tab
    // strip below the titlebar is still a frameless-looking toolbar, but it
    // is no longer responsible for drawing the window frame.
#else
    setWindowFlags(Qt::Window | Qt::FramelessWindowHint);
#endif
    setWindowTitle(QStringLiteral("Zerminal"));
    setWindowIcon(QIcon(QStringLiteral(":/icons/zerminal.png")));
    setMinimumSize(820, 560);
    setAttribute(Qt::WA_DeleteOnClose, false);

    ConfigStore::normalize(&data_);
    tunnelManager_ = new SshTunnelManager(this);
    tunnelManager_->setControlPathLookup(
        [this](const SshProfile &profile, const QVector<JumpHost> &jumps) {
            return activeTerminalControlPath(profile, jumps);
        });
    QPointer<MainWindow> selfForManager(this);
    tunnelManager_->setPromptHandler(
        [selfForManager](const SshPromptRequest &request,
                         SshPromptResponseCallback callback,
                         SshPromptCancelledCallback isCancelled) {
            if (selfForManager) {
                selfForManager->promptService_.handleAsync(
                    request, std::move(callback), std::move(isCancelled));
            } else if (callback) {
                callback(SshPromptResponse());
            }
        });
    connect(tunnelManager_, &SshTunnelManager::tunnelStateChanged, this,
            &MainWindow::onTunnelStateChanged);
    tunnelCoordinator_.setTunnelManager(tunnelManager_);
    QPointer<MainWindow> selfForCoords(this);
    tunnelCoordinator_.setCallbacks({
        [selfForCoords]() { return !selfForCoords || selfForCoords->closing_; },
        [selfForCoords]() {
            return !selfForCoords || selfForCoords->exitPromptsBlocked_;
        },
        [selfForCoords](const QString &profileId) {
            return selfForCoords && selfForCoords->profileHasStartingTerminal(profileId);
        },
        [selfForCoords](const QString &profileId) {
            return selfForCoords && selfForCoords->profileHasActiveTerminal(profileId);
        },
        [selfForCoords](const QString &profileId) {
            if (selfForCoords)
                selfForCoords->openProfileTab(profileId);
        },
    });
    autoReconnect_.setCallbacks({
        [selfForCoords]() {
            return !selfForCoords || selfForCoords->closing_
                || selfForCoords->exitPromptsBlocked_;
        },
        [selfForCoords]() {
            return selfForCoords ? selfForCoords->data_.session : SessionSettings();
        },
        [selfForCoords](QObject *target, const QString &message) {
            auto *pane = qobject_cast<Pane *>(target);
            if (pane && pane->view())
                pane->view()->setAutoReconnectStatus(message);
        },
        [selfForCoords](QObject *target) {
            auto *pane = qobject_cast<Pane *>(target);
            if (pane && pane->view())
                pane->view()->clearAutoReconnectStatus();
        },
        [selfForCoords](QObject *target) {
            auto *pane = qobject_cast<Pane *>(target);
            if (!selfForCoords || !pane || !pane->view())
                return true;
            const LaunchResult launch = selfForCoords->createLaunch(pane->request());
            if (!launch.ok || !pane->startSession(launch.spec))
                return false;
            selfForCoords->scheduleSave();
            return true;
        },
    });
    ThemeManager::instance().setTheme(data_.appearance.themeId);
    initializeHostTreeState();
    buildUi();
    buildShortcuts();
    refreshShortcutBindings();
#ifdef Q_OS_MACOS
    buildMacMenuBar();
#endif
    applyInitialGeometry();
    updateWindowTitle();

    saveTimer_ = new QTimer(this);
    saveTimer_->setSingleShot(true);
    saveTimer_->setInterval(700);
    connect(saveTimer_, &QTimer::timeout, this, [this]() { saveNow(false); });

    vaultLastActivityMs_ = QDateTime::currentMSecsSinceEpoch();
    qApp->installEventFilter(this);
    vaultAutoLockTimer_ = new QTimer(this);
    vaultAutoLockTimer_->setInterval(15000);
    connect(vaultAutoLockTimer_, &QTimer::timeout, this, [this]() {
        if (!vault_.isUnlocked() || data_.vault.autoLockMinutes <= 0)
            return;
        const qint64 limitMs =
            static_cast<qint64>(data_.vault.autoLockMinutes) * 60LL * 1000LL;
        if (QDateTime::currentMSecsSinceEpoch() - vaultLastActivityMs_ >= limitMs) {
            vault_.lock();
            refreshWorkspaceStatusBar();
        }
    });
    vaultAutoLockTimer_->start();

    QTimer::singleShot(0, this, [this]() {
        performStartup();
        QTimer::singleShot(900, this, &MainWindow::startAutoStartTunnels);
    });
}

MainWindow::~MainWindow()
{
    closing_ = true;
    exitPromptsBlocked_ = true;
    promptService_.setBlocked(true);
    stopHostTreeAnimation();
    if (settingsDialog_) {
        QWidget *dialog = settingsDialog_.data();
        settingsDialog_.clear();
        if (dialog)
            dialog->close();
    }
    cancelAllAutoReconnects(false);
    if (tunnelManagerWindow_) {
        QWidget *dialog = tunnelManagerWindow_.data();
        tunnelManagerWindow_.clear();
        if (dialog) {
            QObject::disconnect(dialog, nullptr, this, nullptr);
            if (tunnelManager_)
                QObject::disconnect(tunnelManager_, nullptr, dialog, nullptr);
            delete dialog;
        }
    }
    if (tunnelManager_) {
        tunnelManager_->disconnect(this);
        tunnelManager_->stopAll(false);
    }
#ifdef Q_OS_MACOS
    delete macMenuBar_;
    macMenuBar_ = nullptr;
#endif
}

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

    workspaceToolBar_ = new WorkspaceToolBar(content);
    contentLayout->addWidget(workspaceToolBar_);

    bodySplitter_ = new QSplitter(Qt::Horizontal, content);
    bodySplitter_->setObjectName(QStringLiteral("mainBodySplitter"));
    bodySplitter_->setChildrenCollapsible(false);
    bodySplitter_->setHandleWidth(4);
    bodySplitter_->setOpaqueResize(true);

    hostTreeDrawer_ = new HostTreeDrawer(bodySplitter_);
    hostTreeSidebar_ = new HostTreeSidebar(&configRepository_, hostTreeDrawer_);
    hostTreeDrawer_->setPanel(hostTreeSidebar_);
    hostTreeDrawer_->setAnimating(false, 0);
    hostTreeDrawer_->hide();
    bodySplitter_->addWidget(hostTreeDrawer_);

    stack_ = new QStackedWidget(bodySplitter_);
    stack_->setAutoFillBackground(false);
    stack_->setMinimumWidth(420);
    bodySplitter_->addWidget(stack_);
    bodySplitter_->setStretchFactor(0, 0);
    bodySplitter_->setStretchFactor(1, 1);
    contentLayout->addWidget(bodySplitter_, 1);

    workspaceStatusBar_ = new WorkspaceStatusBar(content);
    contentLayout->addWidget(workspaceStatusBar_);

    homePage_ = new HomePage(stack_);
    stack_->addWidget(homePage_);
    stack_->setCurrentWidget(homePage_);

    frame_->setContent(content);

    hostTreeWidthPersistTimer_ = new QTimer(this);
    hostTreeWidthPersistTimer_->setSingleShot(true);
    hostTreeWidthPersistTimer_->setInterval(180);
    connect(hostTreeWidthPersistTimer_, &QTimer::timeout, this,
            &MainWindow::persistHostTreeWidth);

    connect(bodySplitter_, &QSplitter::splitterMoved, this,
            [this](int, int) {
                if (hostTreeAnimationMode_ != HostTreeAnimationMode::None
                    || !hostTreeOpen_ || !bodySplitter_) {
                    return;
                }
                const QList<int> sizes = bodySplitter_->sizes();
                if (sizes.size() >= 2 && sizes.at(0) > 0) {
                    hostTreeWidth_ = qBound(kHostTreeWidthMin, sizes.at(0),
                                            kHostTreeWidthMax);
                    syncTitleBarTabOffset(sizes.at(0));
                    if (hostTreeWidthPersistTimer_)
                        hostTreeWidthPersistTimer_->start();
                }
            });
    connect(hostTreeSidebar_, &HostTreeSidebar::collapsedGroupsChanged, this,
            &MainWindow::persistCollapsedProfileGroups);
    connect(hostTreeSidebar_, &HostTreeSidebar::closeRequested, this,
            [this]() {
                closeHostTreeSidebar(true);
                focusCurrentPane();
            });
    connect(hostTreeSidebar_, &HostTreeSidebar::profileActivated, this,
            &MainWindow::openProfileTab);
    connect(hostTreeSidebar_, &HostTreeSidebar::profileProxyRequested, this,
            &MainWindow::openProfileTabWithProxy);
    connect(hostTreeSidebar_, &HostTreeSidebar::editProfileRequested, this,
            &MainWindow::editProfile);
    connect(hostTreeSidebar_, &HostTreeSidebar::duplicateProfileRequested, this,
            &MainWindow::duplicateProfile);
    connect(hostTreeSidebar_, &HostTreeSidebar::deleteProfileRequested, this,
            &MainWindow::deleteProfile);
    connect(hostTreeSidebar_, &HostTreeSidebar::createProfileRequested, this,
            [this](const QString &group) { createProfile(group); });
    connect(hostTreeSidebar_, &HostTreeSidebar::renameGroupRequested, this,
            &MainWindow::renameProfileGroup);
    connect(hostTreeSidebar_, &HostTreeSidebar::quickConnectRequested, this,
            &MainWindow::quickConnect);
    connect(hostTreeSidebar_, &HostTreeSidebar::tunnelManagerRequested, this,
            &MainWindow::showTunnelManager);
    connect(hostTreeSidebar_, &HostTreeSidebar::manageHostsRequested, this,
            [this]() { showSettings(QStringLiteral("hosts")); });

    connect(titleBar_, &TitleBar::newTabRequested, this, &MainWindow::newLocalTab);
    connect(titleBar_, &TitleBar::profilesRequested, this,
            &MainWindow::toggleHostTreeSidebar);
    connect(titleBar_, &TitleBar::settingsRequested, this,
            [this]() { showSettings(QStringLiteral("appearance")); });
    connect(titleBar_, &TitleBar::minimizeRequested, this, &QWidget::showMinimized);
    connect(titleBar_, &TitleBar::maximizeToggleRequested, this, &MainWindow::toggleMaximize);
    connect(titleBar_, &TitleBar::closeRequested, this, &QWidget::close);
    connect(titleBar_->tabBar(), &ZTabBar::tabSelected, this, &MainWindow::setCurrentTab);
    connect(titleBar_->tabBar(), &ZTabBar::tabMoveRequested, this, &MainWindow::moveTab);
    connect(titleBar_->tabBar(), &ZTabBar::tabCloseRequested, this,
            [this](int index) { closeTab(index); });
    connect(titleBar_->tabBar(), &ZTabBar::tabContextMenuRequested, this,
            &MainWindow::showTabContextMenu);

    connect(workspaceToolBar_, &WorkspaceToolBar::quickConnectRequested, this,
            &MainWindow::quickConnect);
    connect(workspaceToolBar_, &WorkspaceToolBar::newHostRequested, this,
            [this]() { createProfile(); });
    connect(workspaceToolBar_, &WorkspaceToolBar::newLocalTerminalRequested, this,
            &MainWindow::newLocalTab);
    connect(workspaceToolBar_, &WorkspaceToolBar::reconnectRequested, this,
            [this]() {
                TabPage *tab = currentTab();
                Pane *pane = tab ? tab->activePane() : nullptr;
                if (pane)
                    onReconnectRequested(pane);
            });
    connect(workspaceToolBar_, &WorkspaceToolBar::duplicateTabRequested, this,
            [this]() {
                TabPage *tab = currentTab();
                if (tab)
                    duplicateTab(indexOfTab(tab));
            });
    connect(workspaceToolBar_, &WorkspaceToolBar::sftpRequested, this,
            [this]() {
                TabPage *tab = currentTab();
                Pane *pane = tab ? tab->activePane() : nullptr;
                if (pane)
                    openSftpPanel(pane);
            });
    connect(workspaceToolBar_, &WorkspaceToolBar::findRequested, this,
            [this]() {
                TabPage *tab = currentTab();
                Pane *pane = tab ? tab->activePane() : nullptr;
                if (pane)
                    pane->openSearch();
            });
    connect(workspaceToolBar_, &WorkspaceToolBar::tunnelManagerRequested, this,
            &MainWindow::showTunnelManager);
    connect(workspaceToolBar_, &WorkspaceToolBar::splitRequested, this,
            [this](Qt::Orientation orientation) { splitCurrentPane(orientation); });
    connect(workspaceToolBar_, &WorkspaceToolBar::zoomOutRequested, this,
            [this]() { zoomFont(-1); });
    connect(workspaceToolBar_, &WorkspaceToolBar::zoomInRequested, this,
            [this]() { zoomFont(1); });

    connect(homePage_, &HomePage::newTerminalRequested, this, &MainWindow::newLocalTab);
    connect(homePage_, &HomePage::profilesRequested, this,
            [this]() { showHostTreeSidebar(true); });
    connect(homePage_, &HomePage::settingsRequested, this,
            [this]() { showSettings(QStringLiteral("appearance")); });
    connect(homePage_, &HomePage::shortcutsRequested, this,
            [this]() { showSettings(QStringLiteral("shortcuts")); });
    connect(homePage_, &HomePage::aboutRequested, this, &MainWindow::showAbout);

    connect(workspaceStatusBar_, &WorkspaceStatusBar::reconnectRequested, this,
            [this]() {
                TabPage *tab = currentTab();
                Pane *pane = tab ? tab->activePane() : nullptr;
                if (pane && pane->view() && !pane->view()->isSessionActive())
                    onReconnectRequested(pane);
            });
    connect(workspaceStatusBar_, &WorkspaceStatusBar::editProfileRequested, this,
            &MainWindow::editProfile);
    connect(workspaceStatusBar_, &WorkspaceStatusBar::proxyReconnectRequested, this,
            [this]() {
                TabPage *tab = currentTab();
                Pane *pane = tab ? tab->activePane() : nullptr;
                if (pane)
                    onReconnectWithProxyRequested(pane);
            });
    connect(workspaceStatusBar_, &WorkspaceStatusBar::tunnelManagerRequested, this,
            &MainWindow::showTunnelManager);
    connect(workspaceStatusBar_, &WorkspaceStatusBar::zoomResetRequested, this,
            &MainWindow::resetFontSize);
    connect(workspaceStatusBar_, &WorkspaceStatusBar::vaultActionRequested, this,
            [this]() {
                if (!vault_.exists()) {
                    showSettings(QStringLiteral("vault"));
                    return;
                }
                if (vault_.isUnlocked()) {
                    vault_.lock();
                    refreshWorkspaceStatusBar();
                    return;
                }
                QPointer<MainWindow> self(this);
                VaultPasswordDialog dialog(VaultPasswordDialog::Mode::Unlock, &vault_);
                dialog.setCenterAnchor(this);
                if (dialog.exec() == QDialog::Accepted && self) {
                    self->vaultLastActivityMs_ = QDateTime::currentMSecsSinceEpoch();
                    self->refreshWorkspaceStatusBar();
                }
            });
    connect(&configRepository_, &ConfigRepository::profilesChanged, this,
            &MainWindow::refreshWorkspaceStatusBar);
    connect(&configRepository_, &ConfigRepository::tunnelsChanged, this,
            &MainWindow::refreshWorkspaceStatusBar);
    applyChromeVisibility();
    refreshWorkspaceStatusBar();
    refreshShortcutBindings();
}

void MainWindow::buildShortcuts()
{
    // All configurable desktop shortcuts are owned by this list.  They are
    // rebuilt whenever the Shortcuts settings change.
    const struct Action {
        QString id;
        std::function<void()> callback;
    } actions[] = {
        {QStringLiteral("new-local"), [this]() { newLocalTab(); }},
        {QStringLiteral("close-pane"), [this]() { closeCurrentPane(); }},
        {QStringLiteral("reopen-tab"), [this]() { reopenClosedTab(); }},
        {QStringLiteral("split-right"), [this]() { splitCurrentPane(Qt::Horizontal); }},
        {QStringLiteral("split-down"), [this]() { splitCurrentPane(Qt::Vertical); }},
        {QStringLiteral("focus-left"), [this]() { focusPaneDirection(Qt::LeftArrow); }},
        {QStringLiteral("focus-right"), [this]() { focusPaneDirection(Qt::RightArrow); }},
        {QStringLiteral("focus-up"), [this]() { focusPaneDirection(Qt::UpArrow); }},
        {QStringLiteral("focus-down"), [this]() { focusPaneDirection(Qt::DownArrow); }},
        {QStringLiteral("toggle-maximize-pane"), [this]() {
            if (TabPage *tab = currentTab())
                tab->togglePaneMaximize();
        }},
        {QStringLiteral("next-tab"), [this]() { nextTab(1); }},
        {QStringLiteral("previous-tab"), [this]() { nextTab(-1); }},
        {QStringLiteral("rename-tab"), [this]() {
            if (TabPage *tab = currentTab())
                renameTab(indexOfTab(tab));
        }},
        {QStringLiteral("settings"), [this]() { showSettings(QStringLiteral("appearance")); }},
        {QStringLiteral("zoom-in"), [this]() { zoomFont(1); }},
        {QStringLiteral("zoom-out"), [this]() { zoomFont(-1); }},
        {QStringLiteral("zoom-reset"), [this]() { resetFontSize(); }},
        {QStringLiteral("find"), [this]() {
            TabPage *tab = currentTab();
            if (Pane *pane = tab ? tab->activePane() : nullptr)
                pane->openSearch();
        }},
    };
    for (const Action &action : actions)
        shortcutActions_.insert(action.id, action.callback);
}

void MainWindow::refreshShortcutBindings()
{
    for (QShortcut *shortcut : shortcutObjects_) {
        shortcut->setEnabled(false);
        shortcut->setKey(QKeySequence());
        shortcut->deleteLater();
    }
    shortcutObjects_.clear();
    for (auto it = shortcutActions_.constBegin(); it != shortcutActions_.constEnd(); ++it) {
        const QStringList keys = effectiveShortcutKeys(it.key(), data_.shortcuts.value(it.key()));
        for (const QString &key : keys) {
            auto *shortcut = new QShortcut(QKeySequence(key), this);
            shortcut->setContext(Qt::WindowShortcut);
            shortcut->setEnabled(true);
            connect(shortcut, &QShortcut::activated, this, it.value());
            shortcutObjects_.append(shortcut);
        }
    }
    if (titleBar_)
        titleBar_->setShortcutConfig(data_.shortcuts);
    if (workspaceToolBar_)
        workspaceToolBar_->setShortcutConfig(data_.shortcuts);
    for (TabPage *tab : tabs_) {
        for (Pane *pane : tab->panes())
            pane->applyShortcutSettings(data_.shortcuts);
    }
    for (auto it = shortcutMenuActions_.constBegin(); it != shortcutMenuActions_.constEnd(); ++it) {
        if (it.value())
            it.value()->setShortcut(shortcutSequence(it.key()));
    }
}

QKeySequence MainWindow::shortcutSequence(const QString &actionId) const
{
    const QStringList keys = effectiveShortcutKeys(actionId, data_.shortcuts.value(actionId));
    return keys.isEmpty() ? QKeySequence() : QKeySequence(keys.first());
}

#ifdef Q_OS_MACOS
void MainWindow::buildMacMenuBar()
{
    macMenuBar_ = new QMenuBar(nullptr);
    macMenuBar_->setAttribute(Qt::WA_QuitOnClose, false);
    macMenuBar_->setNativeMenuBar(true);

    auto addAction = [this](QMenu *menu, const QString &label, const QKeySequence &shortcut,
                            auto callback) {
        QAction *action = menu->addAction(label);
        action->setShortcut(shortcut);
        connect(action, &QAction::triggered, this, [callback](bool) { callback(); });
        return action;
    };
    // Main-window commands must not act on the terminal behind a modal
    // settings or prompt dialog.  Application-level actions (Quit and the
    // focus-aware Copy/Paste/Select All handlers) bypass this wrapper.
    auto addMainAction = [&addAction](QMenu *menu, const QString &label,
                                      const QKeySequence &shortcut, auto callback) {
        return addAction(menu, label, shortcut, [callback]() {
            if (QApplication::activeModalWidget())
                return;
            callback();
        });
    };
    // Menu items bound to a configurable action are remembered so that a
    // shortcut change in settings also updates the native menu.
    auto addShortcutAction = [this, &addMainAction](QMenu *menu, const QString &label,
                                                    const QString &actionId, auto callback) {
        QAction *action = addMainAction(menu, label, shortcutSequence(actionId), callback);
        shortcutMenuActions_.insert(actionId, action);
        return action;
    };

    QMenu *fileMenu = macMenuBar_->addMenu(QStringLiteral("文件"));
    addShortcutAction(fileMenu, QStringLiteral("新建本地终端"), QStringLiteral("new-local"),
                      [this]() { newLocalTab(); });
    addMainAction(fileMenu, QStringLiteral("配置与连接…"), QKeySequence(),
              [this]() { showProfilesMenu(); });
    addMainAction(fileMenu, QStringLiteral("快速连接…"), QKeySequence(),
              [this]() { quickConnect(); });
    addMainAction(fileMenu, QStringLiteral("SSH 隧道…"), QKeySequence(),
              [this]() { showTunnelManager(); });
    addMainAction(fileMenu, QStringLiteral("关闭标签页"),
              QKeySequence(Qt::CTRL | Qt::Key_W), [this]() { closeCurrentTab(); });
    addShortcutAction(fileMenu, QStringLiteral("关闭窗格"), QStringLiteral("close-pane"),
                      [this]() { closeCurrentPane(); });
    addShortcutAction(fileMenu, QStringLiteral("恢复关闭的标签页"),
                      QStringLiteral("reopen-tab"),
                      [this]() { reopenClosedTab(); });

    QAction *settingsAction = addShortcutAction(
        fileMenu, QStringLiteral("设置…"), QStringLiteral("settings"),
        [this]() { showSettings(QStringLiteral("appearance")); });
    settingsAction->setMenuRole(QAction::PreferencesRole);

    QAction *aboutAction = addMainAction(
        fileMenu, QStringLiteral("关于 Zerminal"), QKeySequence(),
        [this]() { showAbout(); });
    aboutAction->setMenuRole(QAction::AboutRole);

    QAction *quitAction = addAction(
        fileMenu, QStringLiteral("退出 Zerminal"), QKeySequence(QKeySequence::Quit),
        []() { QApplication::closeAllWindows(); });
    quitAction->setMenuRole(QAction::QuitRole);

    QMenu *editMenu = macMenuBar_->addMenu(QStringLiteral("编辑"));
    auto copyFocused = [this]() {
        QWidget *focus = QApplication::focusWidget();
        if (auto *line = qobject_cast<QLineEdit *>(focus)) {
            line->copy();
            return;
        }
        if (auto *edit = qobject_cast<QTextEdit *>(focus)) {
            edit->copy();
            return;
        }
        if (auto *plain = qobject_cast<QPlainTextEdit *>(focus)) {
            plain->copy();
            return;
        }
        if (focus && focus->window() != this)
            return;
        if (QApplication::activeWindow() != this)
            return;
        if (TabPage *tab = currentTab()) {
            if (Pane *pane = tab->activePane())
                pane->view()->copySelection();
        }
    };
    auto pasteFocused = [this]() {
        QWidget *focus = QApplication::focusWidget();
        if (auto *line = qobject_cast<QLineEdit *>(focus)) {
            line->paste();
            return;
        }
        if (auto *edit = qobject_cast<QTextEdit *>(focus)) {
            edit->paste();
            return;
        }
        if (auto *plain = qobject_cast<QPlainTextEdit *>(focus)) {
            plain->paste();
            return;
        }
        if (focus && focus->window() != this)
            return;
        if (QApplication::activeWindow() != this)
            return;
        if (TabPage *tab = currentTab()) {
            if (Pane *pane = tab->activePane())
                pane->view()->pasteClipboard();
        }
    };
    auto selectAllFocused = [this]() {
        QWidget *focus = QApplication::focusWidget();
        if (auto *line = qobject_cast<QLineEdit *>(focus)) {
            line->selectAll();
            return;
        }
        if (auto *edit = qobject_cast<QTextEdit *>(focus)) {
            edit->selectAll();
            return;
        }
        if (auto *plain = qobject_cast<QPlainTextEdit *>(focus)) {
            plain->selectAll();
            return;
        }
        if (focus && focus->window() != this)
            return;
        if (QApplication::activeWindow() != this)
            return;
        if (TabPage *tab = currentTab()) {
            if (Pane *pane = tab->activePane())
                pane->view()->selectAll();
        }
    };
    addAction(editMenu, QStringLiteral("复制"), QKeySequence(QKeySequence::Copy), copyFocused);
    addAction(editMenu, QStringLiteral("粘贴"), QKeySequence(QKeySequence::Paste), pasteFocused);
    addAction(editMenu, QStringLiteral("全选"), QKeySequence(QKeySequence::SelectAll),
              selectAllFocused);
    addShortcutAction(editMenu, QStringLiteral("查找…"), QStringLiteral("find"),
                      [this]() {
                          TabPage *tab = currentTab();
                          if (Pane *pane = tab ? tab->activePane() : nullptr)
                              pane->openSearch();
                      });

    QMenu *terminalMenu = macMenuBar_->addMenu(QStringLiteral("终端"));
    addShortcutAction(terminalMenu, QStringLiteral("向右分割"), QStringLiteral("split-right"),
                      [this]() { splitCurrentPane(Qt::Horizontal); });
    addShortcutAction(terminalMenu, QStringLiteral("向下分割"), QStringLiteral("split-down"),
                      [this]() { splitCurrentPane(Qt::Vertical); });
    addShortcutAction(terminalMenu, QStringLiteral("最大化/还原窗格"),
                      QStringLiteral("toggle-maximize-pane"),
                      [this]() {
                          if (TabPage *tab = currentTab())
                              tab->togglePaneMaximize();
                      });
    terminalMenu->addSeparator();
    addShortcutAction(terminalMenu, QStringLiteral("下一个标签页"), QStringLiteral("next-tab"),
                      [this]() { nextTab(1); });
    addShortcutAction(terminalMenu, QStringLiteral("上一个标签页"), QStringLiteral("previous-tab"),
                      [this]() { nextTab(-1); });
    addShortcutAction(terminalMenu, QStringLiteral("重命名标签页"),
                      QStringLiteral("rename-tab"),
                      [this]() {
                          if (TabPage *tab = currentTab())
                              renameTab(indexOfTab(tab));
                      });
    terminalMenu->addSeparator();
    addShortcutAction(terminalMenu, QStringLiteral("向左切换窗格"), QStringLiteral("focus-left"),
                      [this]() { focusPaneDirection(Qt::LeftArrow); });
    addShortcutAction(terminalMenu, QStringLiteral("向右切换窗格"), QStringLiteral("focus-right"),
                      [this]() { focusPaneDirection(Qt::RightArrow); });
    addShortcutAction(terminalMenu, QStringLiteral("向上切换窗格"), QStringLiteral("focus-up"),
                      [this]() { focusPaneDirection(Qt::UpArrow); });
    addShortcutAction(terminalMenu, QStringLiteral("向下切换窗格"), QStringLiteral("focus-down"),
                      [this]() { focusPaneDirection(Qt::DownArrow); });

    QMenu *viewMenu = macMenuBar_->addMenu(QStringLiteral("视图"));
    addShortcutAction(viewMenu, QStringLiteral("放大字体"), QStringLiteral("zoom-in"),
                      [this]() { zoomFont(1); });
    addShortcutAction(viewMenu, QStringLiteral("缩小字体"), QStringLiteral("zoom-out"),
                      [this]() { zoomFont(-1); });
    addShortcutAction(viewMenu, QStringLiteral("重置字体"), QStringLiteral("zoom-reset"),
                      [this]() { resetFontSize(); });
    viewMenu->addSeparator();
    addMainAction(viewMenu, QStringLiteral("切换全屏"),
              QKeySequence(QKeySequence::FullScreen), [this]() { toggleFullScreen(); });

    QMenu *windowMenu = macMenuBar_->addMenu(QStringLiteral("窗口"));
    addMainAction(windowMenu, QStringLiteral("最小化"),
              QKeySequence(Qt::CTRL | Qt::Key_M), [this]() { showMinimized(); });
    addMainAction(windowMenu, QStringLiteral("缩放"), QKeySequence(),
              [this]() { toggleMaximize(); });

    QMenu *helpMenu = macMenuBar_->addMenu(QStringLiteral("帮助"));
    addMainAction(helpMenu, QStringLiteral("快捷键"), QKeySequence(),
              [this]() { showSettings(QStringLiteral("shortcuts")); });
    // Without a native menu (e.g. offscreen), show() creates a stray window.
    if (macMenuBar_->isNativeMenuBar())
        macMenuBar_->show();
}
#endif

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

static constexpr qint64 kSftpExitCleanupWindowMs = 2000;

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (!closing_) {
        QVector<int> allTabs;
        for (int i = 0; i < tabs_.size(); ++i)
            allTabs.append(i);
        const QVector<Pane *> busy = busyPanesInTabs(allTabs);
        if (!busy.isEmpty()
            && !confirmCloseSessions(busy, QStringLiteral("关闭 Zerminal"))) {
            event->ignore();
            return;
        }
        closing_ = true;
        exitPromptsBlocked_ = true;
        promptService_.setBlocked(true);
        stopHostTreeAnimation();
        if (settingsDialog_)
            settingsDialog_->close();
        if (saveTimer_)
            saveTimer_->stop();
        saveNow(false);
        cancelAllAutoReconnects(false);
        clearTunnelAuthTracking();
        if (tunnelManagerWindow_)
            tunnelManagerWindow_->close();
        shutdownSftpForExit();
        if (tunnelManager_)
            tunnelManager_->stopAll(false);
    }
    stopHostTreeAnimation();
    event->accept();
}

void MainWindow::shutdownSftpForExit()
{
    exitPromptsBlocked_ = true;
    promptService_.setBlocked(true);
    pendingBuiltinStarts_.clear();
    pendingSftpOpens_.clear();
    cancelAllAutoReconnects(false);
    if (!sftpExitTimerStarted_) {
        sftpExitTimerStarted_ = true;
        beginRemoteCleanupShutdown(kSftpExitCleanupWindowMs);
    }
    // Shut SFTP sidebars down while we still have a running event loop.  The
    // wait is bounded and processes only non-input events so remote staging
    // files can be removed during the close phase.  This does not bound Qt's
    // teardown of detached QProcess objects after the event loop returns.
    for (TabPage *tab : tabs_) {
        for (Pane *pane : tab->panes())
            pane->shutdownSftpPanel();
    }
    waitForPendingRemoteCleanup();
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

void MainWindow::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (!hostTreeInitialStateApplied_) {
        QTimer::singleShot(0, this, [this]() { applyInitialHostTreeState(); });
    }
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (event) {
        const QEvent::Type type = event->type();
        if (type == QEvent::KeyPress || type == QEvent::MouseButtonPress
            || type == QEvent::Wheel) {
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            if (now - vaultLastActivityMs_ >= 1000)
                vaultLastActivityMs_ = now;
        }
    }
    return QWidget::eventFilter(watched, event);
}



void MainWindow::toggleMaximize()
{
    if (isMaximized() || isFullScreen())
        showNormal();
    else
        showMaximized();
}

void MainWindow::toggleFullScreen()
{
    if (isFullScreen())
        showNormal();
    else
        showFullScreen();
}

} // namespace zerminal
