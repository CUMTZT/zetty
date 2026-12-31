#pragma once

#include <QLocale>
#include <QString>

class QCoreApplication;

namespace zetty {

namespace I18n {

/// Normalizes a configured language code to one of:
/// "system", "zh_CN", "zh_TW", "en_US".
QString normalizeLanguage(const QString &value);

/// Resolves a configured language code ("system" uses `locale`) to a concrete
/// UI language code: "zh_CN", "zh_TW", or "en_US".
QString resolveLanguage(const QString &configured,
                        const QLocale &locale = QLocale::system());

/// Installs Zetty and Qt base translators for `configured`.
/// Calling again replaces any previously installed translators.
/// Returns the resolved concrete language code.
QString installTranslators(QCoreApplication &app, const QString &configured);

/// Returns the currently active resolved language code ("zh_CN", "zh_TW", "en_US").
QString activeLanguage();

} // namespace I18n

} // namespace zetty
