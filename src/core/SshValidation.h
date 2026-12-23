#pragma once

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

} // namespace zerminal
