#pragma once

#include <QString>
#include <QtGlobal>

namespace zerminal {

/// Formats an SFTP byte count using binary units and compact precision.
QString sftpFormatSize(quint64 size);
/// Formats an SFTP modification timestamp; zero means unknown.
QString sftpFormatDate(quint32 mtime);
/// Formats Unix permission bits, including setuid/setgid/sticky flags.
QString sftpModeString(quint32 mode);

} // namespace zerminal
