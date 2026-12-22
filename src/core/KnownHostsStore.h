#pragma once

#include <QByteArray>
#include <QString>

namespace zerminal {

/// Atomic, flock-serialized known_hosts persistence helper.
namespace KnownHostsStore {

bool appendEntry(const QString &knownHostsPath, const QString &host, int port,
                 const QString &keyType, const QByteArray &keyBlob,
                 QString *error = nullptr);

} // namespace KnownHostsStore

} // namespace zerminal
