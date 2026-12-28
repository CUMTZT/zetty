#include "ui/HostTreeDrawer.h"

#include "ui/HostTreeSidebar.h"

#include <QResizeEvent>

namespace zerminal {

namespace {
constexpr int kHostTreeMinimumWidth = 200;
}

HostTreeDrawer::HostTreeDrawer(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("hostTreeDrawer"));
    setContentsMargins(0, 0, 0, 0);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    setMinimumWidth(0);
}

void HostTreeDrawer::setPanel(HostTreeSidebar *panel)
{
    panel_ = panel;
    if (panel_) {
        panel_->setParent(this);
        panel_->setMinimumWidth(0);
        layoutPanel();
    }
}

void HostTreeDrawer::setAnimating(bool animating, int targetWidth)
{
    animating_ = animating;
    targetWidth_ = qMax(0, targetWidth);
    setMinimumWidth(animating_ || targetWidth_ <= 0
                        ? 0
                        : qMin(kHostTreeMinimumWidth, targetWidth_));
    updateGeometry();
    layoutPanel();
}

void HostTreeDrawer::updateTargetWidth(int targetWidth)
{
    targetWidth_ = qMax(0, targetWidth);
    if (animating_)
        layoutPanel();
}

QSize HostTreeDrawer::sizeHint() const
{
    if (animating_)
        return QSize(targetWidth_, panel_ ? panel_->sizeHint().height() : 0);
    if (panel_ && targetWidth_ <= 0)
        return panel_->sizeHint();
    return QSize(targetWidth_ > 0 ? targetWidth_ : 280,
                 panel_ ? panel_->sizeHint().height() : 0);
}

QSize HostTreeDrawer::minimumSizeHint() const
{
    if (animating_)
        return QSize(0, 0);
    return QSize(targetWidth_ > 0 ? qMin(kHostTreeMinimumWidth, targetWidth_) : 0,
                 panel_ ? panel_->minimumSizeHint().height() : 0);
}

void HostTreeDrawer::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    layoutPanel();
}

void HostTreeDrawer::layoutPanel()
{
    if (!panel_)
        return;
    // While animating, keep the panel at its full target width and clip it
    // from the right as the drawer shrinks or grows.
    const int panelWidth = animating_ ? qMax(targetWidth_, width()) : width();
    panel_->setGeometry(0, 0, qMax(0, panelWidth), qMax(0, height()));
}

} // namespace zerminal
