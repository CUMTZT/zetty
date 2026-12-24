#include "core/RemoteTempTracker.h"

namespace zerminal {

bool RemoteTempTracker::add(const QString &path)
{
    if (path.isEmpty() || pathsSet_.contains(path))
        return false;
    if (paths_.size() >= kMaxEntries) {
        const QString oldest = paths_.takeFirst();
        pathsSet_.remove(oldest);
    }
    paths_.append(path);
    pathsSet_.insert(path);
    return true;
}

int RemoteTempTracker::addAll(const QStringList &paths)
{
    int added = 0;
    for (const QString &path : paths) {
        if (add(path))
            ++added;
    }
    return added;
}

bool RemoteTempTracker::remove(const QString &path)
{
    if (!pathsSet_.remove(path))
        return false;
    paths_.removeAll(path);
    return true;
}

int RemoteTempTracker::removeAll(const QStringList &paths)
{
    int removed = 0;
    for (const QString &path : paths) {
        if (remove(path))
            ++removed;
    }
    return removed;
}

QStringList RemoteTempTracker::takeAll()
{
    QStringList result = paths_;
    clear();
    return result;
}

void RemoteTempTracker::clear()
{
    paths_.clear();
    pathsSet_.clear();
}

} // namespace zerminal
