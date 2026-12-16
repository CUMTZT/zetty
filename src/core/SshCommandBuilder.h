#pragma once

#include "core/Models.h"

#include <QString>
#include <QStringList>
#include <QVector>

namespace zerminal {

struct SshBuildOptions {
    /// When true, generated jump-host configs start with dedicated Host blocks
    /// and then include the system/user OpenSSH config so unrelated options
    /// (known_hosts policy, agent settings, Host aliases, ...) keep working.
    bool inheritOpenSshConfig = true;
    QString systemConfigPath = QStringLiteral("/etc/ssh/ssh_config");
    QString userConfigPath; // e.g. ~/.ssh/config; empty disables the include
    /// sftp uses -P for the port instead of ssh's -p.
    bool sftp = false;
    /// When non-empty, enables OpenSSH connection sharing through this path.
    QString controlPath;
    /// When true, connect through an existing shared connection instead of
    /// creating one (used by the SFTP browser).
    bool reuseControlMaster = false;
    QString knownHostsPath;
};

struct SshBuildResult {
    bool ok = false;
    QString error;
    QString program;

    /// Arguments without the leading "-F <config-file>" pair. When
    /// usesConfigFile is true the caller materializes configText into a private
    /// file and prepends those two arguments before starting ssh.
    QStringList args;
    bool usesConfigFile = false;
    QString configText;
    QString target;
    bool hasJumpHosts = false;
};

/// Builds the OpenSSH invocation for an SSH profile.
///
/// Without jump hosts this is a regular `ssh` command which fully respects the
/// user's ~/.ssh/config. With jump hosts a private ssh_config is generated:
/// every hop gets its own Host block (host, port, user, identity file) and the
/// jumps are chained through OpenSSH's ProxyJump (-J). This supports arbitrary
/// ordered jump chains including per-hop keys without ever storing passwords.
class SshCommandBuilder {
public:
    static SshBuildResult build(const SshProfile &profile,
                                const QVector<JumpHost> &jumpHosts,
                                const SshSettings &sshSettings,
                                const QString &sshProgram = QStringLiteral("ssh"),
                                const SshBuildOptions &options = SshBuildOptions());

    /// Splits an extra-arguments string using POSIX-like single/double quote
    /// and backslash rules. Returns an empty list and sets *ok=false on error.
    static QStringList splitArguments(const QString &text, bool *ok = nullptr,
                                      QString *error = nullptr);

    /// Control socket path used by OpenSSH connection sharing so the SFTP
    /// browser can reuse the terminal's authenticated session (and modern SSH
    /// algorithms). Callers should pass a fresh token per terminal session so
    /// independent windows/panes never contend for the same socket. When the
    /// token is empty, a per-process token is used. Returns empty if the
    /// socket directory cannot be created.
    static QString sharedControlPath(const SshProfile &profile,
                                     const QVector<JumpHost> &jumpHosts,
                                     const QString &sessionToken = QString());
};

} // namespace zerminal
