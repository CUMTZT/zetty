#pragma once

#include "core/Models.h"
#include "ui/IconPainter.h"
#include "ui/WindowDragHelper.h"

#include <QMap>
#include <QWidget>

namespace zerminal {

class IconButton;
class ZTabBar;

/// Frameless-window title bar: tab strip, new-tab / connections / settings
/// buttons and window controls. Empty areas can be dragged to move the window.
class TitleBar : public QWidget {
    Q_OBJECT

public:
    explicit TitleBar(QWidget *parent = nullptr);

    ZTabBar *tabBar() const { return tabBar_; }
    void setMaximized(bool maximized);
    void setHostTreeOpen(bool open);
    void setTabBarLeftX(int x);
    void setShortcutConfig(const QMap<QString, ShortcutState> &shortcuts);

signals:
    void newTabRequested();
    void localEnvironmentRequested(const QString &distribution);
    void profilesRequested();
    void settingsRequested();
    void minimizeRequested();
    void maximizeToggleRequested();
    void closeRequested();

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;

private:
    ZTabBar *tabBar_ = nullptr;
    IconButton *addTabButton_ = nullptr;
    IconButton *profilesButton_ = nullptr;
    QWidget *tabBarLeadSpacer_ = nullptr;
    IconButton *settingsButton_ = nullptr;
    IconButton *minimizeButton_ = nullptr;
    IconButton *maximizeButton_ = nullptr;
    IconButton *closeButton_ = nullptr;
    QMap<QString, ShortcutState> shortcuts_;
    WindowDragHelper windowDrag_;
};

} // namespace zerminal
