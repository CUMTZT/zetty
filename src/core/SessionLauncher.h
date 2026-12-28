#pragma once

#include "core/Models.h"
#include "core/ProfileResolver.h"

#include <QFile>
#include <QString>

#include <memory>

namespace zerminal {

struct LaunchResult {
    bool ok = false;
    QString error;
    LaunchSpec spec;
};

/// Turns a SessionRequest + configuration into a concrete PTY command.
/// Local shells and SSH connections are handled here; no password is ever
/// stored or passed on a command line.
class SessionLauncher {
public:
    static LaunchResult create(const SessionRequest &request,
                               const IProfileResolver &resolver,
                               const QString &version,
                               const QString &proxyAuthFile = QString(),
                               const std::shared_ptr<QFile> &proxyAuthKeepAlive = {},
                               const QString &localWorkingDirectory = QString());
    static LaunchResult create(const SessionRequest &request,
                               const AppConfigData &config,
                               const QString &version);

    /// Builds a libssh2 connection plan for any saved SSH profile. Used by the
    /// built-in terminal backend and by the SFTP browser, which works for both
    /// OpenSSH and built-in profiles.
    static bool buildBuiltinPlan(const SshProfile &profile,
                                 const IProfileResolver &resolver,
                                 BuiltinSshPlan *plan, QString *error = nullptr);
    static bool buildBuiltinPlan(const SshProfile &profile, const AppConfigData &config,
                                 BuiltinSshPlan *plan, QString *error = nullptr);

    /// Resolves the local shell path. On failure returns an empty string and
    /// fills *error.
    static QString resolveShell(const IProfileResolver &resolver,
                                QString *error = nullptr);
    static QString resolveShell(const AppConfigData &config, QString *error = nullptr);

    static QString shellDisplayName(const QString &shellPath);
    static QString findSshProgram();
};

} // namespace zerminal

