#pragma once

#include "app/AutoReconnectCoordinator.h"
#include "app/ConfigRepository.h"
#include "app/TunnelCoordinator.h"
#include "core/CredentialVault.h"
#include "core/Models.h"
#include "core/SshPrompt.h"
#include "ui/CredentialPromptService.h"
#include "ui/Pane.h"
#include "ui/TabPage.h"

#include <QPair>
#include <QPointer>
#include <QPoint>
#include <QHash>
#include <QSet>
#include <QVector>
#include <QWidget>
#include <QtGlobal>

#include <deque>

class QAction;
class QCloseEvent;
class QEvent;
class QShortcut;
class QMenuBar;
class QShowEvent;
class QSplitter;
class QStackedWidget;
class QTimer;
class QVariantAnimation;

namespace zerminal {

class FramedWindow;
class HomePage;
class HostTreeDrawer;
class HostTreeSidebar;
struct LaunchResult;
class SshTunnelManager;
class TitleBar;
class WorkspaceStatusBar;
class ZTabBar;

/// Top-level zerminal window: frameless chrome, tabs, split panes,
/// session restore, prompts, settings and persistence orchestration.
class MainWindow : public QWidget {
    Q_OBJECT

public:
    MainWindow(const QString &configDir, const AppConfigData &config,
               const QString &startupProfile, bool restoreAllowed,
               QWidget *parent = nullptr,
               const QString &startupDirectory = QString());
    ~MainWindow() override;

    void showWindow();
    void shutdownSftpForExit();
    SshPromptResponse handleSshPrompt(const SshPromptRequest &request);
    /// Runtime terminal zoom for this window (does not modify saved font size).
    int zoomPercent() const;
    int zoomDelta() const { return zoomDelta_; }

protected:
    void closeEvent(QCloseEvent *event) override;
    void changeEvent(QEvent *event) override;
    void showEvent(QShowEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void buildUi();
    void buildShortcuts();
    void refreshShortcutBindings();
    QKeySequence shortcutSequence(const QString &actionId) const;
    void performStartup();
    void restoreSavedSession();
    void startNextPendingBuiltin();

    TabPage *currentTab() const;
    Pane *createBlankPane(const SessionRequest &request);
    bool openNewTab(const SessionRequest &request, QString *errorOut = nullptr,
                    const QString &sftpInitialDirectory = QString(),
                    const QString &localWorkingDirectory = QString());
    LaunchResult createLaunch(const SessionRequest &request,
                              const QString &localWorkingDirectory = QString());
    void addTabPage(TabPage *page, bool select);
    void connectTab(TabPage *page);
    void setCurrentTab(int index);
    void moveTab(int from, int to);
    void closeTab(int index, bool skipConfirmation = false);
    void closeTabs(const QVector<int> &indices, const QString &title);
    QVector<Pane *> busyPanesInTabs(const QVector<int> &indices) const;
    bool confirmCloseSessions(const QVector<Pane *> &panes, const QString &title);
    void closeCurrentTab();
    void reopenClosedTab();
    void renameTab(int index);
    void duplicateTab(int index);
    bool openTabFromLayout(const SessionNodeState &layout, const QString &customTitle,
                           int activePaneIndex, int insertAfter,
                           const QString &errorTitle);
    void showTabContextMenu(int index, const QPoint &globalPos);
    void showHomePage();
    int indexOfTab(TabPage *page) const;
    void refreshTabBar();
    void refreshTab(TabPage *page);
    void updateWindowTitle();

    void newLocalTab();
    void openLocalEnvironment(const QString &distribution);
    void openProfileTab(const QString &profileId);
    void closeCurrentPane();
    void splitCurrentPane(Qt::Orientation orientation);
    void onSplitRequested(TabPage *tab, Pane *source, Qt::Orientation orientation,
                          SessionRequest request);
    void onReconnectRequested(Pane *pane);
    void onReconnectWithProxyRequested(Pane *pane);
    void onReconnectWithoutProxyRequested(Pane *pane);
    void onPaneSessionEstablished(Pane *pane);
    void onPaneSessionEndedUnexpectedly(Pane *pane, bool wasEstablished);
    void scheduleAutoReconnect(Pane *pane);
    void cancelAutoReconnect(Pane *pane, bool clearStatus);
    void cancelAllAutoReconnects(bool clearStatus);
    void openSftpPanel(Pane *pane);
    void openSftpPanelAt(Pane *pane, const QString &remoteDirectory,
                         bool navigateIfOpen = false);
    void openTerminalAtRemoteDirectory(Pane *pane, const QString &remoteDirectory);
    void openLocalDirectoryInFileManager(const QString &localDirectory);
    void focusPaneDirection(Qt::ArrowType direction);
    void nextTab(int delta);
    void zoomFont(int delta);
    void resetFontSize();
    void toggleMaximize();
    void toggleFullScreen();
    void showSettings(const QString &page);
    void showProfilesMenu();
    void toggleHostTreeSidebar();
    void showHostTreeSidebar(bool focusSearch = true);
    void closeHostTreeSidebar(bool animate = true);
    void quickConnect();
    void showTunnelManager();
    void editProfile(const QString &profileId);
    void duplicateProfile(const QString &profileId);
    void deleteProfile(const QString &profileId);
    void renameProfileGroup(const QString &group);
    void openProfileTabWithProxy(const QString &profileId);
    void startAutoStartTunnels();
    void onTunnelStateChanged(const QString &tunnelId);
    void retryPendingTunnelsForProfile(const QString &profileId);
    bool profileHasStartingTerminal(const QString &profileId) const;
    bool profileHasActiveTerminal(const QString &profileId) const;
    void clearTunnelAuthTracking();
    QString activeTerminalControlPath(const SshProfile &profile,
                                      const QVector<JumpHost> &jumps) const;

#ifdef Q_OS_MACOS
    void buildMacMenuBar();
#endif

    void applySettingsData(const AppConfigData &data);
    LaunchSpec fallbackLaunchSpec(const SessionRequest &request, const QString &reason) const;
    void collectLeafRequests(const SessionNodeState &node, QVector<SessionRequest> *out) const;

    void createProfile(const QString &initialGroup = QString());
    void focusCurrentPane();

    enum class HostTreeAnimationMode {
        None,
        Opening,
        Closing,
    };
    int hostTreeTargetWidth() const;
    void ensureHostTreeAnimation();
    void startHostTreeOpenAnimation(int startWidth, int targetWidth);
    void startHostTreeCloseAnimation(int startWidth);
    void finishHostTreeAnimation();
    void stopHostTreeAnimation();
    void setHostTreeLayoutFrozen(bool frozen);
    void unfreezeAllTerminalViews();
    void syncTitleBarTabOffset(int sidebarWidth);

    void refreshWorkspaceStatusBar();
    void applyChromeVisibility();
    AppearanceSettings displayAppearance() const;
    int effectiveFontSize() const;
    void applyDisplayAppearance();
    void initializeHostTreeState();
    void applyInitialHostTreeState();
    void persistHostTreeOpen(bool open);
    void persistHostTreeWidth();
    void persistCollapsedProfileGroups();
    void syncHostTreeStateToData(bool includeOpen);
    QStringList collapsedProfileGroupKeys() const;

    void applyInitialGeometry();
    void refreshSavedSession();
    void scheduleSave();
    void saveNow(bool showErrors);
    void showError(const QString &title, const QString &message);
    void showAbout();
    void pruneEphemeralProfiles();

    QString configDir_;
    ConfigRepository configRepository_;
    AppConfigData &data_;
    CredentialVault vault_;
    CredentialPromptService promptService_;
    QString startupProfile_;
    QString startupDirectory_;
    bool restoreAllowed_ = true;
    bool closing_ = false;
    bool exitPromptsBlocked_ = false;
    bool sftpExitTimerStarted_ = false;
    QPointer<QWidget> settingsDialog_;

    FramedWindow *frame_ = nullptr;
    TitleBar *titleBar_ = nullptr;
    HomePage *homePage_ = nullptr;
#ifdef Q_OS_MACOS
    QMenuBar *macMenuBar_ = nullptr;
#endif
    QSplitter *bodySplitter_ = nullptr;
    HostTreeDrawer *hostTreeDrawer_ = nullptr;
    HostTreeSidebar *hostTreeSidebar_ = nullptr;
    QVariantAnimation *hostTreeAnimation_ = nullptr;
    HostTreeAnimationMode hostTreeAnimationMode_ = HostTreeAnimationMode::None;
    int hostTreeAnimStartWidth_ = 0;
    int hostTreeWidth_ = 0;
    bool hostTreeOpen_ = false;
    bool hostTreeInitialStateApplied_ = false;
    bool hostTreeSuppressedByNarrow_ = false;
    QTimer *hostTreeWidthPersistTimer_ = nullptr;
    QTimer *vaultAutoLockTimer_ = nullptr;
    qint64 vaultLastActivityMs_ = 0;
    QStackedWidget *stack_ = nullptr;
    WorkspaceStatusBar *workspaceStatusBar_ = nullptr;
    int zoomDelta_ = 0;
    QVector<TabPage *> tabs_;
    int currentTab_ = -1;
    QTimer *saveTimer_ = nullptr;
    QMap<QString, std::function<void()>> shortcutActions_;
    QMap<QString, QAction *> shortcutMenuActions_;
    QVector<QShortcut *> shortcutObjects_;
    std::deque<QPair<QPointer<Pane>, LaunchSpec>> pendingBuiltinStarts_;
    QVector<QPair<QPointer<Pane>, QString>> pendingSftpOpens_;
    struct ClosedTab {
        SessionNodeState layout;
        QString customTitle;
        int activePaneIndex = 0;
    };
    QVector<ClosedTab> closedTabs_;
    AutoReconnectCoordinator autoReconnect_;
    SshTunnelManager *tunnelManager_ = nullptr;
    TunnelCoordinator tunnelCoordinator_;
    QPointer<QWidget> tunnelManagerWindow_;
    bool startingBuiltin_ = false;
};

} // namespace zerminal
