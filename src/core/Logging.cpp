#include "core/Logging.h"

namespace zerminal {

Q_LOGGING_CATEGORY(lcConfig, "zerminal.config", QtInfoMsg)
Q_LOGGING_CATEGORY(lcSession, "zerminal.session", QtInfoMsg)
Q_LOGGING_CATEGORY(lcSsh, "zerminal.ssh", QtInfoMsg)
Q_LOGGING_CATEGORY(lcSftp, "zerminal.sftp", QtInfoMsg)
Q_LOGGING_CATEGORY(lcTunnel, "zerminal.tunnel", QtInfoMsg)
Q_LOGGING_CATEGORY(lcUi, "zerminal.ui", QtInfoMsg)

bool configureLogLevel(const QString &level)
{
    const QString normalized = level.trimmed().toLower();
    if (normalized == QLatin1String("debug")) {
        QLoggingCategory::setFilterRules(
            QStringLiteral("zerminal.*.debug=true"));
        return true;
    }
    if (normalized == QLatin1String("info")) {
        QLoggingCategory::setFilterRules(
            QStringLiteral("zerminal.*.debug=false"));
        return true;
    }
    if (normalized == QLatin1String("warning")
        || normalized == QLatin1String("warn")) {
        QLoggingCategory::setFilterRules(
            QStringLiteral("zerminal.*.debug=false\nzerminal.*.info=false"));
        return true;
    }
    if (normalized == QLatin1String("error")) {
        QLoggingCategory::setFilterRules(
            QStringLiteral("zerminal.*.debug=false\n"
                           "zerminal.*.info=false\n"
                           "zerminal.*.warning=false"));
        return true;
    }
    return false;
}

} // namespace zerminal
