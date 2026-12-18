#pragma once

#include <QVector>
#include <QWidget>

class QContextMenuEvent;
class QTimer;
class QVariantAnimation;

namespace zerminal {

struct TabInfo {
    enum Kind {
        Local = 0,
        Ssh = 1,
        SshWithJumps = 2,
    };
    enum Status {
        Starting = 0,
        Running = 1,
        Exited = 2,
        Unknown = 3,
    };

    QString title;
    Kind kind = Local;
    Status status = Running;
    bool attention = false;
};

/// Custom-drawn, horizontally scrollable tab strip shown in the title bar.
class ZTabBar : public QWidget {
    Q_OBJECT

public:
    explicit ZTabBar(QWidget *parent = nullptr);

    void setTabs(const QVector<TabInfo> &tabs, int current);
    void setCurrentIndex(int index);
    void updateTab(int index, const TabInfo &info);

    int count() const { return entries_.size(); }
    int currentIndex() const { return current_; }
    const TabInfo &tabInfo(int index) const { return entries_.at(index).info; }

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override
    {
        return entries_.isEmpty() ? QSize(0, 38) : QSize(120, 38);
    }

signals:
    void tabSelected(int index);
    void tabCloseRequested(int index);
    void tabMoveRequested(int from, int to);
    void tabContextMenuRequested(int index, const QPoint &globalPos);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    struct Entry {
        TabInfo info;
        QRectF rect;
        QRectF closeRect;
        qreal visualOffset = 0.0;
    };
    QRectF tabVisualRect(const Entry &entry) const;
    int indexAt(const QPointF &pos, bool *onClose = nullptr) const;
    int dropIndexAt(const QPointF &pos) const;
    void relayout();
    void clampScroll();
    void ensureCurrentVisible();
    void updateHover(const QPointF &pos);
    void beginTabDrag(const QPoint &globalPos);
    void clearTabDrag();
    void updateTabDragAutoScroll(const QPointF &pos);
    void updateTabDragOffsets();

    QVector<Entry> entries_;
    int current_ = -1;
    int hover_ = -1;
    bool closeHover_ = false;
    qreal totalWidth_ = 0;
    qreal scrollOffset_ = 0;
    bool dragging_ = false;
    bool tabDragging_ = false;
    int tabPressIndex_ = -1;
    int tabDropIndex_ = -1;
    QPoint tabPressGlobal_;
    QWidget *tabDragGhost_ = nullptr;
    QPoint tabDragOffset_;
    QTimer *tabDragScrollTimer_ = nullptr;
    QVariantAnimation *tabMoveAnimation_ = nullptr;
    QVector<qreal> tabMoveTargets_;
    QVector<qreal> tabMoveStarts_;
    int tabDragScrollDirection_ = 0;
    QPointF tabDragLocalPos_;
    bool wasMaximized_ = false;
    QPoint dragOffset_;
    QPoint pressGlobal_;
    qreal pressFraction_ = 0.0;
};

} // namespace zerminal
