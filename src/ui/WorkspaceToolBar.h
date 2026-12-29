#pragma once

#include "core/Models.h"
#include "ui/IconPainter.h"

#include <QMap>
#include <QSize>
#include <QVector>
#include <QWidget>

class QToolButton;

namespace zerminal {

/// Compact single-row quick action bar below the title strip. Actions are
/// disabled automatically when no session pane is active, and text labels
/// collapse to icon-only buttons in narrow windows without stealing focus.
class WorkspaceToolBar : public QWidget {
    Q_OBJECT

public:
    struct State {
        bool hasActivePane = false;
        bool activePaneRemote = false;
        bool sftpOpen = false;
        bool canReconnect = false;
        bool canDuplicate = false;
        bool canSearch = false;
    };

    explicit WorkspaceToolBar(QWidget *parent = nullptr);

    void setState(const State &state);
    void setShortcutConfig(const QMap<QString, ShortcutState> &shortcuts);
    bool isCompactMode() const { return compact_; }
    QSize minimumSizeHint() const override { return QSize(0, 32); }

signals:
    void quickConnectRequested();
    void newHostRequested();
    void newLocalTerminalRequested();
    void reconnectRequested();
    void duplicateTabRequested();
    void sftpRequested();
    void findRequested();
    void tunnelManagerRequested();
    void splitRequested(Qt::Orientation orientation);
    void zoomOutRequested();
    void zoomInRequested();

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;

private:
    QToolButton *makeButton(IconType icon, const QString &objectName,
                            const QString &text, const QString &accessibleName,
                            const QString &tooltipBase,
                            const QString &shortcutId = QString());
    void addSeparator();
    void applyTheme();
    void updateIcons();
    void updateTooltips();
    void updateResponsiveMode();
    void applySftpVisual();

    QToolButton *quickConnect_ = nullptr;
    QToolButton *newHost_ = nullptr;
    QToolButton *localTerminal_ = nullptr;
    QToolButton *reconnect_ = nullptr;
    QToolButton *duplicateTab_ = nullptr;
    QToolButton *sftp_ = nullptr;
    QToolButton *find_ = nullptr;
    QToolButton *tunnels_ = nullptr;
    QToolButton *splitRight_ = nullptr;
    QToolButton *splitDown_ = nullptr;
    QToolButton *zoomOut_ = nullptr;
    QToolButton *zoomIn_ = nullptr;

    QVector<QToolButton *> buttons_;
    QMap<QToolButton *, IconType> icons_;
    QMap<QToolButton *, QString> baseTooltips_;
    QMap<QToolButton *, QString> shortcutIds_;
    QMap<QString, ShortcutState> shortcuts_;
    State state_;
    bool compact_ = false;
};

} // namespace zerminal
