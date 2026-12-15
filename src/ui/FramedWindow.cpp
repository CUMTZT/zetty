#include "ui/FramedWindow.h"
#include "core/QtCompat.h"

#include "ui/Theme.h"

#include <QMouseEvent>
#include <QPainter>
#include <QVBoxLayout>

namespace zerminal {

FramedWindow::FramedWindow(QWidget *parent)
    : QWidget(parent)
{
#ifdef Q_OS_MACOS
    // The main window uses the native macOS titlebar.  Do not draw a second
    // frame or perform manual edge resizing on top of the system frame.
    margin_ = 0;
#endif
    layout_ = new QVBoxLayout(this);
    layout_->setContentsMargins(margin_, margin_, margin_, margin_);
    layout_->setSpacing(0);
#ifndef Q_OS_MACOS
    setMouseTracking(true);
#endif
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            [this]() { update(); });
}

void FramedWindow::setContent(QWidget *content)
{
    if (content_)
        layout_->removeWidget(content_);
    content_ = content;
    if (content_) {
        layout_->addWidget(content_);
        content_->show();
    }
}

void FramedWindow::setMaximizedState(bool maximized)
{
    maximized_ = maximized;
#ifdef Q_OS_MACOS
    Q_UNUSED(maximized);
    margin_ = 0;
    layout_->setContentsMargins(0, 0, 0, 0);
    setMouseTracking(false);
    unsetCursor();
    resizeEdges_ = Qt::Edges();
#else
    const int m = maximized_ ? 0 : 4;
    margin_ = m;
    layout_->setContentsMargins(m, m, m, m);
    setMouseTracking(!maximized_);
    unsetCursor();
    resizeEdges_ = Qt::Edges();
#endif
    update();
}

void FramedWindow::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    const Theme &t = theme();
    painter.fillRect(rect(), t.windowBg);
#ifdef Q_OS_MACOS
    return;
#else
    if (maximized_ || window()->isFullScreen())
        return;
    painter.setRenderHint(QPainter::Antialiasing, false);
    QPen pen(t.borderStrong);
    pen.setWidth(1);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(rect().adjusted(0, 0, -1, -1));
#endif
}

Qt::Edges FramedWindow::edgesAt(const QPoint &pos) const
{
#ifdef Q_OS_MACOS
    Q_UNUSED(pos);
    return Qt::Edges();
#else
    if (maximized_ || window()->isMaximized() || window()->isFullScreen())
        return Qt::Edges();
    const int m = margin_ + 1;
    Qt::Edges edges;
    if (pos.x() <= m && pos.x() >= 0)
        edges |= Qt::LeftEdge;
    if (pos.x() >= width() - m && pos.x() < width())
        edges |= Qt::RightEdge;
    if (pos.y() <= m && pos.y() >= 0)
        edges |= Qt::TopEdge;
    if (pos.y() >= height() - m && pos.y() < height())
        edges |= Qt::BottomEdge;
    return edges;
#endif
}

void FramedWindow::updateCursor(const QPoint &pos)
{
    const Qt::Edges e = edgesAt(pos);
    const bool l = e.testFlag(Qt::LeftEdge);
    const bool r = e.testFlag(Qt::RightEdge);
    const bool t = e.testFlag(Qt::TopEdge);
    const bool b = e.testFlag(Qt::BottomEdge);
    if ((l && t) || (r && b))
        setCursor(Qt::SizeFDiagCursor);
    else if ((r && t) || (l && b))
        setCursor(Qt::SizeBDiagCursor);
    else if (l || r)
        setCursor(Qt::SizeHorCursor);
    else if (t || b)
        setCursor(Qt::SizeVerCursor);
    else
        unsetCursor();
}

void FramedWindow::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        const Qt::Edges edges = edgesAt(event->pos());
        if (edges) {
            resizeEdges_ = edges;
            startGeometry_ = window()->geometry();
            startGlobal_ = mouseGlobalPosition(event);
            event->accept();
            return;
        }
    }
    QWidget::mousePressEvent(event);
}

void FramedWindow::mouseMoveEvent(QMouseEvent *event)
{
    if (resizeEdges_ && (event->buttons() & Qt::LeftButton)) {
        const QPoint delta = mouseGlobalPosition(event) - startGlobal_;
        QRect r = startGeometry_;
        const int minW = qMax(window()->minimumWidth(), 760);
        const int minH = qMax(window()->minimumHeight(), 500);
        if (resizeEdges_.testFlag(Qt::LeftEdge))
            r.setLeft(qMin(r.left() + delta.x(), r.right() - minW + 1));
        if (resizeEdges_.testFlag(Qt::RightEdge))
            r.setRight(qMax(r.right() + delta.x(), r.left() + minW - 1));
        if (resizeEdges_.testFlag(Qt::TopEdge))
            r.setTop(qMin(r.top() + delta.y(), r.bottom() - minH + 1));
        if (resizeEdges_.testFlag(Qt::BottomEdge))
            r.setBottom(qMax(r.bottom() + delta.y(), r.top() + minH - 1));
        window()->setGeometry(r);
        event->accept();
        return;
    }
    updateCursor(event->pos());
    QWidget::mouseMoveEvent(event);
}

void FramedWindow::mouseReleaseEvent(QMouseEvent *event)
{
    if (resizeEdges_ && event->button() == Qt::LeftButton) {
        resizeEdges_ = Qt::Edges();
        updateCursor(event->pos());
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void FramedWindow::leaveEvent(QEvent *event)
{
    if (!resizeEdges_)
        unsetCursor();
    QWidget::leaveEvent(event);
}

} // namespace zerminal
