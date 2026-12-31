#include "ui/PaneDropOverlay.h"

#include "ui/Theme.h"

#include <QAbstractAnimation>
#include <QEasingCurve>
#include <QFontMetricsF>
#include <QPainter>
#include <QPainterPath>
#include <QVariantAnimation>
#include <QCoreApplication>

namespace zetty {

PaneDropOverlay::PaneDropOverlay(QWidget *parent)
    : QWidget(parent)
{
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setAttribute(Qt::WA_TranslucentBackground, true);
    setFocusPolicy(Qt::NoFocus);

    appearAnim_ = new QVariantAnimation(this);
    appearAnim_->setDuration(130);
    appearAnim_->setEasingCurve(QEasingCurve::OutCubic);
    connect(appearAnim_, &QVariantAnimation::valueChanged, this,
            [this](const QVariant &value) {
                appearProgress_ = value.toReal();
                update();
            });

    previewAnim_ = new QVariantAnimation(this);
    previewAnim_->setDuration(140);
    previewAnim_->setEasingCurve(QEasingCurve::OutCubic);
    connect(previewAnim_, &QVariantAnimation::valueChanged, this,
            [this](const QVariant &value) {
                const qreal t = value.toReal();
                previewRect_ = QRectF(
                    previewFrom_.x() + (previewTo_.x() - previewFrom_.x()) * t,
                    previewFrom_.y() + (previewTo_.y() - previewFrom_.y()) * t,
                    previewFrom_.width()
                        + (previewTo_.width() - previewFrom_.width()) * t,
                    previewFrom_.height()
                        + (previewTo_.height() - previewFrom_.height()) * t);
                update();
            });

    ghostMoveAnim_ = new QVariantAnimation(this);
    ghostMoveAnim_->setDuration(90);
    ghostMoveAnim_->setEasingCurve(QEasingCurve::OutCubic);
    connect(ghostMoveAnim_, &QVariantAnimation::valueChanged, this,
            [this](const QVariant &value) {
                const qreal t = value.toReal();
                ghostRect_.moveTopLeft(QPointF(
                    ghostMoveFrom_.x()
                        + (ghostMoveTo_.x() - ghostMoveFrom_.x()) * t,
                    ghostMoveFrom_.y()
                        + (ghostMoveTo_.y() - ghostMoveFrom_.y()) * t));
                update();
            });

    ghostAppearAnim_ = new QVariantAnimation(this);
    ghostAppearAnim_->setDuration(160);
    ghostAppearAnim_->setEasingCurve(QEasingCurve::OutCubic);
    connect(ghostAppearAnim_, &QVariantAnimation::valueChanged, this,
            [this](const QVariant &value) {
                ghostAppear_ = value.toReal();
                update();
            });

    finishAnim_ = new QVariantAnimation(this);
    finishAnim_->setDuration(170);
    finishAnim_->setEasingCurve(QEasingCurve::OutCubic);
    connect(finishAnim_, &QVariantAnimation::valueChanged, this,
            [this](const QVariant &value) {
                const qreal t = value.toReal();
                finishProgress_ = t;
                ghostRect_ = QRectF(
                    finishFromRect_.x()
                        + (finishToRect_.x() - finishFromRect_.x()) * t,
                    finishFromRect_.y()
                        + (finishToRect_.y() - finishFromRect_.y()) * t,
                    finishFromRect_.width()
                        + (finishToRect_.width() - finishFromRect_.width()) * t,
                    finishFromRect_.height()
                        + (finishToRect_.height() - finishFromRect_.height()) * t);
                ghostOpacity_ = finishStartOpacity_ * (1.0 - t);
                update();
            });
    connect(finishAnim_, &QVariantAnimation::finished, this, [this]() {
        clearGhost();
        targetRects_.clear();
        previewRect_ = QRectF();
        previewFrom_ = QRectF();
        previewTo_ = QRectF();
        pulseRect_ = QRect();
        finishProgress_ = 1.0;
        update();
        hide();
    });
    hide();
}

void PaneDropOverlay::beginDrag(const QPixmap &snapshot, const QPoint &localCursor)
{
    stopAnimations();
    targetRects_.clear();
    previewRect_ = QRectF();
    previewFrom_ = QRectF();
    previewTo_ = QRectF();
    pulseRect_ = QRect();
    finishProgress_ = 1.0;
    appearProgress_ = 0.0;
    appearAnim_->setStartValue(0.0);
    appearAnim_->setEndValue(1.0);
    appearAnim_->start();

    ghostPixmap_ = snapshot;
    ghostRect_ = QRectF();
    ghostOpacity_ = 0.0;
    ghostAppear_ = 1.0;
    if (!snapshot.isNull()) {
        const qreal dpr = snapshot.devicePixelRatio() > 0.0
            ? snapshot.devicePixelRatio()
            : 1.0;
        const qreal logicalWidth = snapshot.width() / dpr;
        const qreal logicalHeight = snapshot.height() / dpr;
        const qreal scale = qMin<qreal>(
            1.0, qMin(250.0 / qMax<qreal>(1.0, logicalWidth),
                      170.0 / qMax<qreal>(1.0, logicalHeight)));
        ghostRect_ = QRectF(QPointF(localCursor) + QPointF(16.0, 16.0),
                            QSizeF(logicalWidth * scale, logicalHeight * scale));
        ghostMoveFrom_ = ghostRect_.topLeft();
        ghostMoveTo_ = ghostMoveFrom_;
        ghostOpacity_ = 0.84;
        ghostAppear_ = 0.0;
        ghostAppearAnim_->setStartValue(0.0);
        ghostAppearAnim_->setEndValue(1.0);
        ghostAppearAnim_->start();
    }
    update();
}

void PaneDropOverlay::setTargetRects(const QVector<QRect> &rects)
{
    targetRects_ = rects;
    update();
}

void PaneDropOverlay::setGhostTarget(const QPoint &localCursor)
{
    if (ghostPixmap_.isNull()
        || finishAnim_->state() == QAbstractAnimation::Running) {
        return;
    }
    const QPointF target = QPointF(localCursor) + QPointF(16.0, 16.0);
    if (ghostMoveTo_ == target)
        return;
    ghostMoveFrom_ = ghostRect_.topLeft();
    ghostMoveTo_ = target;
    ghostMoveAnim_->stop();
    ghostMoveAnim_->setStartValue(0.0);
    ghostMoveAnim_->setEndValue(1.0);
    ghostMoveAnim_->start();
}

void PaneDropOverlay::setActivePreview(const QRect &rect)
{
    const QRectF target(rect);
    if (target.isEmpty()) {
        previewAnim_->stop();
        previewRect_ = QRectF();
        previewFrom_ = QRectF();
        previewTo_ = QRectF();
        update();
        return;
    }
    if (previewTo_ == target
        && previewAnim_->state() != QAbstractAnimation::Running) {
        return;
    }
    if (previewRect_.isEmpty()) {
        const qreal insetX = target.width() * 0.06;
        const qreal insetY = target.height() * 0.06;
        previewFrom_ = target.adjusted(insetX, insetY, -insetX, -insetY);
    } else {
        previewFrom_ = previewRect_;
    }
    previewTo_ = target;
    previewAnim_->stop();
    previewAnim_->setStartValue(0.0);
    previewAnim_->setEndValue(1.0);
    previewAnim_->start();
}

void PaneDropOverlay::finishDrag(const QRect &landedRect, bool accepted)
{
    appearAnim_->stop();
    previewAnim_->stop();
    ghostMoveAnim_->stop();
    ghostAppearAnim_->stop();
    targetRects_.clear();
    previewRect_ = QRectF();
    previewFrom_ = QRectF();
    previewTo_ = QRectF();
    finishProgress_ = 0.0;
    finishFromRect_ = ghostRect_;
    finishStartOpacity_ = ghostOpacity_ * ghostAppear_;
    ghostOpacity_ = finishStartOpacity_;
    ghostAppear_ = 1.0;
    if (accepted && landedRect.isValid() && !ghostPixmap_.isNull()) {
        finishToRect_ = QRectF(landedRect);
        pulseRect_ = landedRect;
    } else {
        finishToRect_ = ghostRect_;
        pulseRect_ = QRect();
    }
    if (ghostPixmap_.isNull()) {
        reset();
        return;
    }
    finishAnim_->stop();
    finishAnim_->setStartValue(0.0);
    finishAnim_->setEndValue(1.0);
    finishAnim_->start();
    update();
}

void PaneDropOverlay::reset()
{
    stopAnimations();
    targetRects_.clear();
    previewRect_ = QRectF();
    previewFrom_ = QRectF();
    previewTo_ = QRectF();
    pulseRect_ = QRect();
    finishProgress_ = 1.0;
    appearProgress_ = 1.0;
    clearGhost();
    update();
    hide();
}

void PaneDropOverlay::paintEvent(QPaintEvent *)
{
    const Theme &t = theme();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    if (!targetRects_.isEmpty() && appearProgress_ > 0.01) {
        QColor outline = t.accent;
        outline.setAlpha(qRound(120.0 * appearProgress_));
        painter.setPen(QPen(outline, 1.25));
        painter.setBrush(Qt::NoBrush);
        for (const QRect &rect : targetRects_) {
            painter.drawRoundedRect(
                QRectF(rect).adjusted(1.0, 1.0, -1.0, -1.0), 6.0, 6.0);
        }
    }

    if (!previewRect_.isEmpty()) {
        QColor fill = t.accent;
        fill.setAlpha(48);
        QColor border = t.accent;
        border.setAlpha(235);
        painter.setPen(QPen(border, 2.0));
        painter.setBrush(fill);
        painter.drawRoundedRect(
            previewRect_.adjusted(1.0, 1.0, -1.0, -1.0), 6.0, 6.0);

        if (previewRect_.width() >= 110.0 && previewRect_.height() >= 48.0) {
            const QString label = QCoreApplication::translate("zetty", "松开以放置");
            const QFont font = uiFont(12, QFont::DemiBold);
            painter.setFont(font);
            const QFontMetricsF metrics(font);
            const QSizeF pill(metrics.horizontalAdvance(label) + 22.0,
                              metrics.height() + 10.0);
            const QRectF pillRect(
                previewRect_.center().x() - pill.width() / 2.0,
                previewRect_.center().y() - pill.height() / 2.0,
                pill.width(), pill.height());
            QColor pillBackground = t.panelBg;
            pillBackground.setAlpha(225);
            painter.setPen(QPen(border, 1.0));
            painter.setBrush(pillBackground);
            painter.drawRoundedRect(pillRect, pill.height() / 2.0,
                                    pill.height() / 2.0);
            painter.setPen(t.textPrimary);
            painter.drawText(pillRect, Qt::AlignCenter, label);
        }
    }

    if (!pulseRect_.isEmpty() && finishProgress_ < 0.999) {
        QColor pulse = t.accent;
        pulse.setAlpha(qRound(190.0 * (1.0 - finishProgress_)));
        painter.setPen(QPen(pulse, 2.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(
            QRectF(pulseRect_).adjusted(1.0, 1.0, -1.0, -1.0), 6.0, 6.0);
    }

    if (!ghostPixmap_.isNull() && !ghostRect_.isEmpty()) {
        const qreal alpha =
            qBound<qreal>(0.0, ghostOpacity_ * ghostAppear_, 1.0);
        if (alpha > 0.01) {
            QRectF target = ghostRect_;
            if (ghostAppear_ < 0.999) {
                const qreal scale = 0.9 + 0.1 * ghostAppear_;
                const QPointF center = target.center();
                const QSizeF size = target.size() * scale;
                target = QRectF(center.x() - size.width() / 2.0,
                                center.y() - size.height() / 2.0,
                                size.width(), size.height());
            }
            painter.save();
            painter.setOpacity(alpha);
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(0, 0, 0, 70));
            painter.drawRoundedRect(
                target.translated(0.0, 5.0).adjusted(-1.0, -1.0, 1.0, 1.0),
                8.0, 8.0);
            QPainterPath clip;
            clip.addRoundedRect(target, 8.0, 8.0);
            painter.save();
            painter.setClipPath(clip);
            painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
            painter.drawPixmap(target, ghostPixmap_,
                               QRectF(ghostPixmap_.rect()));
            painter.restore();
            QColor border = t.accent;
            border.setAlpha(200);
            painter.setPen(QPen(border, 1.5));
            painter.setBrush(Qt::NoBrush);
            painter.drawRoundedRect(target, 8.0, 8.0);
            painter.restore();
        }
    }
}

void PaneDropOverlay::stopAnimations()
{
    appearAnim_->stop();
    previewAnim_->stop();
    ghostMoveAnim_->stop();
    ghostAppearAnim_->stop();
    finishAnim_->stop();
}

void PaneDropOverlay::clearGhost()
{
    ghostPixmap_ = QPixmap();
    ghostRect_ = QRectF();
    ghostOpacity_ = 0.0;
    ghostAppear_ = 1.0;
}

} // namespace zetty
