#pragma once

#include "core/SftpTreeScanner.h"
#include "core/SftpTypes.h"

#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

namespace zerminal {

/// Pure, QtWidgets-free BFS planner for recursive SFTP directory downloads.
class SftpDirectoryDownloadScan {
public:
    static constexpr int kMaxEntries = 200000;

    struct DirectoryItem {
        QString remotePath;
        QString localPath;
    };

    struct FileItem {
        QString remotePath;
        QString localPath;
        qint64 size = 0;
    };

    enum class ListingStatus {
        Ok,
        LimitExceeded,
    };

    void start(const QString &remotePath, const QString &localPath);
    void clear();
    void requestCancel() { cancelRequested_ = true; }

    bool isActive() const { return active_; }
    bool isCancelRequested() const { return cancelRequested_; }
    const QString &currentRemote() const { return currentRemote_; }
    const QString &currentLocal() const { return currentLocal_; }
    bool hasPendingDirectories() const { return !pendingDirs_.isEmpty(); }

    DirectoryItem takeNextDirectory();
    ListingStatus processListing(const QString &path, const QVector<SftpEntry> &entries);

    const QVector<FileItem> &files() const { return files_; }
    const QStringList &localDirectories() const { return localDirs_; }
    int skippedCount() const { return skipped_; }

private:
    bool active_ = false;
    bool cancelRequested_ = false;
    QString currentRemote_;
    QString currentLocal_;
    SftpBfsQueue<DirectoryItem> pendingDirs_;
    QVector<FileItem> files_;
    QSet<QString> seenDirs_;
    QStringList localDirs_;
    int skipped_ = 0;
};

} // namespace zerminal
