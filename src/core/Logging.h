#pragma once

#include <QLoggingCategory>
#include <QString>

namespace zetty {

Q_DECLARE_LOGGING_CATEGORY(lcConfig)
Q_DECLARE_LOGGING_CATEGORY(lcSession)
Q_DECLARE_LOGGING_CATEGORY(lcSsh)
Q_DECLARE_LOGGING_CATEGORY(lcSftp)
Q_DECLARE_LOGGING_CATEGORY(lcTunnel)
Q_DECLARE_LOGGING_CATEGORY(lcUi)

/// Applies a minimum severity for zetty.* categories.  Accepts debug, info,
/// warning/warn and error.  Returns false for an unknown level.
bool configureLogLevel(const QString &level);

} // namespace zetty
