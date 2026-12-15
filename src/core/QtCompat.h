#pragma once

#include <QFontDatabase>
#include <QMouseEvent>
#include <QStringList>
#include <QtGlobal>

// Qt 6 moved the split-behavior enum from QString to Qt. Qt 5.12 does not
// know about Qt::SkipEmptyParts, so keep both builds source compatible.
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#  define ZERMINAL_SKIP_EMPTY_PARTS Qt::SkipEmptyParts
#else
#  define ZERMINAL_SKIP_EMPTY_PARTS QString::SkipEmptyParts
#endif

namespace zerminal {

// QFontDatabase's family enumeration became static in Qt 6.  Keep the public
// API of Qt 5.12 (where it is an instance method) working without pinning the
// application to a particular Qt 5 release.
inline QStringList availableFontFamilies()
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return QFontDatabase::families();
#else
    QFontDatabase database;
    return database.families();
#endif
}

inline bool isFixedPitchFont(const QString &family)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return QFontDatabase::isFixedPitch(family);
#else
    QFontDatabase database;
    return database.isFixedPitch(family);
#endif
}

inline QPoint mouseGlobalPosition(const QMouseEvent *event)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return event->globalPosition().toPoint();
#else
    return event->globalPos();
#endif
}

inline QPointF mouseLocalPosition(const QMouseEvent *event)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return event->position();
#else
    return event->localPos();
#endif
}

} // namespace zerminal
