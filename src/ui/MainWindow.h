#pragma once

#include "core/CredentialVault.h"
#include "core/Models.h"
#include "core/SshPrompt.h"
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

class QAction;
class QCloseEvent;
class QDialog;
class QEvent;
class QShortcut;
class QMenuBar;
class QStackedWidget;
class QTimer;

namespace zerminal {

class FramedWindow;
class HomePage;
class SshTunnelManager;
class TitleBar;
class ZTabBar;

/// Top-level zerminal window: frameless chrome, tabs, split panes,
/// session restore, prompts, settings and persistence orchestration.
class MainWindow : public QWidget {
    Q_OBJECT

public:
    MainWindow(const QString &configDir, const AppConfigData &config,
               const QString &startupProfile, bool restoreAllowed, QWidget *parent = nullptr);
    ~MainWindow() override;

    void showWindow();
    void shutdownSftpForExit();
    SshPromptResponse handleSshPrompt(const SshPromptRequest &request);

protected:
    void closeEvent(QCloseEvent *event) override;
    void changeEvent(QEvent *event) override;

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
                    const QString &sftpInitialDirectory = QString());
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
    void openProfileTab(const QString &profileId);
    void closeCurrentPane();
    void splitCurrentPane(Qt::Orientation orientation);
    void onSplitRequested(TabPage *tab, Pane *source, Qt::Orientation orientation,
                          SessionRequest request);
    void onReconnectRequested(Pane *pane);
    void onPaneSessionEstablished(Pane *pane);
    void onPaneSessionEndedUnexpectedly(Pane *pane, bool wasEstablished);
    void scheduleAutoReconnect(Pane *pane);
    void startAutoReconnectAttempt(Pane *pane);
    void cancelAutoReconnect(Pane *pane, bool clearStatus);
    void cancelAllAutoReconnects(bool clearStatus);
    int reconnectDelaySeconds(int attempt) const;
    void openSftpPanel(Pane *pane);
    void openSftpPanelAt(Pane *pane, const QString &remoteDirectory,
                         bool navigateIfOpen = false);
    void openTerminalAtRemoteDirectory(Pane *pane, const QString &remoteDirectory);
    void focusPaneDirection(Qt::ArrowType direction);
    void nextTab(int delta);
    void zoomFont(int delta);
    void resetFontSize();
    void toggleMaximize();
    void toggleFullScreen();
    void showSettings(const QString &page);
    void showProfilesMenu();
    void quickConnect();
    AppConfigData launchConfig() const;
    void showTunnelManager();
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

    void createProfile();

    void handleSshPromptAsync(const SshPromptRequest &request,
                              SshPromptResponseCallback callback,
                              SshPromptCancelledCallback isCancelled = {});
    SshPromptResponse runSshPromptDialog(const SshPromptRequest &request,
                                         SshPromptCancelledCallback isCancelled = {});
    void processNextSshPrompt();
    void cancelPendingSshPrompts();
    bool saveVaultSecret(const QString &key, const QString &secret,
                         SshPromptCancelledCallback isCancelled = {});

    void applyInitialGeometry();
    void refreshSavedSession();
    void scheduleSave();
    void saveNow(bool showErrors);
    void showError(const QString &title, const QString &message);
    void showAbout();
    void pruneEphemeralProfiles();

    QString configDir_;
    AppConfigData data_;
    CredentialVault vault_;
    QString startupProfile_;
    bool restoreAllowed_ = true;
    bool closing_ = false;
    bool exitPromptsBlocked_ = false;
    bool sftpExitTimerStarted_ = false;
    struct PendingSshPrompt {
        SshPromptRequest request;
        SshPromptResponseCallback callback;
        SshPromptCancelledCallback isCancelled;
    };
    QVector<PendingSshPrompt> pendingSshPrompts_;
    bool promptProcessing_ = false;
    QPointer<QDialog> activePromptDialog_;
    QPointer<QWidget> settingsDialog_;

    FramedWindow *frame_ = nullptr;
    TitleBar *titleBar_ = nullptr;
    HomePage *homePage_ = nullptr;
#ifdef Q_OS_MACOS
    QMenuBar *macMenuBar_ = nullptr;
#endif
    QStackedWidget *stack_ = nullptr;
    QVector<TabPage *> tabs_;
    int currentTab_ = -1;
    QTimer *saveTimer_ = nullptr;
    QMap<QString, std::function<void()>> shortcutActions_;
    QMap<QString, QAction *> shortcutMenuActions_;
    QVector<QShortcut *> shortcutObjects_;
    QVector<QPair<QPointer<Pane>, LaunchSpec>> pendingBuiltinStarts_;
    QVector<QPair<QPointer<Pane>, QString>> pendingSftpOpens_;
    struct ClosedTab {
        SessionNodeState layout;
        QString customTitle;
        int activePaneIndex = 0;
    };
    QVector<ClosedTab> closedTabs_;
    struct AutoReconnectState {
        QPointer<Pane> pane;
        QTimer *timer = nullptr;
        int attempts = 0;
    };
    QHash<Pane *, AutoReconnectState> autoReconnectStates_;
    QHash<QString, SshProfile> ephemeralProfiles_;
    SshTunnelManager *tunnelManager_ = nullptr;
    QPointer<QWidget> tunnelManagerWindow_;
    QSet<QString> pendingTunnelAuthRetries_;
    QSet<QString> autoOpenedTunnelAuth_;
    QSet<QString> autoRetryingTunnelIds_;
    bool startingBuiltin_ = false;
};

} // namespace zerminal
