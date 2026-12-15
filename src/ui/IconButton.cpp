#include "ui/IconButton.h"

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QEnterEvent>
#endif

#include "ui/Theme.h"

#include <QEvent>
#include <QPainter>
#include <QPainterPath>

namespace zerminal {

IconButton::IconButton(IconType icon, Variant variant, const QSize &buttonSize, QWidget *parent)
    : QAbstractButton(parent)
    , icon_(icon)
    , variant_(variant)
    , size_(buttonSize)
{
    setFixedSize(buttonSize);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::NoFocus);
    setAttribute(Qt::WA_Hover, true);
    setStyleSheet(QStringLiteral("background: transparent; border: none;"));
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            [this]() { update(); });
}

void IconButton::setIconType(IconType icon)
{
    if (icon_ == icon)
        return;
    icon_ = icon;
    update();
}

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
void IconButton::enterEvent(QEnterEvent *event)
#else
void IconButton::enterEvent(QEvent *event)
#endif
{
    hovered_ = true;
    update();
    QAbstractButton::enterEvent(event);
}

void IconButton::leaveEvent(QEvent *event)
{
    hovered_ = false;
    update();
    QAbstractButton::leaveEvent(event);
}

void IconButton::paintEvent(QPaintEvent *)
{
    const Theme &t = theme();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    QColor iconColor = t.textSecondary;
    QColor bg = Qt::transparent;
    const bool checked = isChecked();
    const bool enabled = isEnabled();
    const bool down = isDown();

    switch (variant_) {
    case Variant::TitleBar:
        if (checked) {
            bg = t.activeBg;
            iconColor = t.accent;
        } else if (down) {
            bg = t.activeBg;
            iconColor = t.textPrimary;
        } else if (hovered_) {
            bg = t.hoverBg;
            iconColor = t.textPrimary;
        }
        break;
    case Variant::Close:
        if (hovered_ || down) {
            bg = t.danger;
            iconColor = t.accentText;
        } else {
            iconColor = t.textSecondary;
        }
        break;
    case Variant::Danger:
        iconColor = enabled ? t.danger : t.textMuted;
        if (hovered_)
            bg = QColor(t.danger.red(), t.danger.green(), t.danger.blue(), 32);
        if (down)
            bg = QColor(t.danger.red(), t.danger.green(), t.danger.blue(), 58);
        break;
    case Variant::Normal:
    default:
        if (checked) {
            bg = QColor(t.accent.red(), t.accent.green(), t.accent.blue(), 36);
            iconColor = t.accent;
        } else if (down) {
            bg = t.activeBg;
            iconColor = t.textPrimary;
        } else if (hovered_) {
            bg = t.hoverBg;
            iconColor = t.textPrimary;
        }
        if (!enabled)
            iconColor = t.textMuted;
        break;
    }
    if (hasColorOverride_ && enabled)
        iconColor = colorOverride_;

    if (bg.alpha() > 0) {
        const QRectF r = QRectF(rect()).adjusted(1, 1, -1, -1);
        painter.setPen(Qt::NoPen);
        painter.setBrush(bg);
        const qreal radius = qMin<qreal>(9.0, r.height() / 2.0);
        painter.drawRoundedRect(r, radius, radius);
    }

    const int edge = 6;
    const QRectF iconRect(edge, (height() - qMin(width(), height()) + edge * 2) / 2.0 + 0,
                          width() - edge * 2, qMin(width(), height()) - edge * 2);
    const qreal side = qMin(iconRect.width(), iconRect.height());
    const QRectF square(iconRect.center().x() - side / 2.0,
                        iconRect.center().y() - side / 2.0, side, side);
    paintIcon(painter, square, icon_, iconColor, 1.75);
}

} // namespace zerminal
