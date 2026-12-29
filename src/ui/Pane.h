#pragma once

#include "core/Models.h"
#include "core/SftpClient.h"
#include "ui/TerminalView.h"
#include "ui/ZTabBar.h"

#include <QWidget>
#include <QMap>

class QSplitter;
class QVariantAnimation;

namespace zerminal {

class PaneStatusBar;
class PaneBanner;
class TerminalSearchBar;
class SftpDrawer;
class SftpPanel;

/// One terminal pane consisting of a status bar and a TerminalView. The
/// pane owns the session request so splitting can duplicate the same host.
class Pane : public QWidget {
    Q_OBJECT

public:
    explicit Pane(const SessionRequest &request, QWidget *parent = nullptr);
    ~Pane() override;

    TerminalView *view() const { return view_; }
    SessionRequest request() const { return request_; }
    QString currentDirectory() const
    {
        const QString directory = view_ ? view_->currentDirectory() : QString();
        if (!directory.isEmpty())
            return directory;
        const QString prompted = view_ ? view_->promptDirectory() : QString();
        // Restored shells may not emit OSC 7/1337 until the user changes
        // directory again; prefer the visible shell prompt, then fall back to
        // the explicit session directory.
        return prompted.isEmpty() ? request_.remoteDirectory : prompted;
    }

    void setPromptHandler(TerminalView::PromptHandler handler);
    void openSearch();
    void openSftpPanel(const SftpLaunchSpec &spec, bool navigateIfOpen = false);
    void shutdownSftpPanel();
    void uploadLocalFiles(const QStringList &files);
    bool startSession(const LaunchSpec &spec);
    void showDisconnected(const LaunchSpec &spec, const QString &reason);
    void applySettings(const AppearanceSettings &appearance,
                       const TerminalSettings &terminal);
    void applyShortcutSettings(const QMap<QString, ShortcutState> &shortcuts);
    void applySftpSettings(const SftpSettings &settings);
    void setSftpReconnectPolicy(bool enabled, int maxAttempts, int intervalMs);

    void setActive(bool active);
    void setFramed(bool framed);
    void setDragHandleVisible(bool visible);
    void setMaximizeVisible(bool visible);
    void setPaneMaximized(bool maximized);
    bool isActive() const { return active_; }
    bool hasRunningProcess() const { return view_ && view_->hasRunningProcess(); }
    bool hasPendingSftpEdits() const;
    bool isSftpPanelOpen() const { return sftpPanelOpenState_; }
    void focusTerminal();

    QString tabTitle() const;
    QString displayName() const { return displayName_; }
    QString lastExitMessage() const;
    TabInfo::Kind tabKind() const;
    TabInfo::Status tabStatus() const;

signals:
    void activated(Pane *pane);
    void closeRequested(Pane *pane);
    void splitRequested(Pane *source, Qt::Orientation orientation, SessionRequest request);
    void reconnectRequested(Pane *pane);
    void reconnectWithProxyRequested(Pane *pane);
    void reconnectWithoutProxyRequested(Pane *pane);
    void maximizeRequested(Pane *pane);
    void paneDragStarted(Pane *pane, const QPoint &globalPos);
    void paneDragMoved(Pane *pane, const QPoint &globalPos);
    void paneDragFinished(Pane *pane, const QPoint &globalPos);
    void sftpRequested(Pane *pane);
    void openRemoteTerminalRequested(Pane *pane, const QString &remoteDirectory);
    void openLocalDirectoryRequested(const QString &localDirectory);
    void sftpSettingsChanged(const SftpSettings &settings);
    void sftpOpenChanged(bool open);
    void titleChanged(Pane *pane);
    void stateChanged(Pane *pane);

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private slots:
    void onViewStateChanged();
    void onViewTitleChanged();
    void activatePane();

private:
    enum class SftpAnimationMode {
        None,
        Opening,
        Closing,
    };

    void closeSearch();
    void updateMetadata(const LaunchSpec &spec);
    void updateStatusBar();
    void updateConnectionBanner();
    void layoutBanner();
    void closeSftpPanel(bool animate);
    void destroySftpPanelNow();
    void ensureSftpAnimation();
    void startSftpOpenAnimation(int startWidth, int targetWidth);
    void startSftpCloseAnimation(int startWidth);
    int sftpSidebarTargetWidth() const;
    void finishSftpAnimation();
    void setSftpPanelOpenState(bool open);
    QString connectionBadge() const;

    TerminalView *view_ = nullptr;
    QSplitter *contentSplitter_ = nullptr;
    PaneStatusBar *statusBar_ = nullptr;
    PaneBanner *banner_ = nullptr;
    TerminalSearchBar *searchBar_ = nullptr;
    SftpDrawer *sftpDrawer_ = nullptr;
    SftpPanel *sftpPanel_ = nullptr;
    QVariantAnimation *sftpAnimation_ = nullptr;
    SftpAnimationMode sftpAnimationMode_ = SftpAnimationMode::None;
    int sftpAnimStartWidth_ = 0;
    TerminalView::PromptHandler promptHandler_;
    SessionRequest request_;
    QString displayName_;
    QString detail_;
    QString connectionLabel_;
    QStringList jumpNames_;
    bool local_ = true;
    bool builtinSsh_ = false;
    QMap<QString, ShortcutState> shortcuts_;
    SftpSettings sftpSettings_;
    SftpLaunchSpec sftpSpec_;
    SftpLaunchSpec pendingSftpSpec_;
    bool hasPendingSftpSpec_ = false;
    bool sftpAutoReconnect_ = true;
    bool sftpPanelOpenState_ = false;
    int sftpReconnectMaxAttempts_ = 3;
    int sftpReconnectIntervalMs_ = 2000;
    bool active_ = false;
    bool framed_ = false;
};

} // namespace zerminal
