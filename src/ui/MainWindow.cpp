#include "ui/MainWindow.h"

#include "Version.h"
#include "core/ConfigStore.h"
#include "core/SecureMemory.h"
#include "core/SessionLauncher.h"
#include "core/SftpClient.h"
#include "core/SshTunnelManager.h"
#include "ui/Editors.h"
#include "ui/FramedWindow.h"
#include "ui/HomePage.h"
#include "ui/IconPainter.h"
#include "ui/ProfileSelectorDialog.h"
#include "ui/SettingsDialog.h"
#include "ui/ShortcutUtils.h"
#include "ui/Theme.h"
#include "core/ShortcutModel.h"
#include "ui/TitleBar.h"
#include "ui/TunnelDialogs.h"
#include "ui/ZDialog.h"
#include "ui/ZTabBar.h"

#include <QApplication>
#include <QAction>
#include <QCloseEvent>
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
#include <QStackedWidget>
#include <QTextEdit>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace zerminal {

namespace {

constexpr int kClosedTabLimit = 5;

bool sameSshConnection(const SshProfile &a, const SshProfile &b)
{
    return a.host == b.host && a.user == b.user && a.port == b.port
        && a.identityFile == b.identityFile && a.extraArgs == b.extraArgs
        && ConfigStore::normalizedSshBackend(a.backend)
            == ConfigStore::normalizedSshBackend(b.backend);
}

bool sameJumpHost(const JumpHost &a, const JumpHost &b)
{
    return a.host == b.host && a.user == b.user && a.port == b.port
        && a.identityFile == b.identityFile && a.authMethod == b.authMethod;
}

bool sameJumpChain(const QVector<JumpHost> &a, const QVector<JumpHost> &b)
{
    if (a.size() != b.size())
        return false;
    for (int i = 0; i < a.size(); ++i) {
        if (!sameJumpHost(a.at(i), b.at(i)))
            return false;
    }
    return true;
}

} // namespace

MainWindow::MainWindow(const QString &configDir, const AppConfigData &config,
                       const QString &startupProfile, bool restoreAllowed, QWidget *parent)
    : QWidget(parent)
    , configDir_(QDir::cleanPath(configDir))
    , data_(config)
    , vault_(CredentialVault::vaultFilePath(QDir::cleanPath(configDir)))
    , startupProfile_(startupProfile)
    , restoreAllowed_(restoreAllowed)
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
                selfForManager->handleSshPromptAsync(request, std::move(callback),
                                                     std::move(isCancelled));
            } else if (callback) {
                callback(SshPromptResponse());
            }
        });
    connect(tunnelManager_, &SshTunnelManager::tunnelStateChanged, this,
            &MainWindow::onTunnelStateChanged);
    ThemeManager::instance().setTheme(data_.appearance.themeId);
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

    QTimer::singleShot(0, this, [this]() {
        performStartup();
        QTimer::singleShot(900, this, &MainWindow::startAutoStartTunnels);
    });
}

MainWindow::~MainWindow()
{
    closing_ = true;
    exitPromptsBlocked_ = true;
    if (activePromptDialog_)
        activePromptDialog_->close();
    cancelPendingSshPrompts();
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

    stack_ = new QStackedWidget(content);
    stack_->setAutoFillBackground(false);
    contentLayout->addWidget(stack_, 1);

    homePage_ = new HomePage(stack_);
    stack_->addWidget(homePage_);
    stack_->setCurrentWidget(homePage_);

    frame_->setContent(content);

    connect(titleBar_, &TitleBar::newTabRequested, this, &MainWindow::newLocalTab);
    connect(titleBar_, &TitleBar::profilesRequested, this, &MainWindow::showProfilesMenu);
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

    connect(homePage_, &HomePage::newTerminalRequested, this, &MainWindow::newLocalTab);
    connect(homePage_, &HomePage::profilesRequested, this, &MainWindow::showProfilesMenu);
    connect(homePage_, &HomePage::settingsRequested, this,
            [this]() { showSettings(QStringLiteral("appearance")); });
    connect(homePage_, &HomePage::shortcutsRequested, this,
            [this]() { showSettings(QStringLiteral("shortcuts")); });
    connect(homePage_, &HomePage::aboutRequested, this, &MainWindow::showAbout);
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
        if (activePromptDialog_)
            activePromptDialog_->close();
        cancelPendingSshPrompts();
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
    event->accept();
}

void MainWindow::shutdownSftpForExit()
{
    exitPromptsBlocked_ = true;
    if (activePromptDialog_)
        activePromptDialog_->close();
    cancelPendingSshPrompts();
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
        setWindowTitle(QStringLiteral("Zerminal"));
        return;
    }
    setWindowTitle(QStringLiteral("%1 — Zerminal").arg(page->tabTitle()));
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
            closeTab(index, true);
    });
    page->setCloseConfirmationHandler([this](Pane *pane) {
        if (!pane || (!pane->hasRunningProcess() && !pane->hasPendingSftpEdits()))
            return true;
        return confirmCloseSessions(QVector<Pane *>{pane}, QStringLiteral("关闭窗格"));
    });
    connect(page, &TabPage::titleChanged, this, [this](TabPage *tab) { refreshTab(tab); });
    connect(page, &TabPage::stateChanged, this, [this](TabPage *tab) {
        refreshTab(tab);
        scheduleSave();
    });
    connect(page, &TabPage::bell, this, [this](TabPage *tab) {
        if (!tab || tab == currentTab() || tab->hasAttention())
            return;
        tab->setAttention(true);
        refreshTab(tab);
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
    stack_->setCurrentWidget(tabs_.at(index));
    titleBar_->tabBar()->setCurrentIndex(index);
    updateWindowTitle();
    if (tabs_.at(index)->hasAttention()) {
        tabs_.at(index)->setAttention(false);
        refreshTab(tabs_.at(index));
    }
    QPointer<TabPage> guard(tabs_.at(index));
    QTimer::singleShot(0, this, [this, guard]() {
        if (guard && tabs_.value(currentTab_) == guard.data() && guard->isVisible())
            guard->focusActivePane();
    });
}

void MainWindow::moveTab(int from, int to)
{
    if (from < 0 || from >= tabs_.size() || to < 0 || to >= tabs_.size()
        || from == to) {
        return;
    }
    TabPage *current = currentTab();
    TabPage *page = tabs_.takeAt(from);
    tabs_.insert(to, page);
    currentTab_ = current ? tabs_.indexOf(current) : -1;
    refreshTabBar();
    scheduleSave();
}

void MainWindow::closeTab(int index, bool skipConfirmation)
{
    if (index < 0 || index >= tabs_.size())
        return;
    QPointer<MainWindow> self(this);
    QPointer<TabPage> target = tabs_.at(index);
    if (!target)
        return;
    if (!skipConfirmation) {
        const QVector<Pane *> busy = busyPanesInTabs(QVector<int>{index});
        if (!busy.isEmpty()
            && !confirmCloseSessions(busy, QStringLiteral("关闭标签页"))) {
            return;
        }
        if (!self || !target)
            return;
        index = self->indexOfTab(target.data());
        if (index < 0)
            return;
    }
    TabPage *page = self->tabs_.takeAt(index);
    if (!self->closing_ && page && !page->panes().isEmpty()) {
        ClosedTab closed;
        closed.layout = page->layoutState();
        closed.customTitle = page->customTitle();
        closed.activePaneIndex = page->panes().indexOf(page->activePane());
        self->closedTabs_.append(closed);
        if (self->closedTabs_.size() > kClosedTabLimit)
            self->closedTabs_.removeFirst();
    }
    const QVector<Pane *> closingPanes = page->panes();
    for (Pane *pane : closingPanes) {
        self->cancelAutoReconnect(pane, false);
        pane->shutdownSftpPanel();
        if (pane->view()) {
            pane->view()->disconnect(self.data());
            pane->view()->stopSession();
        }
        QObject::disconnect(pane, nullptr, self.data(), nullptr);
    }
    disconnect(page, nullptr, self.data(), nullptr);
    self->stack_->removeWidget(page);
    page->hide();
    page->deleteLater();
    self->pruneEphemeralProfiles();
    if (tabs_.isEmpty()) {
        showHomePage();
        scheduleSave();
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

QVector<Pane *> MainWindow::busyPanesInTabs(const QVector<int> &indices) const
{
    QVector<Pane *> result;
    for (int index : indices) {
        if (index < 0 || index >= tabs_.size())
            continue;
        for (Pane *pane : tabs_.at(index)->panes()) {
            if (pane
                && (pane->hasRunningProcess() || pane->hasPendingSftpEdits())
                && !result.contains(pane)) {
                result.append(pane);
            }
        }
    }
    return result;
}

bool MainWindow::confirmCloseSessions(const QVector<Pane *> &panes, const QString &title)
{
    if (panes.isEmpty())
        return true;
    int running = 0;
    int editing = 0;
    for (Pane *pane : panes) {
        if (!pane)
            continue;
        if (pane->hasRunningProcess())
            ++running;
        if (pane->hasPendingSftpEdits())
            ++editing;
    }
    if (running == 0 && editing == 0)
        return true;
    QString message;
    if (panes.size() == 1) {
        if (running > 0 && editing > 0) {
            message = QStringLiteral(
                "当前会话中仍有正在运行的进程和尚未上传完成的本地修改，"
                "关闭后将终止进程并放弃这些修改。");
        } else if (running > 0) {
            message = QStringLiteral("当前会话中仍有正在运行的进程，关闭后将终止该进程。");
        } else {
            message = QStringLiteral(
                "当前会话中仍有尚未上传完成的本地修改，"
                "关闭后将放弃这些修改并清理临时文件。");
        }
    } else {
        if (running > 0 && editing > 0) {
            message = QStringLiteral(
                "有 %1 个会话仍有正在运行的进程或尚未上传完成的本地修改，"
                "关闭后将终止进程并放弃这些修改。")
                          .arg(panes.size());
        } else if (running > 0) {
            message = QStringLiteral("有 %1 个会话仍在运行进程，关闭后将终止它们。")
                          .arg(panes.size());
        } else {
            message = QStringLiteral(
                "有 %1 个会话仍有尚未上传完成的本地修改，"
                "关闭后将放弃这些修改并清理临时文件。")
                          .arg(panes.size());
        }
    }
    message += QStringLiteral("\n\n确定要关闭吗？");

    return ZDialog::confirm(this, title, message, QStringLiteral("关闭"));
}

void MainWindow::closeTabs(const QVector<int> &indices, const QString &title)
{
    QVector<int> sorted;
    for (int index : indices) {
        if (index >= 0 && index < tabs_.size() && !sorted.contains(index))
            sorted.append(index);
    }
    if (sorted.isEmpty())
        return;
    std::sort(sorted.begin(), sorted.end(), std::greater<int>());
    QPointer<MainWindow> self(this);
    QVector<QPointer<TabPage>> targets;
    for (int index : sorted)
        targets.append(tabs_.at(index));
    const QVector<Pane *> busy = busyPanesInTabs(sorted);
    if (!busy.isEmpty() && !confirmCloseSessions(busy, title))
        return;
    if (!self)
        return;
    for (const QPointer<TabPage> &target : targets) {
        if (!target)
            continue;
        const int currentIndex = self->indexOfTab(target.data());
        if (currentIndex >= 0)
            self->closeTab(currentIndex, true);
    }
}

void MainWindow::showHomePage()
{
    if (!tabs_.isEmpty() || !homePage_)
        return;
    currentTab_ = -1;
    stack_->setCurrentWidget(homePage_);
    refreshTabBar();
    QTimer::singleShot(0, this, [this]() {
        if (tabs_.isEmpty() && homePage_ && stack_->currentWidget() == homePage_)
            homePage_->focusDefaultAction();
    });
}

void MainWindow::closeCurrentTab()
{
    if (TabPage *tab = currentTab()) {
        const int index = indexOfTab(tab);
        if (index >= 0)
            closeTab(index);
    }
}

void MainWindow::reopenClosedTab()
{
    if (closedTabs_.isEmpty())
        return;
    const ClosedTab closed = closedTabs_.takeLast();
    openTabFromLayout(closed.layout, closed.customTitle, closed.activePaneIndex,
                      currentTab() ? currentTab_ : -1,
                      QStringLiteral("无法恢复标签页"));
}

bool MainWindow::openTabFromLayout(const SessionNodeState &layout,
                                   const QString &customTitle, int activePaneIndex,
                                   int insertAfter, const QString &errorTitle)
{
    QVector<SessionRequest> requests;
    collectLeafRequests(layout, &requests);
    if (requests.isEmpty())
        return false;

    QVector<LaunchSpec> specs;
    specs.reserve(requests.size());
    for (const SessionRequest &request : requests) {
        const LaunchResult launch = SessionLauncher::create(
            request, launchConfig(), QStringLiteral(ZERMINAL_VERSION_STRING));
        if (!launch.ok) {
            showError(errorTitle, launch.error);
            return false;
        }
        specs.append(launch.spec);
    }

    QVector<Pane *> panes;
    panes.reserve(requests.size());
    for (const SessionRequest &request : requests)
        panes.append(createBlankPane(request));

    auto *page = new TabPage(layout, panes, stack_);
    page->setCustomTitle(customTitle);
    addTabPage(page, true);
    if (activePaneIndex >= 0 && activePaneIndex < panes.size()) {
        page->setActivePane(panes.at(activePaneIndex));
        // Remember the restored focus widget even while a menu owns focus.
        page->focusActivePane();
    }
    const int newIndex = tabs_.size() - 1;
    for (int i = 0; i < panes.size(); ++i) {
        if (specs.at(i).backend == LaunchBackend::BuiltinSsh) {
            pendingBuiltinStarts_.append(
                qMakePair(QPointer<Pane>(panes.at(i)), specs.at(i)));
        } else {
            panes.at(i)->startSession(specs.at(i));
        }
    }
    if (!pendingBuiltinStarts_.isEmpty())
        startNextPendingBuiltin();
    if (insertAfter >= 0) {
        const int target = qBound(0, insertAfter + 1, tabs_.size() - 1);
        if (target != newIndex)
            moveTab(newIndex, target);
    }
    scheduleSave();
    return true;
}

void MainWindow::renameTab(int index)
{
    QPointer<MainWindow> self(this);
    QPointer<TabPage> tab = tabs_.value(index);
    if (!tab)
        return;
    const QString currentTitle =
        tab->customTitle().isEmpty() ? tab->tabTitle() : tab->customTitle();
    QString title;
    if (!requestTabTitle(currentTitle, &title, this) || !self || !tab)
        return;
    if (tab->customTitle().isEmpty() && title == tab->tabTitle())
        return;
    tab->setCustomTitle(title);
    self->refreshTab(tab);
    self->scheduleSave();
}

void MainWindow::duplicateTab(int index)
{
    TabPage *source = tabs_.value(index);
    if (!source)
        return;
    const int activePaneIndex = source->panes().indexOf(source->activePane());
    openTabFromLayout(source->layoutState(), source->customTitle(), activePaneIndex,
                      index, QStringLiteral("无法复制标签页"));
}

void MainWindow::showTabContextMenu(int index, const QPoint &globalPos)
{
    if (index < 0 || index >= tabs_.size())
        return;
    QPointer<TabPage> target = tabs_.at(index);
    if (!target)
        return;
    const auto targetIndex = [this, target]() {
        return target ? indexOfTab(target) : -1;
    };

    QMenu menu(this);
    QAction *rename = menu.addAction(QStringLiteral("重命名标签页"));
    QAction *duplicate = menu.addAction(QStringLiteral("复制标签页"));
    menu.addSeparator();
    QAction *close = menu.addAction(QStringLiteral("关闭标签页"));
    menu.addSeparator();
    QAction *closeOthers = menu.addAction(QStringLiteral("关闭其他标签页"));
    QAction *closeRight = menu.addAction(QStringLiteral("关闭右侧标签页"));
    QAction *closeLeft = menu.addAction(QStringLiteral("关闭左侧标签页"));
    closeOthers->setEnabled(tabs_.size() > 1);
    closeRight->setEnabled(index + 1 < tabs_.size());
    closeLeft->setEnabled(index > 0);

    connect(rename, &QAction::triggered, this, [this, targetIndex]() {
        const int at = targetIndex();
        if (at >= 0)
            renameTab(at);
    });
    connect(duplicate, &QAction::triggered, this, [this, targetIndex]() {
        const int at = targetIndex();
        if (at >= 0)
            duplicateTab(at);
    });
    connect(close, &QAction::triggered, this, [this, targetIndex]() {
        const int at = targetIndex();
        if (at >= 0)
            closeTab(at);
    });
    connect(closeOthers, &QAction::triggered, this, [this, targetIndex]() {
        const int at = targetIndex();
        if (at < 0)
            return;
        QVector<int> indices;
        for (int i = 0; i < tabs_.size(); ++i) {
            if (i != at)
                indices.append(i);
        }
        closeTabs(indices, QStringLiteral("关闭其他标签页"));
    });
    connect(closeRight, &QAction::triggered, this, [this, targetIndex]() {
        const int at = targetIndex();
        if (at < 0)
            return;
        QVector<int> indices;
        for (int i = at + 1; i < tabs_.size(); ++i)
            indices.append(i);
        closeTabs(indices, QStringLiteral("关闭右侧标签页"));
    });
    connect(closeLeft, &QAction::triggered, this, [this, targetIndex]() {
        const int at = targetIndex();
        if (at < 0)
            return;
        QVector<int> indices;
        for (int i = 0; i < at; ++i)
            indices.append(i);
        closeTabs(indices, QStringLiteral("关闭左侧标签页"));
    });

    menu.exec(globalPos);
}

Pane *MainWindow::createBlankPane(const SessionRequest &request)
{
    auto *pane = new Pane(request);
    QPointer<MainWindow> self(this);
    pane->setPromptHandler([self](const SshPromptRequest &prompt,
                                  SshPromptResponseCallback callback,
                                  SshPromptCancelledCallback isCancelled) {
        if (self) {
            self->handleSshPromptAsync(prompt, std::move(callback),
                                       std::move(isCancelled));
        } else if (callback) {
            callback(SshPromptResponse());
        }
    });
    connect(pane, &Pane::sftpRequested, this, &MainWindow::openSftpPanel);
    connect(pane, &Pane::openRemoteTerminalRequested, this,
            &MainWindow::openTerminalAtRemoteDirectory);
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

bool MainWindow::openNewTab(const SessionRequest &request, QString *errorOut,
                            const QString &sftpInitialDirectory)
{
    const LaunchResult launch = SessionLauncher::create(request, launchConfig(), QStringLiteral(ZERMINAL_VERSION_STRING));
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
    const LaunchResult launch = SessionLauncher::create(request, launchConfig(), QStringLiteral(ZERMINAL_VERSION_STRING));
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
    const LaunchResult launch = SessionLauncher::create(
        target->request(), self->launchConfig(), QStringLiteral(ZERMINAL_VERSION_STRING));
    if (!launch.ok) {
        self->showError(QStringLiteral("无法重新连接"), launch.error);
        return;
    }
    target->startSession(launch.spec);
    if (self->currentTab() == owner)
        target->focusTerminal();
    self->scheduleSave();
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
    if (!pane)
        return;
    const bool tracking = autoReconnectStates_.contains(pane);
    if (closing_ || !data_.session.autoReconnectOnDisconnect) {
        if (tracking)
            cancelAutoReconnect(pane, true);
        return;
    }
    if (!tracking && !wasEstablished)
        return;
    scheduleAutoReconnect(pane);
}

int MainWindow::reconnectDelaySeconds(int attempt) const
{
    int delay = qBound(1, data_.session.reconnectInterval, 60);
    for (int i = 1; i < attempt && delay < 60; ++i)
        delay = qMin(60, delay * 2);
    return delay;
}

void MainWindow::scheduleAutoReconnect(Pane *pane)
{
    if (!pane || !pane->view() || closing_ || exitPromptsBlocked_
        || !data_.session.autoReconnectOnDisconnect) {
        if (pane)
            cancelAutoReconnect(pane, true);
        return;
    }
    QPointer<Pane> paneGuard(pane);
    auto it = autoReconnectStates_.find(pane);
    if (it == autoReconnectStates_.end()) {
        AutoReconnectState state;
        state.pane = pane;
        it = autoReconnectStates_.insert(pane, state);
        connect(pane, &QObject::destroyed, this, [this, pane]() {
            auto found = autoReconnectStates_.find(pane);
            if (found == autoReconnectStates_.end())
                return;
            if (found->timer) {
                found->timer->stop();
                found->timer->deleteLater();
            }
            autoReconnectStates_.erase(found);
        });
    }
    if (it->timer) {
        it->timer->stop();
        it->timer->deleteLater();
        it->timer = nullptr;
    }
    const int maxAttempts = qBound(1, data_.session.reconnectAttempts, 10);
    if (it->attempts >= maxAttempts) {
        if (pane->view()) {
            pane->view()->setAutoReconnectStatus(
                QStringLiteral("自动重连失败，已停止重试"));
        }
        if (!paneGuard)
            return;
        auto found = autoReconnectStates_.find(pane);
        if (found != autoReconnectStates_.end())
            autoReconnectStates_.erase(found);
        return;
    }
    ++it->attempts;
    const int attempt = it->attempts;
    const int delay = reconnectDelaySeconds(attempt);
    if (pane->view()) {
        pane->view()->setAutoReconnectStatus(
            QStringLiteral("连接中断 · 自动重连中（第 %1/%2 次，%3 秒后）")
                .arg(attempt).arg(maxAttempts).arg(delay));
    }
    if (!paneGuard)
        return;
    it = autoReconnectStates_.find(pane);
    if (it == autoReconnectStates_.end())
        return;
    auto *timer = new QTimer(this);
    timer->setSingleShot(true);
    it->timer = timer;
    connect(timer, &QTimer::timeout, this, [this, pane, timer]() {
        auto found = autoReconnectStates_.find(pane);
        if (found == autoReconnectStates_.end() || found->timer != timer) {
            timer->deleteLater();
            return;
        }
        found->timer = nullptr;
        timer->deleteLater();
        if (!found->pane) {
            autoReconnectStates_.erase(found);
            return;
        }
        if (closing_ || exitPromptsBlocked_
            || !data_.session.autoReconnectOnDisconnect) {
            cancelAutoReconnect(pane, true);
            return;
        }
        startAutoReconnectAttempt(pane);
    });
    timer->start(delay * 1000);
}

void MainWindow::startAutoReconnectAttempt(Pane *pane)
{
    if (!pane || !pane->view()) {
        if (pane)
            cancelAutoReconnect(pane, true);
        return;
    }
    if (autoReconnectStates_.find(pane) == autoReconnectStates_.end())
        return;
    if (closing_ || !data_.session.autoReconnectOnDisconnect) {
        cancelAutoReconnect(pane, true);
        return;
    }
    pane->view()->clearAutoReconnectStatus();
    const LaunchResult launch = SessionLauncher::create(
        pane->request(), launchConfig(), QStringLiteral(ZERMINAL_VERSION_STRING));
    if (!launch.ok || !pane->startSession(launch.spec)) {
        scheduleAutoReconnect(pane);
        return;
    }
    scheduleSave();
}

void MainWindow::cancelAutoReconnect(Pane *pane, bool clearStatus)
{
    auto it = autoReconnectStates_.find(pane);
    if (it != autoReconnectStates_.end()) {
        if (it->timer) {
            it->timer->stop();
            it->timer->deleteLater();
        }
        autoReconnectStates_.erase(it);
    }
    if (clearStatus && pane && pane->view())
        pane->view()->clearAutoReconnectStatus();
}

void MainWindow::cancelAllAutoReconnects(bool clearStatus)
{
    const QList<Pane *> keys = autoReconnectStates_.keys();
    const QHash<Pane *, AutoReconnectState> states = autoReconnectStates_;
    for (auto it = states.constBegin(); it != states.constEnd(); ++it) {
        if (it->timer) {
            it->timer->stop();
            it->timer->deleteLater();
        }
    }
    for (Pane *pane : keys) {
        if (pane && clearStatus && pane->view())
            pane->view()->clearAutoReconnectStatus();
    }
    autoReconnectStates_.clear();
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

void MainWindow::toggleFullScreen()
{
    if (isFullScreen())
        showNormal();
    else
        showFullScreen();
}

void MainWindow::showError(const QString &title, const QString &message)
{
    ZDialog::warning(this, title, message);
}

void MainWindow::showAbout()
{
    ZDialog::about(
        this, QStringLiteral("关于 Zerminal"),
        QStringLiteral("Zerminal %1\n\nQt 5 / Qt 6 现代终端：自定义 VT 终端渲染、"
                       "嵌套分屏、双 SSH 后端、SFTP 与加密密码保险库。")
            .arg(QStringLiteral(ZERMINAL_VERSION_STRING)));
}

void MainWindow::showSettings(const QString &page)
{
    QPointer<MainWindow> self(this);
    SettingsDialog dialog(data_, &vault_, configDir_, nullptr, page,
                          [self](const SshPromptRequest &request,
                                 SshPromptResponseCallback callback,
                                 SshPromptCancelledCallback isCancelled) {
                              if (self) {
                                  self->handleSshPromptAsync(request, std::move(callback),
                                                             std::move(isCancelled));
                              } else if (callback) {
                                  callback(SshPromptResponse());
                              }
                          },
                          tunnelManager_);
    dialog.setCenterAnchor(this);
    settingsDialog_ = &dialog;
    const int result = dialog.exec();
    if (!self)
        return;
    if (self->settingsDialog_.data() == &dialog)
        self->settingsDialog_.clear();
    if (result == QDialog::Accepted)
        self->applySettingsData(dialog.data());
}

void MainWindow::showProfilesMenu()
{
    QPointer<MainWindow> self(this);
    ProfileSelectorDialog *dialog =
        new ProfileSelectorDialog(data_.profiles, data_.recentProfileIds, nullptr);
    dialog->setAnchorWidget(this);
    const int result = dialog->exec();
    Q_UNUSED(result)
    if (!self) {
        delete dialog;
        return;
    }
    const ProfileSelectorDialog::Choice choice = dialog->choice();
    const QString profileId = dialog->profileId();
    delete dialog;
    switch (choice) {
    case ProfileSelectorDialog::Choice::Profile:
        self->openProfileTab(profileId);
        break;
    case ProfileSelectorDialog::Choice::QuickConnect:
        self->quickConnect();
        break;
    case ProfileSelectorDialog::Choice::Tunnels:
        self->showTunnelManager();
        break;
    case ProfileSelectorDialog::Choice::CreateProfile:
        self->createProfile();
        break;
    case ProfileSelectorDialog::Choice::ManageProfiles:
        self->showSettings(QStringLiteral("hosts"));
        break;
    case ProfileSelectorDialog::Choice::ClearRecent:
        self->data_.recentProfileIds.clear();
        self->scheduleSave();
        break;
    case ProfileSelectorDialog::Choice::None:
        break;
    }
}

void MainWindow::quickConnect()
{
    QPointer<MainWindow> self(this);
    QuickConnectDialog dialog;
    dialog.setCenterAnchor(this);
    if (dialog.exec() != QDialog::Accepted || !self)
        return;
    SshProfile profile = dialog.profile();
    if (profile.id.isEmpty())
        profile.id = ConfigStore::newId();
    ephemeralProfiles_.insert(profile.id, profile);
    QString error;
    if (!self->openNewTab(SessionRequest::ssh(profile.id), &error)) {
        self->ephemeralProfiles_.remove(profile.id);
        self->showError(QStringLiteral("无法快速连接"), error);
    }
}

AppConfigData MainWindow::launchConfig() const
{
    AppConfigData config = data_;
    for (auto it = ephemeralProfiles_.constBegin(); it != ephemeralProfiles_.constEnd(); ++it) {
        bool exists = false;
        for (const SshProfile &profile : data_.profiles) {
            if (profile.id == it.key()) {
                exists = true;
                break;
            }
        }
        if (!exists)
            config.profiles.append(it.value());
    }
    return config;
}

void MainWindow::showTunnelManager()
{
    if (!tunnelManager_)
        return;
    if (tunnelManagerWindow_) {
        tunnelManagerWindow_->show();
        tunnelManagerWindow_->raise();
        tunnelManagerWindow_->activateWindow();
        return;
    }
    const QPointer<MainWindow> self(this);
    auto *dialog = new TunnelManagerDialog(
        [self]() -> AppConfigData * { return self ? &self->data_ : nullptr; },
        tunnelManager_,
        [self]() {
            if (self && !self->closing_)
                self->saveNow(false);
        },
        this);
    tunnelManagerWindow_ = dialog;
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

void MainWindow::startAutoStartTunnels()
{
    if (!tunnelManager_ || closing_ || exitPromptsBlocked_)
        return;
    for (const SshTunnel &tunnel : data_.tunnels) {
        if (!tunnel.autoStart || tunnelManager_->isActive(tunnel.id))
            continue;
        tunnelManager_->startTunnel(tunnel, data_);
    }
}

void MainWindow::onTunnelStateChanged(const QString &tunnelId)
{
    if (closing_ || !tunnelManager_)
        return;
    const SshTunnelManager::State state = tunnelManager_->state(tunnelId);
    if (state == SshTunnelManager::State::Starting) {
        if (!autoRetryingTunnelIds_.contains(tunnelId)) {
            pendingTunnelAuthRetries_.remove(tunnelId);
            autoOpenedTunnelAuth_.remove(tunnelId);
        }
        return;
    }
    if (state == SshTunnelManager::State::Running
        || state == SshTunnelManager::State::Stopped) {
        pendingTunnelAuthRetries_.remove(tunnelId);
        autoOpenedTunnelAuth_.remove(tunnelId);
        return;
    }
    if (state != SshTunnelManager::State::Failed)
        return;
    if (!tunnelManager_->needsInteractiveAuthentication(tunnelId)) {
        pendingTunnelAuthRetries_.remove(tunnelId);
        return;
    }
    if (autoOpenedTunnelAuth_.contains(tunnelId))
        return;

    const SshTunnel *tunnel = nullptr;
    for (const SshTunnel &candidate : data_.tunnels) {
        if (candidate.id == tunnelId) {
            tunnel = &candidate;
            break;
        }
    }
    if (!tunnel)
        return;
    const SshProfile *profile = nullptr;
    for (const SshProfile &candidate : data_.profiles) {
        if (candidate.id == tunnel->profileId) {
            profile = &candidate;
            break;
        }
    }
    if (!profile
        || ConfigStore::normalizedSshBackend(profile->backend) != QLatin1String("openssh")) {
        return;
    }

    autoOpenedTunnelAuth_.insert(tunnelId);
    pendingTunnelAuthRetries_.insert(tunnelId);
    if (profileHasStartingTerminal(profile->id))
        return;
    if (profileHasActiveTerminal(profile->id)) {
        pendingTunnelAuthRetries_.remove(tunnelId);
        autoOpenedTunnelAuth_.remove(tunnelId);
        return;
    }
    openProfileTab(profile->id);
}

void MainWindow::retryPendingTunnelsForProfile(const QString &profileId)
{
    if (profileId.isEmpty() || closing_ || exitPromptsBlocked_ || !tunnelManager_)
        return;
    const QSet<QString> pending = pendingTunnelAuthRetries_;
    for (const QString &tunnelId : pending) {
        const SshTunnel *tunnel = nullptr;
        for (const SshTunnel &candidate : data_.tunnels) {
            if (candidate.id == tunnelId) {
                tunnel = &candidate;
                break;
            }
        }
        if (!tunnel) {
            pendingTunnelAuthRetries_.remove(tunnelId);
            autoOpenedTunnelAuth_.remove(tunnelId);
            continue;
        }
        if (tunnel->profileId != profileId)
            continue;
        pendingTunnelAuthRetries_.remove(tunnelId);
        if (tunnelManager_->isActive(tunnelId))
            continue;
        autoRetryingTunnelIds_.insert(tunnelId);
        tunnelManager_->startTunnel(*tunnel, data_);
        autoRetryingTunnelIds_.remove(tunnelId);
    }
}

bool MainWindow::profileHasStartingTerminal(const QString &profileId) const
{
    if (profileId.isEmpty())
        return false;
    for (TabPage *tab : tabs_) {
        for (Pane *pane : tab->panes()) {
            if (!pane || pane->request().profileId != profileId)
                continue;
            if (pane->view() && pane->view()->state() == TerminalView::State::Starting)
                return true;
        }
    }
    return false;
}

bool MainWindow::profileHasActiveTerminal(const QString &profileId) const
{
    if (profileId.isEmpty())
        return false;
    for (TabPage *tab : tabs_) {
        for (Pane *pane : tab->panes()) {
            if (!pane || pane->request().profileId != profileId)
                continue;
            const TerminalView::State state =
                pane->view() ? pane->view()->state() : TerminalView::State::Idle;
            if (state == TerminalView::State::Starting
                || state == TerminalView::State::Running
                || state == TerminalView::State::Unknown) {
                return true;
            }
        }
    }
    return false;
}

void MainWindow::clearTunnelAuthTracking()
{
    pendingTunnelAuthRetries_.clear();
    autoOpenedTunnelAuth_.clear();
    autoRetryingTunnelIds_.clear();
}

QString MainWindow::activeTerminalControlPath(const SshProfile &profile,
                                              const QVector<JumpHost> &jumps) const
{
    for (TabPage *tab : tabs_) {
        for (Pane *pane : tab->panes()) {
            TerminalView *view = pane ? pane->view() : nullptr;
            if (!view || view->state() != TerminalView::State::Running)
                continue;
            const LaunchSpec &spec = view->launchSpec();
            if (!spec.hasSshSnapshot || spec.isLocal
                || spec.backend != LaunchBackend::Process) {
                continue;
            }
            if (spec.sshControlPath.isEmpty()
                || !QFileInfo::exists(spec.sshControlPath)) {
                continue;
            }
            if (!sameSshConnection(spec.sshProfile, profile)
                || !sameJumpChain(spec.sshJumpHosts, jumps)) {
                continue;
            }
            return spec.sshControlPath;
        }
    }
    return QString();
}

void MainWindow::applySettingsData(const AppConfigData &data)
{
    data_.appearance = data.appearance;
    data_.terminal = data.terminal;
    data_.sftp = data.sftp;
    data_.ssh = data.ssh;
    data_.session = data.session;
    data_.profiles = data.profiles;
    data_.jumpHosts = data.jumpHosts;
    data_.tunnels = data.tunnels;
    data_.shortcuts = data.shortcuts;
    ConfigStore::normalize(&data_);
    if (tunnelManager_) {
        for (const QString &id : tunnelManager_->activeTunnelIds()) {
            bool exists = false;
            for (const SshTunnel &tunnel : data_.tunnels) {
                if (tunnel.id == id) {
                    exists = true;
                    break;
                }
            }
            if (!exists)
                tunnelManager_->stopTunnel(id);
        }
    }
    if (!data_.session.autoReconnectOnDisconnect)
        cancelAllAutoReconnects(true);
    if (auto *dialog =
            qobject_cast<TunnelManagerDialog *>(tunnelManagerWindow_.data())) {
        dialog->refresh();
    }
    ThemeManager::instance().setTheme(data_.appearance.themeId);
    for (TabPage *tab : tabs_) {
        tab->applySettings(data_.appearance, data_.terminal);
        for (Pane *pane : tab->panes()) {
            pane->applySftpSettings(data_.sftp);
            pane->setSftpReconnectPolicy(
                data_.session.autoReconnectOnDisconnect,
                data_.session.reconnectAttempts,
                qBound(1, data_.session.reconnectInterval, 60) * 1000);
        }
    }
    refreshShortcutBindings();
    saveNow(true);
}

void MainWindow::createProfile()
{
    SshProfile fresh;
    QPointer<MainWindow> self(this);
    ProfileEditorDialog dialog(fresh, data_.jumpHosts,
                               ConfigStore::profileGroupNames(data_.profiles));
    dialog.setCenterAnchor(this);
    if (dialog.exec() != QDialog::Accepted || !self)
        return;
    SshProfile profile = dialog.profile();
    if (profile.id.isEmpty())
        profile.id = ConfigStore::newId();
    data_.profiles.append(profile);
    ConfigStore::normalize(&data_);
    scheduleSave();
}

void MainWindow::pruneEphemeralProfiles()
{
    if (ephemeralProfiles_.isEmpty())
        return;
    QSet<QString> keep;
    for (TabPage *tab : tabs_) {
        if (!tab)
            continue;
        for (Pane *pane : tab->panes()) {
            if (pane && !pane->request().profileId.isEmpty())
                keep.insert(pane->request().profileId);
        }
    }
    for (const ClosedTab &closed : closedTabs_) {
        QVector<SessionRequest> requests;
        collectLeafRequests(closed.layout, &requests);
        for (const SessionRequest &request : requests) {
            if (!request.profileId.isEmpty())
                keep.insert(request.profileId);
        }
    }
    for (auto it = ephemeralProfiles_.begin(); it != ephemeralProfiles_.end();) {
        if (keep.contains(it.key()))
            ++it;
        else
            it = ephemeralProfiles_.erase(it);
    }
}

SshPromptResponse MainWindow::handleSshPrompt(const SshPromptRequest &request)
{
    if (exitPromptsBlocked_ || closing_ || promptProcessing_)
        return SshPromptResponse();
    promptProcessing_ = true;
    QPointer<MainWindow> self(this);
    const auto finishPrompt = qScopeGuard([self]() {
        if (!self)
            return;
        if (self->exitPromptsBlocked_ || self->closing_) {
            self->promptProcessing_ = false;
            self->cancelPendingSshPrompts();
            return;
        }
        if (!self->pendingSshPrompts_.isEmpty()) {
            QTimer::singleShot(0, self.data(), &MainWindow::processNextSshPrompt);
            return;
        }
        self->promptProcessing_ = false;
    });
    return runSshPromptDialog(request);
}

void MainWindow::handleSshPromptAsync(const SshPromptRequest &request,
                                      SshPromptResponseCallback callback,
                                      SshPromptCancelledCallback isCancelled)
{
    if (exitPromptsBlocked_ || closing_ || (isCancelled && isCancelled())) {
        if (callback)
            callback(SshPromptResponse());
        return;
    }
    pendingSshPrompts_.append(
        PendingSshPrompt{request, std::move(callback), std::move(isCancelled)});
    if (!promptProcessing_) {
        promptProcessing_ = true;
        QTimer::singleShot(0, this, &MainWindow::processNextSshPrompt);
    }
}

void MainWindow::processNextSshPrompt()
{
    if (!promptProcessing_)
        return;
    QPointer<MainWindow> self(this);
    if (exitPromptsBlocked_ || closing_) {
        promptProcessing_ = false;
        cancelPendingSshPrompts();
        return;
    }
    if (pendingSshPrompts_.isEmpty()) {
        promptProcessing_ = false;
        return;
    }
    PendingSshPrompt task = pendingSshPrompts_.takeFirst();
    if (task.isCancelled && task.isCancelled()) {
        if (task.callback)
            task.callback(SshPromptResponse());
        if (!self)
            return;
        if (pendingSshPrompts_.isEmpty() || exitPromptsBlocked_ || closing_) {
            const bool aborting = exitPromptsBlocked_ || closing_;
            promptProcessing_ = false;
            if (aborting)
                cancelPendingSshPrompts();
        } else {
            QTimer::singleShot(0, this, &MainWindow::processNextSshPrompt);
        }
        return;
    }
    SshPromptResponse response = runSshPromptDialog(task.request, task.isCancelled);
    if (!self) {
        cleanseString(&response.secret);
        if (task.callback)
            task.callback(SshPromptResponse());
        return;
    }
    if (exitPromptsBlocked_ || closing_ || (task.isCancelled && task.isCancelled())) {
        cleanseString(&response.secret);
        response = SshPromptResponse();
    }
    if (task.callback)
        task.callback(std::move(response));
    else
        cleanseString(&response.secret);
    if (!self)
        return;
    if (pendingSshPrompts_.isEmpty() || exitPromptsBlocked_ || closing_) {
        const bool aborting = exitPromptsBlocked_ || closing_;
        promptProcessing_ = false;
        if (aborting)
            cancelPendingSshPrompts();
    } else {
        QTimer::singleShot(0, this, &MainWindow::processNextSshPrompt);
    }
}

void MainWindow::cancelPendingSshPrompts()
{
    QVector<PendingSshPrompt> pending = std::move(pendingSshPrompts_);
    pendingSshPrompts_.clear();
    for (PendingSshPrompt &task : pending) {
        if (task.callback)
            task.callback(SshPromptResponse());
    }
}

SshPromptResponse MainWindow::runSshPromptDialog(const SshPromptRequest &request,
                                                 SshPromptCancelledCallback isCancelled)
{
    if (exitPromptsBlocked_ || closing_ || (isCancelled && isCancelled()))
        return SshPromptResponse();
    QPointer<MainWindow> self(this);
    if (!self)
        return SshPromptResponse();
    const auto cancelled = [self, isCancelled]() {
        return !self || self->exitPromptsBlocked_ || self->closing_
            || (isCancelled && isCancelled());
    };

    if (request.type == SshPromptRequest::HostKeyUnknown) {
        HostKeyPromptDialog dialog(request);
        dialog.setCenterAnchor(this);
        activePromptDialog_ = &dialog;
        const bool accepted = dialog.exec() == QDialog::Accepted;
        if (self && activePromptDialog_.data() == &dialog)
            activePromptDialog_.clear();
        if (cancelled())
            return SshPromptResponse();
        if (accepted) {
            SshPromptResponse response = dialog.response();
            cleanseString(&response.secret);
            return response;
        }
        return SshPromptResponse();
    }

    const bool passwordLike = request.type == SshPromptRequest::Password
        || request.type == SshPromptRequest::Passphrase
        || request.type == SshPromptRequest::SocksPassword;
    if (!request.vaultKey.isEmpty()) {
        if (cancelled())
            return SshPromptResponse();
        if (self->vault_.exists() && !self->vault_.isUnlocked()) {
            VaultPasswordDialog unlock(VaultPasswordDialog::Mode::Unlock, &self->vault_);
            unlock.setCenterAnchor(this);
            activePromptDialog_ = &unlock;
            unlock.exec();
            if (self && activePromptDialog_.data() == &unlock)
                activePromptDialog_.clear();
            if (cancelled())
                return SshPromptResponse();
        }
        if (cancelled())
            return SshPromptResponse();
        if (self->vault_.isUnlocked() && self->vault_.contains(request.vaultKey)
            && passwordLike) {
            SshPromptResponse response;
            response.accepted = true;
            response.secret = self->vault_.secret(request.vaultKey);
            return response;
        }
    }

    if (cancelled())
        return SshPromptResponse();
    SecretPromptDialog dialog(request);
    dialog.setCenterAnchor(this);
    activePromptDialog_ = &dialog;
    const bool accepted = dialog.exec() == QDialog::Accepted;
    if (self && activePromptDialog_.data() == &dialog)
        activePromptDialog_.clear();
    if (cancelled())
        return SshPromptResponse();
    if (!accepted)
        return SshPromptResponse();
    SshPromptResponse response = dialog.takeResponse();
    if (response.remember && !request.vaultKey.isEmpty()) {
        if (cancelled()) {
            cleanseString(&response.secret);
            return SshPromptResponse();
        }
        self->saveVaultSecret(request.vaultKey, response.secret, isCancelled);
        if (cancelled()) {
            cleanseString(&response.secret);
            return SshPromptResponse();
        }
    }
    return response;
}

bool MainWindow::saveVaultSecret(const QString &key, const QString &secret,
                                 SshPromptCancelledCallback isCancelled)
{
    QPointer<MainWindow> self(this);
    if (!self || exitPromptsBlocked_ || closing_ || (isCancelled && isCancelled()))
        return false;
    const auto cancelled = [self, isCancelled]() {
        return !self || self->exitPromptsBlocked_ || self->closing_
            || (isCancelled && isCancelled());
    };
    const auto activateDialog = [self](QDialog *dialog) {
        if (self)
            self->activePromptDialog_ = dialog;
        return qScopeGuard([self, dialog]() {
            if (self && self->activePromptDialog_.data() == dialog)
                self->activePromptDialog_.clear();
        });
    };
    if (!vault_.exists()) {
        if (cancelled())
            return false;
        VaultPasswordDialog create(VaultPasswordDialog::Mode::Create, &self->vault_);
        create.setCenterAnchor(this);
        bool accepted = false;
        {
            const auto guard = activateDialog(&create);
            accepted = create.exec() == QDialog::Accepted;
        }
        if (cancelled() || !accepted)
            return false;
    }
    if (cancelled())
        return false;
    if (!self->vault_.isUnlocked()) {
        VaultPasswordDialog unlock(VaultPasswordDialog::Mode::Unlock, &self->vault_);
        unlock.setCenterAnchor(this);
        bool accepted = false;
        {
            const auto guard = activateDialog(&unlock);
            accepted = unlock.exec() == QDialog::Accepted;
        }
        if (cancelled() || !accepted)
            return false;
    }
    if (cancelled())
        return false;
    QString error;
    const bool ok = self->vault_.setSecret(key, secret, &error);
    if (!ok && !error.isEmpty() && !cancelled()) {
        self->showError(QStringLiteral("无法保存到密码保险库"), error);
    }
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
            const LaunchResult result =
                SessionLauncher::create(request, launchConfig(), QStringLiteral(ZERMINAL_VERSION_STRING));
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
        pane->startSession(item.second);
        auto *timer = new QTimer(this);
        timer->setInterval(30);
        connect(timer, &QTimer::timeout, this, [this, timer, guard]() {
            if (!guard || !guard->view()
                || guard->view()->state() != TerminalView::State::Starting) {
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
