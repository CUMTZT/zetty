#include "ui/IconPainter.h"

#include <QCoreApplication>
#include <QCache>
#include <QFontDatabase>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QTransform>

#include <cmath>

namespace zerminal {

namespace {

void drawRoundedRect(QPainter &p, qreal x, qreal y, qreal w, qreal h, qreal r)
{
    QPainterPath path;
    path.addRoundedRect(QRectF(x, y, w, h), r, r);
    p.drawPath(path);
}

QPainterPath gearOutline(qreal outerRadius, qreal rootRadius, int teeth = 6)
{
    const qreal step = 360.0 / teeth;
    const qreal tipHalf = 8.0;
    const qreal rootHalf = 13.0;
    const qreal cornerOffset = 2.6;
    const qreal flankDrop = 0.7;

    auto pt = [](qreal r, qreal ccwDeg) {
        const qreal rad = ccwDeg * M_PI / 180.0;
        return QPointF(12.0 + r * std::cos(rad), 12.0 - r * std::sin(rad));
    };

    const QRectF rootRect(12.0 - rootRadius, 12.0 - rootRadius,
                          rootRadius * 2.0, rootRadius * 2.0);
    const QRectF outerRect(12.0 - outerRadius, 12.0 - outerRadius,
                           outerRadius * 2.0, outerRadius * 2.0);

    QPainterPath path;
    for (int i = 0; i < teeth; ++i) {
        const qreal base = 90.0 + i * step;
        const qreal valleyStart = base - rootHalf - cornerOffset;
        const qreal rootCornerIn = base - rootHalf;
        const qreal flankIn = base - tipHalf - (rootHalf - tipHalf) * 0.35;
        const qreal tipCornerIn = base - tipHalf;
        const qreal tipArcStart = base - tipHalf + cornerOffset;
        const qreal tipArcEnd = base + tipHalf - cornerOffset;
        const qreal tipCornerOut = base + tipHalf;
        const qreal flankOut = base + tipHalf + (rootHalf - tipHalf) * 0.35;
        const qreal rootCornerOut = base + rootHalf;
        const qreal valleyEnd = base + rootHalf + cornerOffset;

        if (i == 0) {
            path.moveTo(pt(rootRadius, valleyStart));
        } else {
            const qreal prevValleyEnd = 90.0 + (i - 1) * step + rootHalf + cornerOffset;
            path.arcTo(rootRect, prevValleyEnd, valleyStart - prevValleyEnd);
        }
        path.quadTo(pt(rootRadius, rootCornerIn), pt(rootRadius + flankDrop, flankIn));
        path.lineTo(pt(outerRadius - flankDrop, tipCornerIn + 1.0));
        path.quadTo(pt(outerRadius, tipCornerIn), pt(outerRadius, tipArcStart));
        path.arcTo(outerRect, tipArcStart, tipArcEnd - tipArcStart);
        path.quadTo(pt(outerRadius, tipCornerOut), pt(outerRadius - flankDrop, tipCornerOut - 1.0));
        path.lineTo(pt(rootRadius + flankDrop, flankOut));
        path.quadTo(pt(rootRadius, rootCornerOut), pt(rootRadius, valleyEnd));
    }
    const qreal lastValleyEnd = 90.0 + (teeth - 1) * step + rootHalf + cornerOffset;
    const qreal wrapValleyStart = 90.0 + 360.0 - rootHalf - cornerOffset;
    path.arcTo(rootRect, lastValleyEnd, wrapValleyStart - lastValleyEnd);
    path.closeSubpath();
    return path;
}

QString tabbyBitmapPath(IconType type)
{
    switch (type) {
    case IconType::Minimize: return QStringLiteral(":/icons/tabby/window-minimize.png");
    case IconType::Maximize: return QStringLiteral(":/icons/tabby/window-maximize.png");
    case IconType::Restore: return QStringLiteral(":/icons/tabby/window-restore.png");
    case IconType::WindowClose: return QStringLiteral(":/icons/tabby/window-close.png");
    default: return QString();
    }
}

QCache<QString, QImage> &tintedBitmapCache()
{
    static QCache<QString, QImage> cache(128);
    return cache;
}

QImage tintedTabbyBitmap(const QString &path, const QColor &color)
{
    const QString key = path + QLatin1Char('|') + QString::number(color.rgba(), 16);
    QCache<QString, QImage> &cache = tintedBitmapCache();
    if (const QImage *found = cache.object(key))
        return *found;

    QImage image(path);
    if (image.isNull())
        return QImage();
    image = image.convertToFormat(QImage::Format_ARGB32);
    const int red = color.red();
    const int green = color.green();
    const int blue = color.blue();
    for (int y = 0; y < image.height(); ++y) {
        QRgb *line = reinterpret_cast<QRgb *>(image.scanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            const int alpha = qAlpha(line[x]);
            line[x] = qRgba(red, green, blue, alpha);
        }
    }
    cache.insert(key, new QImage(image), 1);
    return image;
}

bool paintTabbyBitmap(QPainter &painter, const QRectF &rect, IconType type,
                      const QColor &color)
{
    const QString path = tabbyBitmapPath(type);
    if (path.isEmpty())
        return false;
    const QImage image = tintedTabbyBitmap(path, color);
    if (image.isNull())
        return false;

    const bool windowControl = type == IconType::Minimize || type == IconType::Maximize
        || type == IconType::Restore || type == IconType::WindowClose;
    const qreal factor = windowControl ? 0.56 : 0.88;
    const QSizeF size(image.width(), image.height());
    const qreal scale = qMin(rect.width(), rect.height()) * factor
        / qMax(size.width(), size.height());
    QRectF target(0.0, 0.0, size.width() * scale, size.height() * scale);
    target.moveCenter(rect.center());

    painter.save();
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter.drawImage(target, image);
    painter.restore();
    return true;
}

QString lineAwesomeFamily()
{
    static const QString family = []() {
        const int id = QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/LineAwesome.ttf"));
        if (id < 0)
            return QString();
        const QStringList families = QFontDatabase::applicationFontFamilies(id);
        return families.isEmpty() ? QString() : families.first();
    }();
    return family;
}

bool paintLineAwesomeIcon(QPainter &painter, const QRectF &rect, IconType type,
                          const QColor &color)
{
    const ushort codepoint = type == IconType::File ? 0xf15b : 0xf0c1;
    const QString family = lineAwesomeFamily();
    if (family.isEmpty())
        return false;

    QFont font(family);
    font.setPixelSize(72);
    QPainterPath path;
    path.addText(QPointF(0, 0), font, QString(QChar(codepoint)));
    if (path.isEmpty())
        return false;

    const QRectF bounds = path.boundingRect();
    if (bounds.width() <= 0 || bounds.height() <= 0)
        return false;
    const qreal side = qMin(rect.width(), rect.height()) * 0.88;
    const qreal scale = side / qMax(bounds.width(), bounds.height());

    QTransform transform;
    transform.translate(rect.center().x(), rect.center().y());
    transform.scale(scale, scale);
    transform.translate(-bounds.center().x(), -bounds.center().y());

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    painter.drawPath(transform.map(path));
    painter.restore();
    return true;
}

} // namespace

static void paintVectorIcon(QPainter &painter, const QRectF &rect, IconType type,
                            const QColor &color, qreal strokeWidth)
{
    painter.save();
    painter.translate(rect.topLeft());
    const qreal scale = qMin(rect.width(), rect.height()) / 24.0;
    painter.scale(scale, scale);
    painter.setRenderHint(QPainter::Antialiasing, true);
    QPen pen(color);
    pen.setWidthF(strokeWidth);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);

    auto filledDot = [&](qreal x, qreal y, qreal r) {
        painter.save();
        painter.setPen(Qt::NoPen);
        painter.setBrush(color);
        painter.drawEllipse(QPointF(x, y), r, r);
        painter.restore();
    };

    switch (type) {
    case IconType::Terminal:
        drawRoundedRect(painter, 2.6, 3.6, 18.8, 16.8, 3.2);
        painter.drawPolyline(QPolygonF({QPointF(7.0, 9.2), QPointF(10.0, 12.0), QPointF(7.0, 14.8)}));
        painter.drawLine(QPointF(13.2, 15.0), QPointF(17.0, 15.0));
        break;
    case IconType::Server:
        drawRoundedRect(painter, 3.2, 4.0, 17.6, 6.4, 2.2);
        drawRoundedRect(painter, 3.2, 13.6, 17.6, 6.4, 2.2);
        filledDot(7.0, 7.2, 1.0);
        filledDot(7.0, 16.8, 1.0);
        painter.drawLine(QPointF(11.0, 7.2), QPointF(17.0, 7.2));
        painter.drawLine(QPointF(11.0, 16.8), QPointF(17.0, 16.8));
        break;
    case IconType::Shield: {
        QPainterPath shield;
        shield.moveTo(12.0, 2.8);
        shield.lineTo(20.0, 5.8);
        shield.lineTo(20.0, 11.4);
        shield.cubicTo(20.0, 16.1, 16.8, 19.7, 12.0, 21.3);
        shield.cubicTo(7.2, 19.7, 4.0, 16.1, 4.0, 11.4);
        shield.lineTo(4.0, 5.8);
        shield.closeSubpath();
        painter.drawPath(shield);
        painter.drawPolyline(QPolygonF({QPointF(8.7, 11.8), QPointF(11.0, 14.1), QPointF(15.4, 9.6)}));
        break;
    }
    case IconType::Plus:
        painter.drawLine(QPointF(12.0, 5.0), QPointF(12.0, 19.0));
        painter.drawLine(QPointF(5.0, 12.0), QPointF(19.0, 12.0));
        break;
    case IconType::Close:
        painter.drawLine(QPointF(6.5, 6.5), QPointF(17.5, 17.5));
        painter.drawLine(QPointF(17.5, 6.5), QPointF(6.5, 17.5));
        break;
    case IconType::Settings:
        painter.drawPath(gearOutline(9.8, 7.0, 6));
        painter.drawEllipse(QPointF(12.0, 12.0), 2.9, 2.9);
        break;
    case IconType::Connections:
        drawRoundedRect(painter, 3.0, 4.4, 18.0, 15.2, 3.0);
        painter.drawLine(QPointF(9.0, 5.0), QPointF(9.0, 19.0));
        break;
    case IconType::Search:
        painter.drawEllipse(QPointF(10.6, 10.6), 6.0, 6.0);
        painter.drawLine(QPointF(15.1, 15.1), QPointF(20.0, 20.0));
        break;
    case IconType::More:
        filledDot(6.0, 12.0, 1.35);
        filledDot(12.0, 12.0, 1.35);
        filledDot(18.0, 12.0, 1.35);
        break;
    case IconType::SplitRight:
        drawRoundedRect(painter, 3.0, 4.4, 18.0, 15.2, 3.0);
        painter.drawLine(QPointF(12.0, 5.0), QPointF(12.0, 19.0));
        break;
    case IconType::SplitDown:
        drawRoundedRect(painter, 3.0, 4.4, 18.0, 15.2, 3.0);
        painter.drawLine(QPointF(3.6, 12.0), QPointF(20.4, 12.0));
        break;
    case IconType::Minimize:
        painter.drawLine(QPointF(6.0, 12.5), QPointF(18.0, 12.5));
        break;
    case IconType::Maximize:
        drawRoundedRect(painter, 6.0, 6.0, 12.0, 12.0, 1.8);
        break;
    case IconType::Restore:
        drawRoundedRect(painter, 4.8, 8.2, 10.4, 10.2, 1.8);
        painter.drawPolyline(QPolygonF({QPointF(9.0, 8.0), QPointF(9.0, 5.7), QPointF(19.2, 5.7),
                                        QPointF(19.2, 15.8), QPointF(16.0, 15.8)}));
        break;
    case IconType::WindowClose:
        painter.drawLine(QPointF(5.5, 5.5), QPointF(18.5, 18.5));
        painter.drawLine(QPointF(18.5, 5.5), QPointF(5.5, 18.5));
        break;
    case IconType::Refresh:
    case IconType::Reconnect: {
        painter.drawArc(QRectF(4, 4, 16, 16), 35 * 16, 290 * 16);
        painter.drawPolyline(QPolygonF({QPointF(19, 3), QPointF(19, 8), QPointF(14, 8)}));
        break;
    }
    case IconType::History: {
        painter.drawArc(QRectF(4, 4, 16, 16), 35 * 16, 290 * 16);
        painter.drawPolyline(QPolygonF({QPointF(19, 3), QPointF(19, 8), QPointF(14, 8)}));
        painter.drawLine(QPointF(12.0, 7.8), QPointF(12.0, 12.4));
        painter.drawLine(QPointF(12.0, 12.4), QPointF(15.2, 14.3));
        break;
    }
    case IconType::Upload:
    case IconType::Download: {
        const bool upload = type == IconType::Upload;
        const qreal tip = upload ? 3 : 15;
        const qreal base = upload ? 8 : 10;
        painter.drawPolyline(QPolygonF({QPointF(7, base), QPointF(12, tip), QPointF(17, base)}));
        painter.drawLine(QPointF(12, 3), QPointF(12, 15));
        painter.drawPolyline(QPolygonF({QPointF(4, 15), QPointF(4, 20),
                                        QPointF(20, 20), QPointF(20, 15)}));
        break;
    }
    case IconType::Filter:
        painter.drawLine(QPointF(3, 6), QPointF(21, 6));
        painter.drawLine(QPointF(6, 12), QPointF(18, 12));
        painter.drawLine(QPointF(10, 18), QPointF(14, 18));
        break;
    case IconType::ZoomIn:
    case IconType::ZoomOut:
        painter.drawEllipse(QPointF(10.4, 10.4), 5.6, 5.6);
        painter.drawLine(QPointF(14.6, 14.6), QPointF(20.0, 20.0));
        painter.drawLine(QPointF(7.8, 10.4), QPointF(13.0, 10.4));
        if (type == IconType::ZoomIn)
            painter.drawLine(QPointF(10.4, 7.8), QPointF(10.4, 13.0));
        break;
    case IconType::Folder:
    case IconType::FolderOpen: {
        QPainterPath folder;
        folder.moveTo(3, 7);
        folder.quadTo(3, 5, 5, 5);
        folder.lineTo(10, 5);
        folder.lineTo(12.5, 7.5);
        folder.lineTo(19, 7.5);
        folder.quadTo(21, 7.5, 21, 9.5);
        folder.lineTo(21, 17);
        folder.quadTo(21, 19, 19, 19);
        folder.lineTo(5, 19);
        folder.quadTo(3, 19, 3, 17);
        folder.closeSubpath();
        QColor fill = color;
        fill.setAlpha(28);
        painter.setBrush(fill);
        painter.drawPath(folder);
        break;
    }
    case IconType::Bookmark: {
        QPainterPath bookmark;
        bookmark.moveTo(6.5, 3.5);
        bookmark.lineTo(17.5, 3.5);
        bookmark.lineTo(17.5, 20.5);
        bookmark.lineTo(12.0, 16.4);
        bookmark.lineTo(6.5, 20.5);
        bookmark.closeSubpath();
        painter.drawPath(bookmark);
        break;
    }
    case IconType::UploadFolder: {
        QPainterPath folder;
        folder.moveTo(3, 8);
        folder.quadTo(3, 6, 5, 6);
        folder.lineTo(10, 6);
        folder.lineTo(12.5, 8.5);
        folder.lineTo(19, 8.5);
        folder.quadTo(21, 8.5, 21, 10.5);
        folder.lineTo(21, 18);
        folder.quadTo(21, 20, 19, 20);
        folder.lineTo(5, 20);
        folder.quadTo(3, 20, 3, 18);
        folder.closeSubpath();
        QColor fill = color;
        fill.setAlpha(24);
        painter.setBrush(fill);
        painter.drawPath(folder);
        painter.setBrush(Qt::NoBrush);
        painter.drawLine(QPointF(12, 17.4), QPointF(12, 11.4));
        painter.drawPolyline(QPolygonF({QPointF(9, 14.4), QPointF(12, 11.4),
                                        QPointF(15, 14.4)}));
        break;
    }
    case IconType::Copy:
        drawRoundedRect(painter, 8.6, 8.2, 11.0, 11.6, 2.2);
        painter.drawPolyline(QPolygonF({QPointF(15.4, 8.0), QPointF(15.4, 6.0), QPointF(6.0, 6.0),
                                        QPointF(6.0, 15.4), QPointF(8.4, 15.4)}));
        break;
    case IconType::Paste:
        drawRoundedRect(painter, 5.2, 5.0, 13.6, 15.6, 2.6);
        drawRoundedRect(painter, 8.6, 3.2, 6.8, 4.0, 1.5);
        painter.drawLine(QPointF(8.6, 11.0), QPointF(15.0, 11.0));
        painter.drawLine(QPointF(8.6, 14.6), QPointF(13.4, 14.6));
        break;
    case IconType::Trash:
        painter.drawLine(QPointF(4.8, 7.0), QPointF(19.2, 7.0));
        painter.drawPolyline(QPolygonF({QPointF(9.0, 7.0), QPointF(9.0, 4.8), QPointF(15.0, 4.8),
                                        QPointF(15.0, 7.0)}));
        painter.drawPolyline(QPolygonF({QPointF(6.6, 7.2), QPointF(7.7, 20.0), QPointF(16.3, 20.0),
                                        QPointF(17.4, 7.2)}));
        painter.drawLine(QPointF(10.2, 10.8), QPointF(10.5, 16.4));
        painter.drawLine(QPointF(13.8, 10.8), QPointF(13.5, 16.4));
        break;
    case IconType::Edit: {
        QPainterPath pencil;
        pencil.moveTo(4.8, 19.2);
        pencil.lineTo(5.8, 14.6);
        pencil.lineTo(16.3, 4.1);
        pencil.lineTo(19.4, 7.2);
        pencil.lineTo(8.9, 17.7);
        pencil.closeSubpath();
        painter.drawPath(pencil);
        painter.drawLine(QPointF(14.9, 5.5), QPointF(18.0, 8.6));
        break;
    }
    case IconType::Lock:
        drawRoundedRect(painter, 5.0, 10.0, 14.0, 10.0, 2.5);
        painter.drawArc(QRectF(8.0, 4.0, 8.0, 10.0), 0, 180 * 16);
        painter.drawLine(QPointF(8.0, 9.2), QPointF(8.0, 10.0));
        painter.drawLine(QPointF(16.0, 9.2), QPointF(16.0, 10.0));
        filledDot(12.0, 14.8, 1.25);
        painter.drawLine(QPointF(12.0, 15.6), QPointF(12.0, 17.3));
        break;
    case IconType::Unlock:
        drawRoundedRect(painter, 5.0, 10.0, 14.0, 10.0, 2.5);
        painter.drawArc(QRectF(8.0, 4.0, 8.0, 10.0), 0, 180 * 16);
        painter.drawLine(QPointF(8.0, 9.2), QPointF(8.0, 10.0));
        filledDot(12.0, 14.8, 1.25);
        painter.drawLine(QPointF(12.0, 15.6), QPointF(12.0, 17.3));
        break;
    case IconType::Key:
        painter.drawEllipse(QPointF(8.0, 15.0), 3.8, 3.8);
        painter.drawLine(QPointF(10.8, 12.2), QPointF(19.6, 3.4));
        painter.drawLine(QPointF(16.2, 6.8), QPointF(18.8, 9.4));
        painter.drawLine(QPointF(13.6, 9.4), QPointF(15.7, 11.5));
        break;
    case IconType::Vault:
        drawRoundedRect(painter, 3.4, 4.4, 17.2, 15.2, 3.0);
        painter.drawEllipse(QPointF(11.0, 12.0), 3.3, 3.3);
        filledDot(11.0, 12.0, 0.95);
        painter.drawLine(QPointF(16.4, 9.0), QPointF(16.4, 15.0));
        painter.drawLine(QPointF(14.8, 10.2), QPointF(18.0, 10.2));
        painter.drawLine(QPointF(14.8, 13.8), QPointF(18.0, 13.8));
        break;
    case IconType::Palette: {
        QPainterPath palette;
        palette.moveTo(12.0, 3.2);
        palette.cubicTo(6.2, 3.2, 2.8, 7.4, 2.8, 12.0);
        palette.cubicTo(2.8, 17.0, 6.8, 20.8, 11.6, 20.8);
        palette.cubicTo(13.6, 20.8, 14.6, 19.6, 14.6, 18.2);
        palette.cubicTo(14.6, 16.8, 13.4, 16.4, 13.4, 15.2);
        palette.cubicTo(13.4, 13.9, 14.5, 13.2, 15.6, 13.2);
        palette.lineTo(17.4, 13.2);
        palette.cubicTo(19.4, 13.2, 21.0, 11.6, 21.0, 9.6);
        palette.cubicTo(21.0, 5.9, 17.0, 3.2, 12.0, 3.2);
        palette.closeSubpath();
        painter.drawPath(palette);
        filledDot(7.6, 9.2, 1.15);
        filledDot(11.0, 6.9, 1.15);
        filledDot(15.2, 8.4, 1.15);
        filledDot(7.4, 13.6, 1.15);
        break;
    }
    case IconType::Keyboard:
        drawRoundedRect(painter, 2.6, 6.2, 18.8, 12.2, 2.4);
        for (int row = 0; row < 2; ++row) {
            for (int col = 0; col < 5; ++col) {
                const qreal x = 6.0 + col * 2.9 + row * 0.8;
                const qreal y = 9.6 + row * 2.6;
                painter.drawPoint(QPointF(x, y));
            }
        }
        painter.drawLine(QPointF(8.0, 15.6), QPointF(16.0, 15.6));
        break;
    case IconType::Info:
        painter.drawEllipse(QPointF(12.0, 12.0), 8.6, 8.6);
        filledDot(12.0, 8.2, 1.15);
        painter.drawLine(QPointF(12.0, 11.2), QPointF(12.0, 16.6));
        break;
    case IconType::Check:
        painter.drawPolyline(QPolygonF({QPointF(5.0, 12.6), QPointF(9.6, 17.2), QPointF(19.0, 7.2)}));
        break;
    case IconType::ChevronUp:
        painter.drawPolyline(QPolygonF({QPointF(6.0, 14.8), QPointF(12.0, 8.8), QPointF(18.0, 14.8)}));
        break;
    case IconType::ChevronDown:
        painter.drawPolyline(QPolygonF({QPointF(6.0, 9.2), QPointF(12.0, 15.2), QPointF(18.0, 9.2)}));
        break;
    case IconType::ChevronLeft:
        painter.drawPolyline(QPolygonF({QPointF(14.8, 6.0), QPointF(8.8, 12.0), QPointF(14.8, 18.0)}));
        break;
    case IconType::ChevronRight:
        painter.drawPolyline(QPolygonF({QPointF(9.2, 6.0), QPointF(15.2, 12.0), QPointF(9.2, 18.0)}));
        break;
    default:
        break;
    }
    painter.restore();
}

void paintIcon(QPainter &painter, const QRectF &rect, IconType type, const QColor &color,
               qreal strokeWidth)
{
    if (paintTabbyBitmap(painter, rect, type, color))
        return;
    if ((type == IconType::File || type == IconType::Link)
        && paintLineAwesomeIcon(painter, rect, type, color))
        return;
    paintVectorIcon(painter, rect, type, color, strokeWidth);
}

QCache<quint64, QIcon> &iconCacheStorage()
{
    static QCache<quint64, QIcon> cache(256);
    return cache;
}

bool &iconCachePostRoutineRegistered()
{
    static bool registered = false;
    return registered;
}

void clearMakeIconCache()
{
    iconCacheStorage().clear();
    tintedBitmapCache().clear();
    iconCachePostRoutineRegistered() = false;
}

QCache<quint64, QIcon> &makeIconCache()
{
    if (!iconCachePostRoutineRegistered() && QCoreApplication::instance()
        && !QCoreApplication::closingDown()) {
        qAddPostRoutine(clearMakeIconCache);
        iconCachePostRoutineRegistered() = true;
    }
    return iconCacheStorage();
}

QIcon makeIcon(IconType type, const QColor &color, int pixelSize)
{
    QCache<quint64, QIcon> &cache = makeIconCache();
    const quint64 key =
        (static_cast<quint64>(color.rgba()) << 32)
        | (static_cast<quint64>(static_cast<unsigned>(type)) << 16)
        | static_cast<quint64>(static_cast<unsigned>(pixelSize) & 0xffffu);
    if (const QIcon *found = cache.object(key))
        return *found;

    const int scale = 2;
    QPixmap pixmap(pixelSize * scale, pixelSize * scale);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, true);
    paintIcon(painter, QRectF(0, 0, pixmap.width(), pixmap.height()), type, color, 1.7);
    painter.end();
    pixmap.setDevicePixelRatio(scale);
    QIcon icon(pixmap);
    if (!QCoreApplication::closingDown())
        cache.insert(key, new QIcon(icon), 1);
    return icon;
}

} // namespace zerminal
