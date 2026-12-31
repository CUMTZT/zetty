#include "ui/SettingsWidgets.h"

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QEnterEvent>
#endif

#include "ui/IconPainter.h"

#include <QFontMetrics>
#include <QFontMetricsF>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QVariant>

#include <cmath>
#include <QCoreApplication>

namespace zetty {

namespace settings_ui {

QLabel *hintLabel(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setProperty("role", "hint");
    label->setWordWrap(true);
    return label;
}

QLabel *sectionLabel(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setProperty("role", "section");
    return label;
}

QLabel *chipLabel(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setTextFormat(Qt::PlainText);
    label->setToolTip(text);
    label->setText(
        QFontMetrics(uiFont(11, QFont::DemiBold)).elidedText(text, Qt::ElideMiddle, 128));
    label->setProperty("role", "chip");
    label->setAlignment(Qt::AlignCenter);
    label->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    return label;
}

QString authDisplayName(SshAuthMethod authMethod)
{
    switch (authMethod) {
    case SshAuthMethod::Password:
        return QCoreApplication::translate("zetty", "密码认证");
    case SshAuthMethod::KeyboardInteractive:
        return QCoreApplication::translate("zetty", "键盘交互 / OTP");
    case SshAuthMethod::PublicKey:
        return QCoreApplication::translate("zetty", "公钥认证");
    case SshAuthMethod::Agent:
        return QStringLiteral("SSH Agent");
    case SshAuthMethod::Auto:
    default:
        return QCoreApplication::translate("zetty", "自动认证");
    }
}

} // namespace settings_ui

ThemeCard::ThemeCard(const Theme &previewTheme, QWidget *parent)
    : QAbstractButton(parent)
    , previewTheme_(previewTheme)
{
    setCheckable(true);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::StrongFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setFixedHeight(92);
    setAccessibleName(previewTheme.name);
    setToolTip(previewTheme.description);
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this,
            [this]() { update(); });
}

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
void ThemeCard::enterEvent(QEnterEvent *event)
#else
void ThemeCard::enterEvent(QEvent *event)
#endif
{
    hovered_ = true;
    update();
    QAbstractButton::enterEvent(event);
}

void ThemeCard::leaveEvent(QEvent *event)
{
    hovered_ = false;
    update();
    QAbstractButton::leaveEvent(event);
}

void ThemeCard::paintEvent(QPaintEvent *)
{
    const Theme &ui = theme();
    const Theme &p = previewTheme_;
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const QRectF swatch(1, 1, width() - 2, 62);
    const QColor outline = isChecked() || hasFocus() ? ui.accent
        : (hovered_ ? ui.textSecondary : ui.borderStrong);
    const bool isSystem = ThemeManager::isSystemThemeId(p.id);
    if (isSystem) {
        const Theme &darkTheme = ThemeManager::instance().byId(QStringLiteral("tabby-dark"));
        const Theme &lightTheme = ThemeManager::instance().byId(QStringLiteral("daylight"));
        QPainterPath clipPath;
        clipPath.addRoundedRect(swatch, 8, 8);
        painter.save();
        painter.setClipPath(clipPath);
        painter.fillRect(swatch, darkTheme.terminalBg);
        QPainterPath lightHalf;
        lightHalf.moveTo(swatch.right() - swatch.width() * 0.32, swatch.top());
        lightHalf.lineTo(swatch.right(), swatch.top());
        lightHalf.lineTo(swatch.right(), swatch.bottom());
        lightHalf.lineTo(swatch.left() + swatch.width() * 0.32, swatch.bottom());
        lightHalf.closeSubpath();
        painter.fillPath(lightHalf, lightTheme.terminalBg);
        painter.setPen(QPen(ui.borderStrong, 1.0));
        painter.drawLine(QPointF(swatch.right() - swatch.width() * 0.32, swatch.top()),
                         QPointF(swatch.left() + swatch.width() * 0.32, swatch.bottom()));
        painter.restore();
        painter.setPen(QPen(outline, isChecked() ? 2.0 : 1.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(swatch, 8, 8);

        QFont mono(QStringLiteral("JetBrains Mono"));
        mono.setPixelSize(14);
        mono.setWeight(QFont::DemiBold);
        painter.setFont(mono);
        painter.setPen(darkTheme.terminalFg);
        painter.drawText(QPointF(12, 25), QStringLiteral(">_"));
        if (isChecked())
            paintIcon(painter, QRectF(width() - 27, 9, 18, 18), IconType::Check, lightTheme.accent, 2.6);

        painter.setPen(Qt::NoPen);
        const qreal step = qMin<qreal>((width() - 34) / 4.0, 15);
        for (int i = 0; i < 5; ++i) {
            const Theme &dotTheme = i < 3 ? darkTheme : lightTheme;
            painter.setBrush(dotTheme.terminalPalette[i + 1]);
            painter.drawEllipse(QPointF(17 + step * i, 45), 4.7, 4.7);
        }
    } else {
        painter.setPen(QPen(outline, isChecked() ? 2.0 : 1.0));
        painter.setBrush(p.terminalBg);
        painter.drawRoundedRect(swatch, 8, 8);

        QFont mono(QStringLiteral("JetBrains Mono"));
        mono.setPixelSize(14);
        mono.setWeight(QFont::DemiBold);
        painter.setFont(mono);
        painter.setPen(p.terminalFg);
        painter.drawText(QPointF(12, 25), QStringLiteral(">_"));
        if (isChecked())
            paintIcon(painter, QRectF(width() - 27, 9, 18, 18), IconType::Check, p.accent, 2.6);

        painter.setPen(Qt::NoPen);
        const qreal step = qMin<qreal>((width() - 34) / 4.0, 15);
        for (int i = 0; i < 5; ++i) {
            painter.setBrush(p.terminalPalette[i + 1]);
            painter.drawEllipse(QPointF(17 + step * i, 45), 4.7, 4.7);
        }
    }
    const QFont font = uiFont(12, isChecked() ? QFont::DemiBold : QFont::Normal);
    painter.setFont(font);
    painter.setPen(isChecked() ? ui.accent : ui.textSecondary);
    painter.drawText(QRect(0, 66, width(), 24), Qt::AlignCenter,
                     QFontMetrics(font).elidedText(p.name, Qt::ElideRight, width()));
}

FontPreviewWidget::FontPreviewWidget(QWidget *parent)
    : QWidget(parent)
{
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    blink_.setInterval(530);
    connect(&blink_, &QTimer::timeout, this, [this]() {
        cursorVisible_ = !cursorVisible_;
        update();
    });
}

void FontPreviewWidget::setAppearance(const AppearanceSettings &appearance)
{
    appearance_ = appearance;
    cursorVisible_ = true;
    if (appearance.cursorBlink)
        blink_.start();
    else
        blink_.stop();
    QFont font(appearance_.fontFamily);
    font.setPixelSize(qBound(8, appearance_.fontSize, 48));
    const QFontMetricsF fm(font);
    const qreal lineHeight = qMax<qreal>(
        fm.height(), std::ceil(fm.height() * qBound(1.0, appearance_.lineHeight, 2.0)));
    const int wanted = static_cast<int>(lineHeight * 3.0 + 28.0);
    setFixedHeight(qMax(118, wanted));
    update();
}

void FontPreviewWidget::paintEvent(QPaintEvent *)
{
    const Theme &t = ThemeManager::instance().byId(appearance_.themeId);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    QPainterPath path;
    path.addRoundedRect(r, 9.0, 9.0);
    painter.save();
    painter.setClipPath(path);
    painter.fillRect(r, t.terminalBg);

    QFont font(appearance_.fontFamily);
    font.setPixelSize(qBound(8, appearance_.fontSize, 48));
    const QFontMetricsF fm(font);
    const qreal lineHeight = qMax<qreal>(
        fm.height(), std::ceil(fm.height() * qBound(1.0, appearance_.lineHeight, 2.0)));
    const qreal left = 18.0;
    const qreal baseline = (height() - 3 * lineHeight) / 2 + fm.ascent()
        + (lineHeight - fm.height()) / 2.0;
    auto drawSegments = [&](qreal y, const QVector<QPair<QString, QColor>> &segments,
                            const QFont &useFont, int limit) {
        painter.setFont(useFont);
        const QFontMetricsF curMetrics(useFont);
        qreal x = left;
        for (const auto &segment : segments) {
            if (limit > 0 && x > limit)
                break;
            painter.setPen(segment.second);
            painter.drawText(QPointF(x, y), segment.first);
            x += curMetrics.horizontalAdvance(segment.first);
        }
    };

    const qreal rightLimit = width() - 10.0;
    const QColor fg = t.terminalFg;
    QFont bold = font;
    bold.setBold(true);

    drawSegments(baseline, {
        {QStringLiteral("dev@Zetty"), t.terminalPalette[2]},
        {QStringLiteral(" ~/workspace "), t.terminalPalette[4]},
        {QStringLiteral("main"), t.terminalPalette[5]},
    }, bold, static_cast<int>(rightLimit));
    drawSegments(baseline + lineHeight, {
        {QStringLiteral("$ "), t.terminalPalette[2]},
        {QStringLiteral("echo "), fg},
        {QCoreApplication::translate("zetty", "\"你好，世界\""), t.terminalPalette[3]},
    }, font, static_cast<int>(rightLimit));
    drawSegments(baseline + lineHeight * 2.0, {
        {QCoreApplication::translate("zetty", "你好，世界"), fg},
    }, font, static_cast<int>(rightLimit));
    if (cursorVisible_) {
        const qreal x = left + fm.horizontalAdvance(QCoreApplication::translate("zetty", "你好，世界 "));
        const qreal y = baseline + lineHeight * 2 - fm.ascent();
        const qreal w = fm.horizontalAdvance(QLatin1Char('M'));
        const qreal h = fm.height();
        QRectF cursor(x, y, w, h);
        if (appearance_.cursorStyle == CursorStyle::Bar)
            cursor.setWidth(2);
        if (appearance_.cursorStyle == CursorStyle::Underline)
            cursor.setTop(y + h - 2);
        painter.fillRect(cursor, t.terminalCursor);
    }
    painter.restore();
    painter.setPen(QPen(t.border, 1.0));
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(path);
}

} // namespace zetty
