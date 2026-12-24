#pragma once

#include "core/SftpTreeScanner.h"
#include "core/SftpTypes.h"

#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

namespace zerminal {

/// Pure, QtWidgets-free BFS planner for recursive SFTP deletion.
class SftpDeleteScan {
public:
    static constexpr int kMaxEntries = 200000;

    struct Seed {
        QString remotePath;
        bool directory = false;
        bool isSymlink = false;
    };

    void start(const QVector<Seed> &seeds);
    void clear();

    bool isActive() const { return active_; }
    const QString &currentDirectory() const { return currentDir_; }
    bool hasPendingDirectories() const { return !pendingDirs_.isEmpty(); }
    QString takeNextDirectory();
    /// Returns false when the total planned item budget (kMaxEntries) is exceeded.
    bool processListing(const QString &path, const QVector<SftpEntry> &entries);

    const QStringList &files() const { return files_; }
    const QStringList &directories() const { return directories_; }
    int nonEmptyTopLevelDirCount() const { return nonEmptySelectedDirs_; }

private:
    bool active_ = false;
    QString currentDir_;
    SftpBfsQueue<QString> pendingDirs_;
    QStringList files_;
    QStringList directories_;
    QSet<QString> seenDirs_;
    QSet<QString> fileSet_;
    QSet<QString> topLevelDirs_;
    int nonEmptySelectedDirs_ = 0;
};

} // namespace zerminal
