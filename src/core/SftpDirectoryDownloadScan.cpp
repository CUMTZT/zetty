#include "core/SftpTransfer.h"
#include "core/SftpDirectoryDownloadScan.h"

#include "core/SftpPathUtils.h"

#include <QDir>

namespace zerminal {

void SftpDirectoryDownloadScan::start(const QString &remotePath, const QString &localPath)
{
    clear();
    active_ = true;
    DirectoryItem root;
    root.remotePath = normalizedRemotePath(remotePath);
    root.localPath = QDir::cleanPath(localPath);
    pendingDirs_.append(root);
    seenDirs_.insert(root.remotePath);
    localDirs_.append(root.localPath);
}

void SftpDirectoryDownloadScan::clear()
{
    active_ = false;
    cancelRequested_ = false;
    currentRemote_.clear();
    currentLocal_.clear();
    pendingDirs_.clear();
    files_.clear();
    seenDirs_.clear();
    localDirs_.clear();
    skipped_ = 0;
}

SftpDirectoryDownloadScan::DirectoryItem SftpDirectoryDownloadScan::takeNextDirectory()
{
    if (!active_ || pendingDirs_.isEmpty()) {
        currentRemote_.clear();
        currentLocal_.clear();
        return {};
    }
    const DirectoryItem item = pendingDirs_.takeNext();
    currentRemote_ = item.remotePath;
    currentLocal_ = item.localPath;
    return item;
}

SftpDirectoryDownloadScan::ListingStatus
SftpDirectoryDownloadScan::processListing(const QString &path,
                                          const QVector<SftpEntry> &entries)
{
    if (!active_)
        return ListingStatus::Ok;
    for (const SftpEntry &entry : entries) {
        if (entry.name.isEmpty() || entry.name == QLatin1String(".")
            || entry.name == QLatin1String("..")) {
            continue;
        }
        if (!validLocalFileName(entry.name)
            || entry.name.contains(QLatin1Char('\\'))) {
            ++skipped_;
            continue;
        }
        if (entry.isSymlink || (!entry.isDirectory && !entry.isRegularFile)) {
            ++skipped_;
            continue;
        }
        const QString remoteChild = joinRemotePath(path, entry.name);
        const QString localChild = QDir(currentLocal_).filePath(entry.name);
        if (entry.isDirectory) {
            if (seenDirs_.contains(remoteChild)) {
                ++skipped_;
                continue;
            }
            if (seenDirs_.size() + files_.size() >= kMaxEntries)
                return ListingStatus::LimitExceeded;
            seenDirs_.insert(remoteChild);
            DirectoryItem child;
            child.remotePath = remoteChild;
            child.localPath = localChild;
            pendingDirs_.append(child);
            localDirs_.append(localChild);
        } else {
            if (seenDirs_.size() + files_.size() >= kMaxEntries)
                return ListingStatus::LimitExceeded;
            FileItem file;
            file.remotePath = remoteChild;
            file.localPath = localChild;
            file.size = clampRemoteSizeToQint64(entry.size);
            files_.append(file);
        }
    }
    return ListingStatus::Ok;
}

} // namespace zerminal
