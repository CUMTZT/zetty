#pragma once

#include "core/SftpPathUtils.h"

#include <QIcon>
#include <QString>
#include <QStringList>
#include <Qt>

namespace zerminal {

namespace sftp_panel {

enum Role {
    IsDirectoryRole = Qt::UserRole,
    IsSymlinkRole,
    IsRegularFileRole,
    IsParentRole,
    IsNewEntryRole,
    EntrySizeRole,
    EntryMtimeRole,
    EntryModeRole,
    RemotePathRole,
};

constexpr int kSftpDisplayPageSize = 500;
constexpr int kSftpSelectAllMaterializeLimit = 5000;
constexpr int kSftpFilterDebounceMs = 120;

inline qint64 clampRemoteSize(quint64 value)
{
    return clampRemoteSizeToQint64(value);
}

QString formatSize(quint64 size);
QString formatDate(quint32 mtime);
QString modeString(quint32 mode);
QIcon iconForEntry(bool isDirectory, bool isSymlink);
QString limitedNameList(const QStringList &names, int limit = 6);
bool directoryIsCaseInsensitive(const QString &directory);

} // namespace sftp_panel

} // namespace zerminal
