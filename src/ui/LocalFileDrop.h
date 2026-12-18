#pragma once

#include <QDropEvent>
#include <QFileInfo>
#include <QMimeData>
#include <QStringList>
#include <QUrl>

namespace zerminal {

/// Returns the absolute path for a local upload source.  Directory URLs from
/// file managers commonly end with a slash; strip it after QFileInfo has
/// established the type so the directory name remains available.
inline QString localUploadPath(const QFileInfo &info)
{
    QString path = info.absoluteFilePath();
    if (info.isDir()) {
        while (path.size() > 1 && path.endsWith(QLatin1Char('/')))
            path.chop(1);
    }
    return path;
}

/// Returns local files and directories from a drag payload.  Mixed payloads,
/// remote URLs and unsupported entries are rejected so a drop never silently
/// skips an item.  Symbolic-link sources follow QFileInfo's target type.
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
        if (!info.isFile() && !info.isDir()) {
            return {};
        }
        files.append(localUploadPath(info));
    }
    return files;
}

/// Uploads are asynchronous, so normally only a copy request is acknowledged.
/// Legacy Peony versions advertise only Move for external drops even though
/// they keep the source files; accept that payload as a compatibility
/// exception, preferring Copy whenever the source offers it.
inline bool acceptLocalFileCopy(QDropEvent *event)
{
    if (!event)
        return false;
    const Qt::DropActions actions = event->possibleActions();
    if (actions & Qt::CopyAction) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        return true;
    }
    if ((actions & Qt::MoveAction) && event->mimeData()
        && event->mimeData()->hasFormat(QStringLiteral("peony-qt/encoded-uris"))) {
        event->setDropAction(Qt::MoveAction);
        event->accept();
        return true;
    }
    return false;
}

} // namespace zerminal
