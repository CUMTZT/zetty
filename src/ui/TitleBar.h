#pragma once

#include "core/Models.h"
#include "ui/IconPainter.h"

#include <QMap>
#include <QPoint>
#include <QWidget>

class QPushButton;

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
    void setShortcutConfig(const QMap<QString, ShortcutState> &shortcuts);

signals:
    void newTabRequested();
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
    QPushButton *profilesButton_ = nullptr;
    IconButton *settingsButton_ = nullptr;
    IconButton *minimizeButton_ = nullptr;
    IconButton *maximizeButton_ = nullptr;
    IconButton *closeButton_ = nullptr;
    QMap<QString, ShortcutState> shortcuts_;

    bool dragging_ = false;
    bool wasMaximized_ = false;
    QPoint dragOffset_;
    qreal pressFraction_ = 0.5;
    QPoint pressGlobal_;
};

} // namespace zerminal
