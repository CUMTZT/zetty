#pragma once

#include "core/Models.h"

#include <QString>

namespace zerminal {

struct SshQuickConnectResult {
    bool ok = false;
    QString error;
    SshProfile profile;
};

/// Parses `ssh [options] [user@]host`, a bare destination, or an
/// `ssh://[user@]host[:port]` URI into an ephemeral OpenSSH profile.  Options
/// that affect an interactive session are preserved in extraArgs; options
/// that do not open a terminal (such as -N, -W, -f, -G, -V) are rejected.
/// Tokens after the destination are joined into remoteCommand and passed to
/// OpenSSH as the remote command string.
SshQuickConnectResult parseSshQuickConnect(const QString &input);

} // namespace zerminal
