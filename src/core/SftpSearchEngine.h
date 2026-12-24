#pragma once

#include "core/SftpTreeScanner.h"
#include "core/SftpTypes.h"

#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

namespace zerminal {

/// Traversal and result budgets for the SFTP advanced search.  Values are
/// clamped to at least one so every search has a well-defined finite bound.
struct SftpSearchLimits {
    int maxDirectories = 2000;
    int maxEntries = 100000;
    int maxResults = 2000;
};

enum class SftpSearchMode {
    Substring,
    Regex,
    Glob,
};

struct SftpSearchHit {
    SftpEntry entry;
    QString relativePath;
    QString remotePath;
};

/// Pure, QtWidgets-free BFS remote search state machine with loop prevention
/// and finite directory/entry/result budgets.
class SftpSearchEngine {
public:
    enum class NextStep {
        List,
        Finished,
    };

    void setLimits(const SftpSearchLimits &limits);
    const SftpSearchLimits &limits() const { return limits_; }

    void start(const QString &root, const QString &pattern, SftpSearchMode mode,
               bool recursive);
    NextStep takeNextDirectory(QString *pathOut);
    /// Returns false when a configured budget stops the search (truncated).
    bool processListing(const QString &path, const QVector<SftpEntry> &entries);
    void recordFailedDirectory() { ++failedDirs_; }
    void finish();
    void reset();
    void requestCancel() { cancelRequested_ = true; }

    bool isActive() const { return active_; }
    bool isRunning() const { return running_; }
    bool isCancelRequested() const { return cancelRequested_; }
    bool isTruncated() const { return truncated_; }
    const QString &limitReason() const { return limitReason_; }
    SftpSearchMode mode() const { return mode_; }
    bool isRecursive() const { return recursive_; }
    const QString &pattern() const { return pattern_; }
    const QString &root() const { return root_; }
    const QString &pendingPath() const { return pendingPath_; }
    void clearPendingPath() { pendingPath_.clear(); }
    int failedDirs() const { return failedDirs_; }
    int entriesChecked() const { return entriesChecked_; }
    int directoriesStarted() const { return directoriesStarted_; }
    const QVector<SftpSearchHit> &hits() const { return hits_; }
    QVector<SftpSearchHit> &mutableHits() { return hits_; }

private:
    bool active_ = false;
    bool running_ = false;
    bool cancelRequested_ = false;
    SftpSearchMode mode_ = SftpSearchMode::Substring;
    bool recursive_ = false;
    QString pattern_;
    QRegularExpression expression_;
    QString root_;
    QString pendingPath_;
    SftpBfsQueue<QString> queue_;
    QSet<QString> seenDirs_;
    QVector<SftpSearchHit> hits_;
    int failedDirs_ = 0;
    SftpSearchLimits limits_;
    int directoriesStarted_ = 0;
    int entriesChecked_ = 0;
    bool truncated_ = false;
    QString limitReason_;
};

} // namespace zerminal
