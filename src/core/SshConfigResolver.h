#pragma once

#include <QString>
#include <QStringList>

namespace zerminal {

/// Effective OpenSSH configuration for a host/alias as reported by
/// `ssh -G`.  This is a read-only preview: profiles keep the original alias so
/// system ssh continues to resolve the full configuration when connecting.
struct SshResolvedConfig {
    bool ok = false;
    QString error;
    QString host;
    QString hostName;
    QString user;
    int port = 22;
    QStringList identityFiles;
    QString proxyJump;
    QString proxyCommand;
    QString controlPath;
    QString hostKeyAlias;
    QString userKnownHostsFiles;
    QStringList interactiveAuthMethods;
};

SshResolvedConfig resolveSshConfigHost(const QString &host,
                                       const QString &sshProgram = QString(),
                                       const QString &user = QString(), int port = 22);

} // namespace zerminal
