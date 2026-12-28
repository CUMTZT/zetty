#include "ui/IconButton.h"

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QEnterEvent>
#endif

#include "ui/Theme.h"

#include <QEvent>
#include <QPainter>
#include <QPainterPath>

#include <cmath>

namespace zerminal {

namespace {

qreal linearChannel(int value)
{
    const qreal channel = qBound(0, value, 255) / 255.0;
    return channel <= 0.04045
        ? channel / 12.92
        : std::pow((channel + 0.055) / 1.055, 2.4);
}

qreal relativeLuminance(const QColor &color)
{
    return 0.2126 * linearChannel(color.red())
        + 0.7152 * linearChannel(color.green())
        + 0.0722 * linearChannel(color.blue());
}

qreal contrastRatio(const QColor &a, const QColor &b)
{
    const qreal first = relativeLuminance(a) + 0.05;
    const qreal second = relativeLuminance(b) + 0.05;
    return first > second ? first / second : second / first;
}

QColor readableForeground(const QColor &background, const QColor &preferredLight,
                          const QColor &preferredDark)
{
    return contrastRatio(background, preferredLight)
            >= contrastRatio(background, preferredDark)
        ? preferredLight
        : preferredDark;
}

} // namespace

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
    // Keep the reset scoped to the button.  A declaration-only widget
    // stylesheet is inherited by the tooltip label (Qt creates the tooltip
    // as a child of the hovered widget) and would bypass the application
    // QToolTip style, producing the native black tooltip box.
    setStyleSheet(QStringLiteral("QAbstractButton { background: transparent; border: none; }"));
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
    const bool checked = isChecked() || active_;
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
            // Pick whichever of white/accentText has the better contrast on
            // this theme's danger fill (some themes use bright coral fills).
            iconColor = readableForeground(t.danger, QColor(Qt::white), t.accentText);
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
        const qreal radius = qMin<qreal>(6.0, r.height() / 2.0);
        painter.drawRoundedRect(r, radius, radius);
    }

    const qreal side = qMin<qreal>(20, qMin(width(), height()) - 10);
    const QRectF square((width() - side) / 2.0, (height() - side) / 2.0, side, side);
    paintIcon(painter, square, icon_, iconColor, 1.75);
}

} // namespace zerminal
