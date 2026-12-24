#pragma once

#include "core/SftpEntryModel.h"
#include "core/SftpPathUtils.h"

#include <QIcon>
#include <QString>
#include <QStringList>
#include <Qt>

namespace zerminal {

namespace sftp_panel {

using sftp_entry_model::DisplayNameRole;
using sftp_entry_model::EntryModeRole;
using sftp_entry_model::EntryMtimeRole;
using sftp_entry_model::EntrySizeRole;
using sftp_entry_model::IsDirectoryRole;
using sftp_entry_model::IsNewEntryRole;
using sftp_entry_model::IsParentRole;
using sftp_entry_model::IsRegularFileRole;
using sftp_entry_model::IsSymlinkRole;
using sftp_entry_model::RemotePathRole;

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
