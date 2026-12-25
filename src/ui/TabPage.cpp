#include "ui/TabPage.h"

#include "ui/Theme.h"

#include <QAbstractAnimation>
#include <QCoreApplication>
#include <QEasingCurve>
#include <QEvent>
#include <QFontMetricsF>
#include <QList>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPointer>
#include <QResizeEvent>
#include <QShowEvent>
#include <QSplitter>
#include <QTimer>
#include <QVBoxLayout>
#include <QVariantAnimation>

#include <cmath>
#include <limits>

namespace zerminal {

namespace {

class PaneSplitter : public QSplitter {
public:
    explicit PaneSplitter(Qt::Orientation orientation, QWidget *parent = nullptr)
        : QSplitter(orientation, parent)
    {
        setHandleWidth(4);
        setChildrenCollapsible(false);
        setOpaqueResize(true);
        setStyleSheet(QStringLiteral(
            "QSplitter { background: transparent; }"
            "QSplitter::handle { background: transparent; }"));
    }

    void setInitialSizes(const QVector<int> &sizes)
    {
        pendingSizes_ = sizes;
        pendingApplied_ = false;
    }

    QVector<int> preferredSizes() const
    {
        if (!pendingSizes_.isEmpty() && !pendingApplied_)
            return pendingSizes_;
        QVector<int> result;
        for (int size : sizes())
            result.append(size);
        return result;
    }

protected:
    void showEvent(QShowEvent *event) override
    {
        QSplitter::showEvent(event);
        schedulePending();
    }

    void resizeEvent(QResizeEvent *event) override
    {
        QSplitter::resizeEvent(event);
        schedulePending();
    }

private:
    void schedulePending()
    {
        if (pendingSizes_.isEmpty() || pendingApplied_ || !isVisible()
            || pendingSizes_.size() != count()) {
            return;
        }
        QTimer::singleShot(0, this, [this]() {
            if (pendingApplied_ || !isVisible() || pendingSizes_.size() != count()
                || width() <= 0 || height() <= 0) {
                return;
            }
            QList<int> sizes;
            for (int size : pendingSizes_)
                sizes.append(size);
            pendingApplied_ = true;
            setSizes(sizes);
        });
    }

    QVector<int> pendingSizes_;
    bool pendingApplied_ = false;
};

} // namespace

class PaneDropOverlay : public QWidget {
public:
    explicit PaneDropOverlay(QWidget *parent = nullptr)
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

    void beginDrag(const QPixmap &snapshot, const QPoint &localCursor)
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

    void setTargetRects(const QVector<QRect> &rects)
    {
        targetRects_ = rects;
        update();
    }

    void setGhostTarget(const QPoint &localCursor)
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

    void setActivePreview(const QRect &rect)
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

    void finishDrag(const QRect &landedRect, bool accepted)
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

    void reset()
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

protected:
    void paintEvent(QPaintEvent *) override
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
                const QString label = QStringLiteral("松开以放置");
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

private:
    void stopAnimations()
    {
        appearAnim_->stop();
        previewAnim_->stop();
        ghostMoveAnim_->stop();
        ghostAppearAnim_->stop();
        finishAnim_->stop();
    }

    void clearGhost()
    {
        ghostPixmap_ = QPixmap();
        ghostRect_ = QRectF();
        ghostOpacity_ = 0.0;
        ghostAppear_ = 1.0;
    }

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

TabPage::TabPage(Pane *firstPane, QWidget *parent)
    : QWidget(parent)
{
    setAutoFillBackground(false);
    layout_ = new QVBoxLayout(this);
    layout_->setContentsMargins(0, 0, 0, 0);
    layout_->setSpacing(0);
    initialize(firstPane);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            [this]() { update(); });
}

TabPage::TabPage(const SessionNodeState &layout, const QVector<Pane *> &orderedPanes,
                 QWidget *parent)
    : QWidget(parent)
{
    setAutoFillBackground(false);
    layout_ = new QVBoxLayout(this);
    layout_->setContentsMargins(0, 0, 0, 0);
    layout_->setSpacing(0);
    int index = 0;
    QWidget *root = buildTree(layout, orderedPanes, &index);
    QVector<Pane *> fallbackPanes;
    if (!root) {
        for (Pane *pane : orderedPanes) {
            if (pane && !fallbackPanes.contains(pane))
                fallbackPanes.append(pane);
        }
    } else {
        for (int i = qMax(0, index); i < orderedPanes.size(); ++i) {
            Pane *pane = orderedPanes.at(i);
            if (pane && !panes_.contains(pane) && !fallbackPanes.contains(pane))
                fallbackPanes.append(pane);
        }
    }
    QVector<QWidget *> roots;
    if (root)
        roots.append(root);
    for (Pane *pane : fallbackPanes) {
        attachPane(pane);
        roots.append(pane);
    }
    if (roots.size() == 1) {
        root = roots.first();
    } else if (roots.size() > 1) {
        auto *splitter = new PaneSplitter(Qt::Horizontal, this);
        configureSplitter(splitter);
        for (QWidget *widget : roots)
            splitter->addWidget(widget);
        root = splitter;
    } else {
        root = nullptr;
    }
    if (root) {
        rootWidget_ = root;
        rootWidget_->setParent(this);
        layout_->addWidget(rootWidget_);
        Pane *first = firstPaneOf(rootWidget_);
        if (first) {
            activePane_ = first;
            first->setActive(true);
        }
    }
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            [this]() { update(); });
}

TabPage::~TabPage() = default;

void TabPage::initialize(Pane *firstPane)
{
    if (!firstPane)
        return;
    rootWidget_ = firstPane;
    layout_->addWidget(firstPane);
    attachPane(firstPane);
    activePane_ = firstPane;
    firstPane->setActive(true);
}

void TabPage::attachPane(Pane *pane)
{
    if (!pane || panes_.contains(pane))
        return;
    panes_.append(pane);
    connect(pane, &Pane::activated, this, &TabPage::onPaneActivated);
    connect(pane, &Pane::closeRequested, this, &TabPage::closePane);
    connect(pane, &Pane::splitRequested, this, &TabPage::splitRequested);
    connect(pane, &Pane::reconnectRequested, this, &TabPage::reconnectRequested);
    connect(pane, &Pane::reconnectWithProxyRequested, this,
            &TabPage::reconnectWithProxyRequested);
    connect(pane, &Pane::reconnectWithoutProxyRequested, this,
            &TabPage::reconnectWithoutProxyRequested);
    connect(pane, &Pane::maximizeRequested, this, &TabPage::togglePaneMaximize);
    connect(pane, &Pane::paneDragStarted, this,
            [this](Pane *source, const QPoint &globalPos) {
                beginPaneDrag(source, globalPos);
            });
    connect(pane, &Pane::paneDragMoved, this,
            [this](Pane *, const QPoint &globalPos) { updatePaneDrag(globalPos); });
    connect(pane, &Pane::paneDragFinished, this,
            [this](Pane *, const QPoint &globalPos) { endPaneDrag(globalPos); });
    connect(pane, &Pane::titleChanged, this, [this](Pane *changed) {
        if (changed == activePane_ && customTitle_.isEmpty())
            emit titleChanged(this);
    });
    connect(pane, &Pane::stateChanged, this, [this](Pane *changed) {
        if (changed == activePane_)
            emit stateChanged(this);
    });
    connect(pane->view(), &TerminalView::bell, this,
            [this]() { emit bell(this); });
    updatePaneFrames();
}

void TabPage::updatePaneFrames()
{
    const bool split = panes_.size() > 1;
    for (Pane *pane : panes_) {
        pane->setFramed(split);
        pane->setDragHandleVisible(split && !maximizedPane_);
        pane->setMaximizeVisible(split);
        pane->setPaneMaximized(pane == maximizedPane_);
    }
}

void TabPage::togglePaneMaximize(Pane *pane)
{
    Pane *current = maximizedPane_;
    if (current) {
        if (!pane || pane == current) {
            restorePaneMaximize();
            return;
        }
        restorePaneMaximize();
    }
    if (!pane)
        pane = activePane_;
    if (!pane || !panes_.contains(pane) || panes_.size() < 2)
        return;
    maximizePane(pane);
}

void TabPage::collectMaximizeSplitters(QWidget *widget)
{
    if (!widget)
        return;
    if (auto *splitter = qobject_cast<QSplitter *>(widget)) {
        maximizeSplitters_.append(splitter);
        for (int i = 0; i < splitter->count(); ++i)
            collectMaximizeSplitters(splitter->widget(i));
    }
}

void TabPage::maximizePane(Pane *pane)
{
    if (!pane || !panes_.contains(pane) || panes_.size() < 2 || maximizedPane_)
        return;
    setActivePane(pane);

    maximizeSplitters_.clear();
    maximizeSizes_.clear();
    collectMaximizeSplitters(rootWidget_);
    for (QSplitter *splitter : maximizeSplitters_) {
        QVector<int> sizes;
        for (int size : splitter->sizes())
            sizes.append(size);
        maximizeSizes_.append(sizes);
    }

    for (Pane *other : panes_) {
        if (other != pane && other->view())
            other->view()->setLayoutFrozen(true);
    }
    maximizeHiddenBranches_.clear();
    QWidget *child = pane;
    QWidget *parent = child->parentWidget();
    while (parent && parent != this) {
        if (auto *splitter = qobject_cast<QSplitter *>(parent)) {
            for (int i = 0; i < splitter->count(); ++i) {
                QWidget *sibling = splitter->widget(i);
                if (sibling && sibling != child && !sibling->isHidden()) {
                    maximizeHiddenBranches_.append(sibling);
                    sibling->hide();
                }
            }
        }
        child = parent;
        parent = parent->parentWidget();
    }

    maximizedPane_ = pane;
    layout_->activate();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
    updatePaneFrames();
    if (pane->isVisible())
        pane->focusTerminal();
    emit stateChanged(this);
}

void TabPage::restorePaneMaximize()
{
    if (!maximizedPane_)
        return;
    for (QWidget *widget : maximizeHiddenBranches_) {
        if (widget)
            widget->show();
    }
    layout_->activate();
    for (int i = 0; i < maximizeSplitters_.size(); ++i) {
        QSplitter *splitter = maximizeSplitters_.at(i);
        if (!splitter)
            continue;
        QList<int> sizes;
        for (int size : maximizeSizes_.at(i))
            sizes.append(size);
        splitter->setSizes(sizes);
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);

    Pane *target = maximizedPane_;
    maximizedPane_ = nullptr;
    maximizeHiddenBranches_.clear();
    maximizeSplitters_.clear();
    maximizeSizes_.clear();
    for (Pane *pane : panes_) {
        if (pane && pane->view())
            pane->view()->setLayoutFrozen(false);
    }
    updatePaneFrames();
    if (target && target->isVisible())
        target->focusTerminal();
    emit stateChanged(this);
}

void TabPage::configureSplitter(QSplitter *splitter)
{
    if (!splitter)
        return;
    splitter->setHandleWidth(4);
    splitter->setChildrenCollapsible(false);
    splitter->setOpaqueResize(true);
}

QWidget *TabPage::buildTree(const SessionNodeState &node, const QVector<Pane *> &orderedPanes,
                            int *index)
{
    if (!node.isSplit) {
        if (!index || *index < 0 || *index >= orderedPanes.size())
            return nullptr;
        Pane *pane = orderedPanes.at((*index)++);
        attachPane(pane);
        return pane;
    }
    auto *splitter = new PaneSplitter(node.orientation, this);
    QVector<int> sizes;
    for (int i = 0; i < node.children.size(); ++i) {
        QWidget *child = buildTree(node.children.at(i), orderedPanes, index);
        if (!child)
            continue;
        splitter->addWidget(child);
        if (node.sizes.size() == node.children.size() && node.sizes.at(i) > 0)
            sizes.append(node.sizes.at(i));
    }
    if (splitter->count() == 0) {
        splitter->deleteLater();
        return nullptr;
    }
    if (splitter->count() == 1) {
        QWidget *only = splitter->widget(0);
        only->setParent(nullptr);
        splitter->deleteLater();
        return only;
    }
    if (sizes.size() == splitter->count())
        splitter->setInitialSizes(sizes);
    return splitter;
}

void TabPage::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.fillRect(rect(), theme().windowBg);
}

QString TabPage::tabTitle() const
{
    if (!customTitle_.isEmpty())
        return customTitle_;
    return activePane_ ? activePane_->tabTitle() : QStringLiteral("终端");
}

void TabPage::setCustomTitle(const QString &title)
{
    const QString normalized = title.simplified().left(80);
    if (normalized == customTitle_)
        return;
    customTitle_ = normalized;
    emit titleChanged(this);
}

TabInfo TabPage::tabInfo() const
{
    TabInfo info;
    if (!activePane_)
        return info;
    info.title = tabTitle();
    info.kind = activePane_->tabKind();
    info.status = activePane_->tabStatus();
    info.attention = attention_;
    return info;
}

void TabPage::insertPane(Pane *target, Pane *newPane, Qt::Orientation orientation)
{
    if (!target || !panes_.contains(target))
        return;
    if (maximizedPane_)
        restorePaneMaximize();
    // Do not truncate existing rows to the temporary size of a new splitter.
    target->view()->setLayoutFrozen(true);
    insertPaneRelative(target, newPane, orientation, true);
    layout_->activate();
    target->view()->setLayoutFrozen(false);
}

void TabPage::insertPaneRelative(Pane *target, Pane *newPane, Qt::Orientation orientation,
                                 bool after)
{
    if (!target || !newPane || target == newPane)
        return;
    if (!panes_.contains(target))
        return;

    QSplitter *parentSplitter = qobject_cast<QSplitter *>(target->parentWidget());
    const QSize targetSize = target->size();
    if (parentSplitter && parentSplitter->orientation() == orientation) {
        const int index = parentSplitter->indexOf(target);
        if (index >= 0) {
            const QList<int> oldSizes = parentSplitter->sizes();
            parentSplitter->insertWidget(index + (after ? 1 : 0), newPane);
            if (index < oldSizes.size()) {
                const int total = oldSizes.at(index);
                const int first = total - total / 2;
                QList<int> sizes = oldSizes;
                sizes[index] = first;
                sizes.insert(index + 1, total - first);
                parentSplitter->setSizes(sizes);
            }
            attachPane(newPane);
            newPane->show();
            setActivePane(newPane);
            if (isVisible())
                newPane->focusTerminal();
            return;
        }
    }

    auto *wrapper = new PaneSplitter(orientation, this);
    if (parentSplitter) {
        const int index = parentSplitter->indexOf(target);
        const QList<int> oldSizes = parentSplitter->sizes();
        if (after) {
            wrapper->addWidget(target);
            wrapper->addWidget(newPane);
        } else {
            wrapper->addWidget(newPane);
            wrapper->addWidget(target);
        }
        parentSplitter->insertWidget(index, wrapper);
        if (parentSplitter->count() == oldSizes.size())
            parentSplitter->setSizes(oldSizes);
    } else {
        layout_->removeWidget(target);
        if (after) {
            wrapper->addWidget(target);
            wrapper->addWidget(newPane);
        } else {
            wrapper->addWidget(newPane);
            wrapper->addWidget(target);
        }
        layout_->addWidget(wrapper);
        rootWidget_ = wrapper;
    }
    wrapper->show();
    target->show();
    newPane->show();

    int total = orientation == Qt::Horizontal ? targetSize.width() : targetSize.height();
    if (total <= 0)
        total = orientation == Qt::Horizontal ? qMax(1, width() - 16) : qMax(1, height() - 16);
    const int first = total / 2;
    wrapper->setSizes(QList<int>{first, total - first});

    attachPane(newPane);
    setActivePane(newPane);
    if (isVisible())
        newPane->focusTerminal();
}

void TabPage::detachPaneFromTree(Pane *pane)
{
    QSplitter *parent = qobject_cast<QSplitter *>(pane->parentWidget());
    if (!parent)
        return;

    // Keep the widget inside this tab during the move instead of making it a
    // temporary top-level window: the terminal grid must not be resized to the
    // pane's minimum size while it is detached.
    pane->hide();
    pane->setParent(this);
    if (parent->count() != 1)
        return;

    QWidget *remaining = parent->widget(0);
    if (!remaining)
        return;
    QWidget *grandWidget = parent->parentWidget();
    if (QSplitter *grand = qobject_cast<QSplitter *>(grandWidget)) {
        const int index = grand->indexOf(parent);
        const QList<int> sizes = grand->sizes();
        parent->hide();
        parent->setParent(nullptr);
        parent->deleteLater();
        grand->insertWidget(index, remaining);
        remaining->show();
        if (sizes.size() == grand->count())
            grand->setSizes(sizes);
    } else if (grandWidget == this) {
        parent->hide();
        layout_->removeWidget(parent);
        parent->setParent(nullptr);
        parent->deleteLater();
        remaining->setParent(this);
        layout_->addWidget(remaining);
        rootWidget_ = remaining;
        remaining->show();
    }
}

void TabPage::movePaneRelative(Pane *source, Pane *target, Qt::Orientation orientation,
                               bool after)
{
    if (!source || !target || source == target)
        return;
    if (!panes_.contains(source) || !panes_.contains(target))
        return;
    if (maximizedPane_)
        restorePaneMaximize();
    if (!qobject_cast<QSplitter *>(source->parentWidget()))
        return;

    // Moving a pane temporarily changes child geometries as splitters are
    // collapsed and rebuilt. Freeze terminal grids so a transient narrow
    // width cannot rewrite scrollback lines.
    QVector<TerminalView *> views;
    for (Pane *pane : panes_) {
        if (pane && pane->view()) {
            views.append(pane->view());
            pane->view()->setLayoutFrozen(true);
        }
    }

    detachPaneFromTree(source);
    insertPaneRelative(target, source, orientation, after);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);

    for (TerminalView *view : views)
        view->setLayoutFrozen(false);

    updatePaneFrames();
    emit stateChanged(this);
}

void TabPage::buildDropZones(Pane *source)
{
    dropZones_.clear();
    for (Pane *pane : panes_) {
        if (!pane || pane == source || !pane->isVisible())
            continue;
        const QRect rect(pane->mapTo(this, QPoint(0, 0)), pane->size());
        if (rect.width() < 2 || rect.height() < 2)
            continue;
        // Each edge claims two fifths of its axis, leaving the middle fifth as
        // a neutral area while making all four drop directions easy to reach.
        const int horizontalBand = qMax(1, rect.width() * 2 / 5);
        const int verticalBand = qMax(1, rect.height() * 2 / 5);
        dropZones_.append(DropZone{pane, Qt::Horizontal, false, rect,
                                   QRect(rect.left(), rect.top(), horizontalBand, rect.height())});
        dropZones_.append(DropZone{pane, Qt::Horizontal, true, rect,
                                   QRect(rect.left() + rect.width() - horizontalBand, rect.top(),
                                         horizontalBand, rect.height())});
        dropZones_.append(DropZone{pane, Qt::Vertical, false, rect,
                                   QRect(rect.left(), rect.top(), rect.width(), verticalBand)});
        dropZones_.append(DropZone{pane, Qt::Vertical, true, rect,
                                   QRect(rect.left(), rect.top() + rect.height() - verticalBand,
                                         rect.width(), verticalBand)});
    }
}

int TabPage::dropZoneIndexAt(const QPoint &globalPos) const
{
    const QPoint pos = mapFromGlobal(globalPos);
    int best = -1;
    int bestDistance = std::numeric_limits<int>::max();
    for (int i = 0; i < dropZones_.size(); ++i) {
        const DropZone &zone = dropZones_.at(i);
        if (!zone.zoneRect.contains(pos))
            continue;
        int distance;
        if (zone.orientation == Qt::Horizontal) {
            distance = zone.after ? zone.paneRect.right() - pos.x()
                                  : pos.x() - zone.paneRect.left();
        } else {
            distance = zone.after ? zone.paneRect.bottom() - pos.y()
                                  : pos.y() - zone.paneRect.top();
        }
        if (distance < bestDistance) {
            bestDistance = distance;
            best = i;
        }
    }
    return best;
}

void TabPage::beginPaneDrag(Pane *source, const QPoint &globalPos)
{
    if (dragSource_ || !source || !panes_.contains(source))
        return;
    dragSource_ = source;
    activeDropZone_ = -1;
    buildDropZones(source);

    QVector<QRect> targetRects;
    QVector<Pane *> seen;
    for (const DropZone &zone : dropZones_) {
        if (!zone.target || seen.contains(zone.target))
            continue;
        seen.append(zone.target);
        targetRects.append(zone.paneRect);
    }

    if (!dropOverlay_)
        dropOverlay_ = new PaneDropOverlay(this);
    dropOverlay_->setGeometry(rect());
    dropOverlay_->beginDrag(source->grab(), mapFromGlobal(globalPos));
    dropOverlay_->setTargetRects(targetRects);
    dropOverlay_->show();
    dropOverlay_->raise();
    updatePaneDrag(globalPos);
}

void TabPage::updatePaneDrag(const QPoint &globalPos)
{
    if (!dragSource_ || !dropOverlay_)
        return;
    dropOverlay_->setGhostTarget(mapFromGlobal(globalPos));
    const int index = dropZoneIndexAt(globalPos);
    if (index == activeDropZone_)
        return;
    activeDropZone_ = index;
    QRect preview;
    if (index >= 0) {
        const DropZone &zone = dropZones_.at(index);
        const QRect &rect = zone.paneRect;
        if (zone.orientation == Qt::Horizontal) {
            const int half = qMax(1, rect.width() / 2);
            preview = zone.after
                ? QRect(rect.right() - half + 1, rect.top(), half, rect.height())
                : QRect(rect.left(), rect.top(), half, rect.height());
        } else {
            const int half = qMax(1, rect.height() / 2);
            preview = zone.after
                ? QRect(rect.left(), rect.bottom() - half + 1, rect.width(), half)
                : QRect(rect.left(), rect.top(), rect.width(), half);
        }
    }
    dropOverlay_->setActivePreview(preview);
}

void TabPage::endPaneDrag(const QPoint &globalPos)
{
    if (!dragSource_) {
        if (dropOverlay_)
            dropOverlay_->reset();
        return;
    }
    updatePaneDrag(globalPos);
    const int active = activeDropZone_;
    Pane *source = dragSource_;
    DropZone zone;
    if (active >= 0)
        zone = dropZones_.at(active);

    dragSource_ = nullptr;
    activeDropZone_ = -1;
    dropZones_.clear();

    const bool accepted = active >= 0 && zone.target && zone.target != source;
    if (accepted)
        movePaneRelative(source, zone.target, zone.orientation, zone.after);
    if (dropOverlay_) {
        const QRect landed = accepted
            ? QRect(source->mapTo(this, QPoint(0, 0)), source->size())
            : QRect();
        dropOverlay_->finishDrag(landed, accepted);
    }
}

Pane *TabPage::nearestPane(Pane *target) const
{
    if (!target || panes_.size() <= 1)
        return nullptr;
    const QPoint center = target->mapTo(this, target->rect().center());
    Pane *best = nullptr;
    qreal bestDistance = std::numeric_limits<qreal>::max();
    for (Pane *pane : panes_) {
        if (pane == target)
            continue;
        const QPoint other = pane->mapTo(this, pane->rect().center());
        const QPointF delta = QPointF(other - center);
        const qreal distance = delta.x() * delta.x() + delta.y() * delta.y();
        if (distance < bestDistance) {
            bestDistance = distance;
            best = pane;
        }
    }
    return best;
}

void TabPage::closePane(Pane *pane)
{
    if (!pane || !panes_.contains(pane))
        return;
    QPointer<TabPage> self(this);
    QPointer<Pane> target(pane);
    if (closeConfirmationHandler_ && !closeConfirmationHandler_(target.data()))
        return;
    if (!self || !target || !self->panes_.contains(target.data()))
        return;
    if (maximizedPane_)
        restorePaneMaximize();
    if (panes_.size() == 1) {
        emit closeRequested(this);
        return;
    }
    // A drag can still hold this pane in its cached drop targets.
    if (dragSource_) {
        dragSource_ = nullptr;
        activeDropZone_ = -1;
        dropZones_.clear();
        if (dropOverlay_)
            dropOverlay_->reset();
    }
    Pane *closingPane = target.data();
    const bool wasActive = (closingPane == activePane_);
    Pane *next = wasActive ? nearestPane(closingPane) : activePane_;
    disconnect(closingPane, nullptr, this, nullptr);
    if (closingPane->view()) {
        closingPane->view()->disconnect(this);
        closingPane->shutdownSftpPanel();
    }
    panes_.removeOne(closingPane);
    updatePaneFrames();
    if (wasActive)
        activePane_ = nullptr;
    // Collapse the split synchronously. Otherwise alternate split/close
    // cycles accumulate one-child splitters and ever deeper layout passes.
    detachPaneFromTree(closingPane);
    if (closingPane->view())
        closingPane->view()->stopSession();
    closingPane->deleteLater();
    if (wasActive) {
        activePane_ = next;
        if (next) {
            next->setActive(true);
            if (isVisible())
                next->focusTerminal();
        }
        emit titleChanged(this);
    }
    emit stateChanged(this);
}

void TabPage::setActivePane(Pane *pane)
{
    if (!pane || !panes_.contains(pane))
        return;
    if (maximizedPane_ && pane != maximizedPane_)
        restorePaneMaximize();
    if (activePane_ == pane) {
        pane->setActive(true);
        return;
    }
    if (activePane_)
        activePane_->setActive(false);
    activePane_ = pane;
    pane->setActive(true);
    if (customTitle_.isEmpty())
        emit titleChanged(this);
    emit stateChanged(this);
}

void TabPage::onPaneActivated(Pane *pane)
{
    if (pane && panes_.contains(pane))
        setActivePane(pane);
}

void TabPage::focusActivePane()
{
    if (activePane_)
        activePane_->focusTerminal();
}

void TabPage::focusPaneInDirection(Qt::ArrowType direction)
{
    if (!activePane_ || panes_.size() < 2)
        return;
    const QPoint center = activePane_->mapTo(this, activePane_->rect().center());
    Pane *best = nullptr;
    qreal bestScore = std::numeric_limits<qreal>::max();
    for (Pane *pane : panes_) {
        if (pane == activePane_)
            continue;
        if (!pane->isVisible())
            continue;
        const QPoint other = pane->mapTo(this, pane->rect().center());
        const qreal dx = other.x() - center.x();
        const qreal dy = other.y() - center.y();
        qreal primary = 0;
        qreal secondary = 0;
        switch (direction) {
        case Qt::LeftArrow:
            if (dx >= 0)
                continue;
            primary = -dx;
            secondary = qAbs(dy);
            break;
        case Qt::RightArrow:
            if (dx <= 0)
                continue;
            primary = dx;
            secondary = qAbs(dy);
            break;
        case Qt::UpArrow:
            if (dy >= 0)
                continue;
            primary = -dy;
            secondary = qAbs(dx);
            break;
        case Qt::DownArrow:
            if (dy <= 0)
                continue;
            primary = dy;
            secondary = qAbs(dx);
            break;
        default:
            continue;
        }
        const qreal score = primary + secondary * 0.6;
        if (score < bestScore) {
            bestScore = score;
            best = pane;
        }
    }
    if (best) {
        setActivePane(best);
        best->focusTerminal();
    }
}

void TabPage::applySettings(const AppearanceSettings &appearance,
                            const TerminalSettings &terminal)
{
    for (Pane *pane : panes_)
        pane->applySettings(appearance, terminal);
}

Pane *TabPage::firstPaneOf(QWidget *widget)
{
    if (Pane *pane = qobject_cast<Pane *>(widget))
        return pane;
    if (QSplitter *splitter = qobject_cast<QSplitter *>(widget)) {
        for (int i = 0; i < splitter->count(); ++i) {
            if (Pane *pane = firstPaneOf(splitter->widget(i)))
                return pane;
        }
    }
    return nullptr;
}

bool TabPage::serializeWidget(QWidget *widget, SessionNodeState *out) const
{
    if (!widget || !out)
        return false;
    if (Pane *pane = qobject_cast<Pane *>(widget)) {
        if (!panes_.contains(pane))
            return false;
        SessionNodeState node;
        node.isSplit = false;
        node.request = pane->request();
        *out = node;
        return true;
    }
    if (QSplitter *splitter = qobject_cast<QSplitter *>(widget)) {
        QVector<SessionNodeState> children;
        QVector<int> sizes;
        QVector<int> preferred;
        bool hasPreferred = false;
        if (maximizedPane_) {
            const int index = maximizeSplitters_.indexOf(splitter);
            if (index >= 0 && index < maximizeSizes_.size()) {
                preferred = maximizeSizes_.at(index);
                hasPreferred = true;
            }
        }
        if (!hasPreferred) {
            if (auto *paneSplitter = dynamic_cast<PaneSplitter *>(splitter)) {
                preferred = paneSplitter->preferredSizes();
            } else {
                for (int size : splitter->sizes())
                    preferred.append(size);
            }
        }
        for (int i = 0; i < splitter->count(); ++i) {
            SessionNodeState child;
            if (!serializeWidget(splitter->widget(i), &child))
                continue;
            children.append(child);
            if (i < preferred.size() && preferred.at(i) > 0)
                sizes.append(preferred.at(i));
        }
        if (children.isEmpty())
            return false;
        if (children.size() == 1) {
            *out = children.first();
            return true;
        }
        SessionNodeState node;
        node.isSplit = true;
        node.orientation = splitter->orientation();
        node.children = children;
        if (sizes.size() == children.size())
            node.sizes = sizes;
        *out = node;
        return true;
    }
    return false;
}

SessionNodeState TabPage::layoutState() const
{
    SessionNodeState node;
    if (!serializeWidget(rootWidget_, &node)) {
        node = SessionNodeState();
        node.request = SessionRequest::local();
    }
    return node;
}

} // namespace zerminal
