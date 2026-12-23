#pragma once

#include <QFile>
#include <QString>

#include <memory>

namespace zerminal {

/// Creates an owner-only temporary OpenSSH config file that removes itself
/// when the returned shared file is released, and resolves the test known_hosts
/// override used by OpenSSH-based backends.
namespace TempConfigFile {

std::shared_ptr<QFile> materialize(const QString &pattern, const QString &kind,
                                   const QString &text, QString *error = nullptr);

QString knownHostsOverride();
QString knownHostsPath(const QString &fallback);

} // namespace TempConfigFile

} // namespace zerminal
