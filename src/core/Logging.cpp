#include "core/Logging.h"

namespace zetty {

Q_LOGGING_CATEGORY(lcConfig, "zetty.config", QtInfoMsg)
Q_LOGGING_CATEGORY(lcSession, "zetty.session", QtInfoMsg)
Q_LOGGING_CATEGORY(lcSsh, "zetty.ssh", QtInfoMsg)
Q_LOGGING_CATEGORY(lcSftp, "zetty.sftp", QtInfoMsg)
Q_LOGGING_CATEGORY(lcTunnel, "zetty.tunnel", QtInfoMsg)
Q_LOGGING_CATEGORY(lcUi, "zetty.ui", QtInfoMsg)

bool configureLogLevel(const QString &level)
{
    const QString normalized = level.trimmed().toLower();
    if (normalized == QLatin1String("debug")) {
        QLoggingCategory::setFilterRules(
            QStringLiteral("zetty.*.debug=true"));
        return true;
    }
    if (normalized == QLatin1String("info")) {
        QLoggingCategory::setFilterRules(
            QStringLiteral("zetty.*.debug=false"));
        return true;
    }
    if (normalized == QLatin1String("warning")
        || normalized == QLatin1String("warn")) {
        QLoggingCategory::setFilterRules(
            QStringLiteral("zetty.*.debug=false\nzetty.*.info=false"));
        return true;
    }
    if (normalized == QLatin1String("error")) {
        QLoggingCategory::setFilterRules(
            QStringLiteral("zetty.*.debug=false\n"
                           "zetty.*.info=false\n"
                           "zetty.*.warning=false"));
        return true;
    }
    return false;
}

} // namespace zetty
