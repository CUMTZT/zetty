#include "core/I18n.h"

#include <QCoreApplication>
#include <QLibraryInfo>
#include <QPointer>
#include <QTranslator>

namespace zetty {
namespace I18n {

namespace {

QPointer<QTranslator> g_appTranslator;
QPointer<QTranslator> g_qtTranslator;
QString g_activeLanguage = QStringLiteral("zh_CN");

void removeTranslator(QCoreApplication &app, QPointer<QTranslator> &translator)
{
    if (!translator)
        return;
    app.removeTranslator(translator);
    delete translator.data();
    translator.clear();
}

bool loadQtBaseTranslator(QTranslator *translator, const QString &lang)
{
    QStringList searchPaths;
    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        searchPaths.append(appDir + QStringLiteral("/translations"));
#ifdef Q_OS_MACOS
        searchPaths.append(appDir + QStringLiteral("/../Resources/translations"));
#endif
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    searchPaths.append(QLibraryInfo::path(QLibraryInfo::TranslationsPath));
#else
    searchPaths.append(QLibraryInfo::location(QLibraryInfo::TranslationsPath));
#endif
    const QString shortCode = lang.left(2);
    for (const QString &path : searchPaths) {
        if (path.isEmpty())
            continue;
        if (translator->load(QStringLiteral("qtbase_%1").arg(lang), path)
            || translator->load(QStringLiteral("qt_%1").arg(lang), path)
            || translator->load(QStringLiteral("qtbase_%1").arg(shortCode), path)
            || translator->load(QStringLiteral("qt_%1").arg(shortCode), path)) {
            return true;
        }
    }
    return false;
}

} // namespace

QString normalizeLanguage(const QString &value)
{
    QString normalized = value.trimmed().toLower();
    normalized.replace(QLatin1Char('-'), QLatin1Char('_'));
    if (normalized.isEmpty() || normalized == QLatin1String("system")
        || normalized == QLatin1String("auto")) {
        return QStringLiteral("system");
    }
    if (normalized == QLatin1String("zh_tw")
        || normalized == QLatin1String("zh_hk")
        || normalized == QLatin1String("zh_mo")
        || normalized == QLatin1String("zh_hant")
        || normalized.startsWith(QLatin1String("zh_hant_"))) {
        return QStringLiteral("zh_TW");
    }
    if (normalized == QLatin1String("zh")
        || normalized == QLatin1String("zh_cn")
        || normalized == QLatin1String("zh_sg")
        || normalized == QLatin1String("zh_hans")
        || normalized.startsWith(QLatin1String("zh_hans_"))) {
        return QStringLiteral("zh_CN");
    }
    if (normalized == QLatin1String("en")
        || normalized.startsWith(QLatin1String("en_"))) {
        return QStringLiteral("en_US");
    }
    return QStringLiteral("system");
}

QString resolveLanguage(const QString &configured, const QLocale &locale)
{
    const QString normalized = normalizeLanguage(configured);
    if (normalized != QLatin1String("system"))
        return normalized;

    if (locale.language() == QLocale::Chinese) {
        const QString name = locale.name().toLower();
        const bool isTraditional = locale.script() == QLocale::TraditionalChineseScript
            || name.startsWith(QLatin1String("zh_tw"))
            || name.startsWith(QLatin1String("zh_hk"))
            || name.startsWith(QLatin1String("zh_mo"))
            || name.startsWith(QLatin1String("zh_hant"));
        return isTraditional ? QStringLiteral("zh_TW") : QStringLiteral("zh_CN");
    }
    return QStringLiteral("en_US");
}

QString installTranslators(QCoreApplication &app, const QString &configured)
{
    const QString resolved = resolveLanguage(configured);
    removeTranslator(app, g_appTranslator);
    removeTranslator(app, g_qtTranslator);

    // Install Qt's own catalog for standard dialogs/buttons.
    auto *qtTranslator = new QTranslator(&app);
    if (loadQtBaseTranslator(qtTranslator, resolved)) {
        app.installTranslator(qtTranslator);
        g_qtTranslator = qtTranslator;
    } else {
        delete qtTranslator;
    }

    // Source strings are already Simplified Chinese (zh_CN), so no app .qm
    // is needed for zh_CN.
    if (resolved != QLatin1String("zh_CN")) {
        auto *appTranslator = new QTranslator(&app);
        if (appTranslator->load(QStringLiteral(":/i18n/zetty_%1.qm").arg(resolved))) {
            app.installTranslator(appTranslator);
            g_appTranslator = appTranslator;
        } else {
            delete appTranslator;
        }
    }

    g_activeLanguage = resolved;
    return resolved;
}

QString activeLanguage()
{
    return g_activeLanguage;
}

} // namespace I18n
} // namespace zetty
