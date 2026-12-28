#pragma once

#include "ui/ShortcutUtils.h"
#include "ui/ZTabBar.h"

#include <QMap>
#include <QString>
#include <QWidget>

class QMouseEvent;
class QPaintEvent;
class QPushButton;

namespace zerminal {

class IconButton;
class PaneDragHandle;

/// Compact pane footer with connection status/label and reconnect/SFTP/split/close
/// controls. The connection label is painted, while the controls are real buttons.
class PaneStatusBar : public QWidget {
    Q_OBJECT

public:
    explicit PaneStatusBar(QWidget *parent = nullptr);

    void setGridSize(int cols, int rows);
    void setSftpOpen(bool open);
    void setBadge(const QString &badge);
    void setStatus(TabInfo::Status status);
    void setActive(bool active);
    void setFramed(bool framed);
    void setConnectionLabel(const QString &label);
    void setSftpAvailable(bool available);
    void setOpenFolderAvailable(bool available);
    void setOpenFolderEnabled(bool enabled);
    void setDragHandleVisible(bool visible);
    void setMaximizeVisible(bool visible);
    void setMaximized(bool maximized);
    void updateMaximizeTooltip();
    void setShortcutConfig(const QMap<QString, ShortcutState> &shortcuts);

signals:
    void activated();
    void dragStarted(const QPoint &globalPos);
    void dragMoved(const QPoint &globalPos);
    void dragFinished(const QPoint &globalPos);
    void reconnectRequested();
    void openFolderRequested();
    void sftpRequested();
    void splitRightRequested();
    void splitDownRequested();
    void maximizeRequested();
    void closeRequested();

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

private:
    PaneDragHandle *dragHandle_ = nullptr;
    IconButton *reconnect_ = nullptr;
    IconButton *openFolder_ = nullptr;
    QString grid_;
    QPushButton *sftp_ = nullptr;
    IconButton *splitRight_ = nullptr;
    IconButton *splitDown_ = nullptr;
    IconButton *maximize_ = nullptr;
    IconButton *close_ = nullptr;
    QMap<QString, ShortcutState> shortcuts_;
    QString badge_;
    QString label_;
    TabInfo::Status status_ = TabInfo::Status::Running;
    bool active_ = false;
    bool framed_ = false;
    bool maximized_ = false;
};

} // namespace zerminal
