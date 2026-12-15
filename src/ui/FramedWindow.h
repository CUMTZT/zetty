#pragma once

#include <QWidget>

class QVBoxLayout;

namespace zerminal {

/// Root container for the frameless main window. It paints a subtle frame and
/// implements the invisible-to-content edge resize behavior.
class FramedWindow : public QWidget {
    Q_OBJECT

public:
    explicit FramedWindow(QWidget *parent = nullptr);

    void setContent(QWidget *content);
    void setMaximizedState(bool maximized);

    int frameWidth() const { return margin_; }

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    Qt::Edges edgesAt(const QPoint &pos) const;
    void updateCursor(const QPoint &pos);

    QVBoxLayout *layout_ = nullptr;
    QWidget *content_ = nullptr;
    int margin_ = 4;
    bool maximized_ = false;
    Qt::Edges resizeEdges_;
    QRect startGeometry_;
    QPoint startGlobal_;
};

} // namespace zerminal

