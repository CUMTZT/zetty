#pragma once

#include "core/SftpTreeScanner.h"

#include <QString>
#include <QStringList>
#include <QVector>

#include <atomic>

namespace zerminal {

/// Pure, QtWidgets-free planner and mkdir/upload state holder for local uploads.
class LocalUploadPlanner {
public:
    static constexpr int kMaxDepth = 64;
    static constexpr int kMaxDirectories = 20000;
    static constexpr int kMaxFiles = 200000;

    struct FileItem {
        QString localPath;
        QString remotePath;
        bool allowOverwrite = false;
    };

    struct Plan {
        QStringList remoteDirectories;
        QVector<FileItem> files;
        int skipped = 0;
    };

    /// Walks `localDirectory` iteratively without following symlinks and
    /// appends planned directories, files and skipped count into `plan`.
    /// Rejects top-level symlinks, guards Unix inode loops via (dev, ino),
    /// and enforces kMaxDepth / kMaxDirectories / kMaxFiles budgets.
    static bool collectDirectory(const QString &localDirectory,
                                 const QString &remoteDirectory,
                                 Plan *plan, QString *error,
                                 const std::atomic<bool> *cancel = nullptr);

    void start(Plan plan);
    void clear();
    void requestCancel() { cancelRequested_ = true; }

    bool isActive() const { return active_; }
    bool isCancelRequested() const { return cancelRequested_; }
    bool hasDirectories() const { return hasDirectories_; }
    bool hasPendingDirectories() const { return !pendingDirs_.isEmpty(); }

    QString takeNextDirectory();
    const QVector<FileItem> &files() const { return files_; }
    int skippedCount() const { return skipped_; }

private:
    bool active_ = false;
    bool cancelRequested_ = false;
    bool hasDirectories_ = false;
    SftpBfsQueue<QString> pendingDirs_;
    QVector<FileItem> files_;
    int skipped_ = 0;
};

} // namespace zerminal
