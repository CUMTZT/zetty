#pragma once

#include "core/Models.h"

namespace zerminal::Wsl {

QStringList distributions();
bool prepareLaunch(LaunchSpec &spec, const QString &linuxDirectory, QString *error);
/// Expands a prompt path (`~` or `~/...`) using the shell prompt user.
/// Non-tilde paths are returned unchanged.
QString resolvePromptPath(const QString &user, const QString &path);
QString explorerPath(const QString &distribution, const QString &linuxDirectory);

} // namespace zerminal::Wsl
