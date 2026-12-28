#pragma once

#include <QSet>
#include <QString>
#include <QStringList>

#include <deque>

namespace zerminal {

/// Ordered, duplicate-free tracker of staging paths that still need cleanup.
/// The hard entry cap prevents repeated failed transfers from growing memory
/// without bound.
class RemoteTempTracker {
public:
    static constexpr int kMaxEntries = 4096;

    bool add(const QString &path);
    int addAll(const QStringList &paths);
    bool remove(const QString &path);
    int removeAll(const QStringList &paths);
    bool contains(const QString &path) const { return pathsSet_.contains(path); }
    bool isEmpty() const { return paths_.empty(); }
    int size() const { return static_cast<int>(paths_.size()); }
    QStringList paths() const;
    QStringList takeAll();
    void clear();

private:
    std::deque<QString> paths_;
    QSet<QString> pathsSet_;
};

} // namespace zerminal
