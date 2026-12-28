#pragma once

#include <QPixmap>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QVector>
#include <QWidget>

class QVariantAnimation;

namespace zerminal {

class PaneDropOverlay : public QWidget {
public:
    explicit PaneDropOverlay(QWidget *parent = nullptr);

    void beginDrag(const QPixmap &snapshot, const QPoint &localCursor);
    void setTargetRects(const QVector<QRect> &rects);
    void setGhostTarget(const QPoint &localCursor);
    void setActivePreview(const QRect &rect);
    void finishDrag(const QRect &landedRect, bool accepted);
    void reset();

protected:
    void paintEvent(QPaintEvent *) override;

private:
    void stopAnimations();
    void clearGhost();

    QVariantAnimation *appearAnim_ = nullptr;
    QVariantAnimation *previewAnim_ = nullptr;
    QVariantAnimation *ghostMoveAnim_ = nullptr;
    QVariantAnimation *ghostAppearAnim_ = nullptr;
    QVariantAnimation *finishAnim_ = nullptr;

    QVector<QRect> targetRects_;
    qreal appearProgress_ = 1.0;
    QRectF previewRect_;
    QRectF previewFrom_;
    QRectF previewTo_;
    QPixmap ghostPixmap_;
    QRectF ghostRect_;
    QPointF ghostMoveFrom_;
    QPointF ghostMoveTo_;
    qreal ghostOpacity_ = 0.0;
    qreal ghostAppear_ = 1.0;
    QRectF finishFromRect_;
    QRectF finishToRect_;
    qreal finishStartOpacity_ = 0.0;
    qreal finishProgress_ = 1.0;
    QRect pulseRect_;
};

} // namespace zerminal
