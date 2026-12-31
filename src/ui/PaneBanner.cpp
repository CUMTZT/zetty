#include "ui/PaneBanner.h"

#include "ui/Theme.h"

#include <QFontMetricsF>
#include <QHBoxLayout>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QVariant>
#include <QCoreApplication>

namespace zetty {

PaneBanner::PaneBanner(QWidget *parent)
    : QWidget(parent)
{
    setFixedHeight(40);
    setAttribute(Qt::WA_StyledBackground, false);
    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(14, 6, 10, 6);
    layout->setSpacing(6);
    layout->addStretch(1);
    reconnect_ = new QPushButton(QCoreApplication::translate("zetty", "重新连接"), this);
    reconnect_->setProperty("role", QStringLiteral("primarySmall"));
    reconnect_->setFixedHeight(26);
    reconnect_->setFocusPolicy(Qt::NoFocus);
    reconnect_->setCursor(Qt::PointingHandCursor);
    layout->addWidget(reconnect_);
    close_ = new QPushButton(QCoreApplication::translate("zetty", "关闭"), this);
    close_->setProperty("role", QStringLiteral("small"));
    close_->setFixedHeight(26);
    close_->setFocusPolicy(Qt::NoFocus);
    close_->setCursor(Qt::PointingHandCursor);
    layout->addWidget(close_);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            [this]() { update(); });
}

void PaneBanner::setMessage(const QString &message)
{
    message_ = message;
    setToolTip(message);
    update();
}

void PaneBanner::paintEvent(QPaintEvent *)
{
    const Theme &t = theme();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    QPainterPath path;
    path.addRoundedRect(r, 10.0, 10.0);
    painter.fillPath(path, t.panelBg);
    painter.setPen(QPen(t.borderStrong, 1.0));
    painter.drawPath(path);

    const qreal right = reconnect_ && reconnect_->x() > 20
        ? reconnect_->x() - 10.0
        : width() - 10.0;
    const qreal width = qMax<qreal>(0.0, right - 14.0);
    if (width <= 0.0)
        return;
    const QFont font = uiFont(12, QFont::Medium);
    painter.setFont(font);
    painter.setPen(t.textPrimary);
    const QFontMetricsF metrics(font);
    painter.drawText(QRectF(14.0, 0, width, height()), Qt::AlignVCenter | Qt::AlignLeft,
                     metrics.elidedText(message_, Qt::ElideRight, width));
}

} // namespace zetty
