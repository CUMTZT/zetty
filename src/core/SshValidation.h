#pragma once

#include "core/Models.h"

#include <QString>

namespace zerminal {

/// True when the token contains whitespace, ASCII control characters or DEL.
bool sshTextHasControlOrSpace(const QString &value);

/// Validates a non-empty SSH host or target host token.
bool isValidSshHost(const QString &host);

/// Validates an optional SSH username (empty means use the default).
bool isValidSshUser(const QString &user);

/// Validates a path passed to ssh/sftp command generation.
bool isValidSshPath(const QString &path);

/// Validates an optional bind/listen address used by port forwarding.
bool isValidSshBindAddress(const QString &address);

bool isValidSshPort(int port);

/// Strips outer brackets from an IPv6 literal proxy host and trims whitespace.
QString normalizeProxyHost(const QString &host);

/// Validates a SOCKS5 / HTTP proxy host (domain, IPv4, IPv6, or bracketed IPv6).
bool isValidProxyHost(const QString &host);

/// Validates a proxy username for the given proxy protocol.
bool isValidProxyUsername(const QString &username, ProxyType type);

/// Returns a user-facing validation error for an enabled proxy config, or an
/// empty string when the config is valid.  Shared by the profile editor and
/// the temporary per-pane proxy dialog.
QString proxyConfigValidationError(const ProxyConfig &proxy);

} // namespace zerminal
