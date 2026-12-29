#pragma once

#include "ui/ZTabBar.h"

#include <QString>
#include <QVector>
#include <QWidget>

class QLabel;
class QPushButton;

namespace zerminal {

/// Compact, theme-aware workspace footer showing the active pane's state,
/// identity, SSH backend/proxy badges, tunnel count and terminal grid.
class WorkspaceStatusBar : public QWidget {
    Q_OBJECT

public:
    struct SessionInfo {
        QString stateText;
        TabInfo::Status status = TabInfo::Status::Running;
        bool canReconnect = false;
        QString sessionText;
        QString backendText;
        QString profileId;
        bool backendEditable = false;
        QString proxyText;
        QString proxyTooltip;
        int columns = 0;
        int rows = 0;
        int zoomPercent = 100;
        int activeTunnels = 0;
        bool vaultVisible = false;
        bool vaultExists = false;
        bool vaultUnlocked = false;
    };

    explicit WorkspaceStatusBar(QWidget *parent = nullptr);

    void setReady(int profileCount, int activeTunnels,
                  bool vaultVisible = false, bool vaultExists = false,
                  bool vaultUnlocked = false);
    void setSession(const SessionInfo &info);
    QString stateText() const;
    QSize minimumSizeHint() const override { return QSize(0, 24); }

signals:
    void reconnectRequested();
    void editProfileRequested(const QString &profileId);
    void proxyReconnectRequested();
    void tunnelManagerRequested();
    void vaultActionRequested();
    void zoomResetRequested();

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;

private:
    void buildUi();
    void applyTheme();
    void updateStateIcon();
    void updateResponsiveVisibility();
    void updateTunnelText(int activeTunnels);
    void updateVaultButton(bool visible, bool exists, bool unlocked);

    QPushButton *stateButton_ = nullptr;
    QLabel *sessionLabel_ = nullptr;
    QPushButton *backendButton_ = nullptr;
    QPushButton *proxyButton_ = nullptr;
    QPushButton *vaultButton_ = nullptr;
    QPushButton *tunnelButton_ = nullptr;
    QLabel *encodingLabel_ = nullptr;
    QLabel *termLabel_ = nullptr;
    QLabel *gridLabel_ = nullptr;
    QPushButton *zoomButton_ = nullptr;

    QVector<QPair<QWidget *, bool>> segmentBaseVisible_;
    QVector<QWidget *> hideOrder_;
    int stateKind_ = 0;
    bool canReconnect_ = false;
    bool backendEditable_ = false;
    QString profileId_;
    bool updatingVisibility_ = false;
};

} // namespace zerminal
