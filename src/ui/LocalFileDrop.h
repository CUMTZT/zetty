#pragma once

#include <QFileInfo>
#include <QMimeData>
#include <QStringList>
#include <QUrl>

namespace zerminal {

/// Returns local regular files from a drag payload.  Mixed payloads, remote
/// URLs and directories are rejected so a drop never silently skips an item.
inline QStringList localFilesFromDrop(const QMimeData *mimeData)
{
    if (!mimeData || !mimeData->hasUrls())
        return {};
    const QList<QUrl> urls = mimeData->urls();
    if (urls.isEmpty())
        return {};
    QStringList files;
    files.reserve(urls.size());
    for (const QUrl &url : urls) {
        if (!url.isLocalFile())
            return {};
        const QFileInfo info(url.toLocalFile());
        if (!info.isFile())
            return {};
        files.append(info.absoluteFilePath());
    }
    return files;
}

} // namespace zerminal
