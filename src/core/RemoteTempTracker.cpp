#include "core/RemoteTempTracker.h"

namespace zerminal {

bool RemoteTempTracker::add(const QString &path)
{
    if (path.isEmpty() || pathsSet_.contains(path))
        return false;
    if (static_cast<int>(paths_.size()) >= kMaxEntries) {
        pathsSet_.remove(paths_.front());
        paths_.pop_front();
    }
    paths_.push_back(path);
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
    for (auto it = paths_.begin(); it != paths_.end(); ++it) {
        if (*it == path) {
            paths_.erase(it);
            break;
        }
    }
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

QStringList RemoteTempTracker::paths() const
{
    QStringList result;
    result.reserve(static_cast<int>(paths_.size()));
    for (const QString &path : paths_)
        result.append(path);
    return result;
}

QStringList RemoteTempTracker::takeAll()
{
    QStringList result = paths();
    clear();
    return result;
}

void RemoteTempTracker::clear()
{
    paths_.clear();
    pathsSet_.clear();
}

} // namespace zerminal
