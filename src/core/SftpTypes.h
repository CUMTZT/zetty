#pragma once

#include <QMetaType>
#include <QString>
#include <QVector>
#include <QtGlobal>

namespace zerminal {

/// One directory entry returned by the built-in SFTP session.
struct SftpEntry {
    QString name;
    quint64 size = 0;
    quint32 permissions = 0;
    quint32 mtime = 0;
    bool isDirectory = false;
    bool isSymlink = false;
    bool isRegularFile = false;
};

using SftpEntryList = QVector<SftpEntry>;

} // namespace zerminal

Q_DECLARE_METATYPE(zerminal::SftpEntry)
Q_DECLARE_METATYPE(zerminal::SftpEntryList)
