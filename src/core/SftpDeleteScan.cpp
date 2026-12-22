#include "core/SftpDeleteScan.h"

#include "core/SftpPathUtils.h"

namespace zerminal {

void SftpDeleteScan::start(const QVector<Seed> &seeds)
{
    clear();
    for (const Seed &seed : seeds) {
        if (seed.directory && !seed.isSymlink) {
            if (seenDirs_.contains(seed.remotePath))
                continue;
            seenDirs_.insert(seed.remotePath);
            topLevelDirs_.insert(seed.remotePath);
            directories_.append(seed.remotePath);
            pendingDirs_.append(seed.remotePath);
        } else if (!fileSet_.contains(seed.remotePath)) {
            fileSet_.insert(seed.remotePath);
            files_.append(seed.remotePath);
        }
    }
    active_ = true;
}

void SftpDeleteScan::clear()
{
    active_ = false;
    currentDir_.clear();
    pendingDirs_.clear();
    files_.clear();
    directories_.clear();
    seenDirs_.clear();
    fileSet_.clear();
    topLevelDirs_.clear();
    nonEmptySelectedDirs_ = 0;
}

QString SftpDeleteScan::takeNextDirectory()
{
    if (!active_ || pendingDirs_.isEmpty()) {
        currentDir_.clear();
        return QString();
    }
    currentDir_ = pendingDirs_.takeFirst();
    return currentDir_;
}

bool SftpDeleteScan::processListing(const QString &path, const QVector<SftpEntry> &entries)
{
    if (!active_)
        return true;
    bool hasEntries = false;
    for (const SftpEntry &entry : entries) {
        if (!isValidRemoteChildName(entry.name))
            continue;
        if (files_.size() + directories_.size() >= kMaxEntries)
            return false;
        hasEntries = true;
        const QString childPath = joinRemotePath(path, entry.name);
        if (entry.isSymlink || !entry.isDirectory) {
            if (!fileSet_.contains(childPath)) {
                fileSet_.insert(childPath);
                files_.append(childPath);
            }
        } else if (!seenDirs_.contains(childPath)) {
            seenDirs_.insert(childPath);
            directories_.append(childPath);
            pendingDirs_.append(childPath);
        }
    }
    if (hasEntries && topLevelDirs_.contains(path))
        ++nonEmptySelectedDirs_;
    return true;
}

} // namespace zerminal
