#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

namespace zerminal {

/// One concrete Host alias discovered in the user's OpenSSH configuration.
struct SshConfigAliasInfo {
    QString alias;
    QString sourceFile;
};

struct SshConfigImportResult {
    bool ok = false;
    QString error;
    QVector<SshConfigAliasInfo> aliases;
    QStringList files;
    QStringList warnings;
};

/// Discovers concrete Host aliases in the user's OpenSSH config, following
/// Include directives (relative paths use ~/.ssh like OpenSSH).  Pattern entries such as
/// Host *, Host *.example.com, and negated names are not importable aliases
/// and are skipped.
SshConfigImportResult discoverSshConfigAliases(const QString &configPath = QString());

} // namespace zerminal
