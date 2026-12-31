#include "core/SftpSearchEngine.h"

#include "core/SftpPathUtils.h"

#include <QRegularExpression>
#include <QCoreApplication>

namespace zetty {

void SftpSearchEngine::setLimits(const SftpSearchLimits &limits)
{
    limits_.maxDirectories = qMax(1, limits.maxDirectories);
    limits_.maxEntries = qMax(1, limits.maxEntries);
    limits_.maxResults = qMax(1, limits.maxResults);
}

void SftpSearchEngine::start(const QString &root, const QString &pattern,
                             SftpSearchMode mode, bool recursive)
{
    active_ = true;
    running_ = true;
    cancelRequested_ = false;
    mode_ = mode;
    recursive_ = recursive;
    pattern_ = pattern.trimmed();
    root_ = root;
    queue_.clear();
    seenDirs_.clear();
    expression_ = QRegularExpression();
    if (mode_ == SftpSearchMode::Regex) {
        expression_ = QRegularExpression(pattern_, QRegularExpression::CaseInsensitiveOption);
    } else if (mode_ == SftpSearchMode::Glob) {
        expression_ = QRegularExpression(
            QRegularExpression::wildcardToRegularExpression(pattern_),
            QRegularExpression::CaseInsensitiveOption);
    }
    queue_.append(root_);
    seenDirs_.insert(root_);
    pendingPath_.clear();
    hits_.clear();
    failedDirs_ = 0;
    directoriesStarted_ = 0;
    entriesChecked_ = 0;
    truncated_ = false;
    limitReason_.clear();
}

SftpSearchEngine::NextStep SftpSearchEngine::takeNextDirectory(QString *pathOut)
{
    if (pathOut)
        pathOut->clear();
    if (!running_)
        return NextStep::Finished;
    while (!queue_.isEmpty()) {
        const QString path = queue_.takeNext();
        if (path.isEmpty())
            continue;
        if (directoriesStarted_ >= limits_.maxDirectories) {
            truncated_ = true;
            limitReason_ =
                QCoreApplication::translate("zetty", "目录数达到上限（%1）").arg(limits_.maxDirectories);
            return NextStep::Finished;
        }
        ++directoriesStarted_;
        pendingPath_ = path;
        if (pathOut)
            *pathOut = path;
        return NextStep::List;
    }
    return NextStep::Finished;
}

bool SftpSearchEngine::processListing(const QString &path, const QVector<SftpEntry> &entries)
{
    const QString parentRelative = relativeRemotePath(root_, path);
    const QString relativePrefix =
        parentRelative.isEmpty() ? QString() : parentRelative + QLatin1Char('/');
    const bool useExpression = mode_ != SftpSearchMode::Substring;
    for (const SftpEntry &entry : entries) {
        if (entry.name == QLatin1String(".") || entry.name == QLatin1String(".."))
            continue;
        if (entriesChecked_ >= limits_.maxEntries) {
            truncated_ = true;
            limitReason_ =
                QCoreApplication::translate("zetty", "已检查条目数达到上限（%1）").arg(limits_.maxEntries);
            break;
        }
        ++entriesChecked_;
        QString remotePath;
        bool remotePathBuilt = false;
        const bool matched = !useExpression
            ? entry.name.contains(pattern_, Qt::CaseInsensitive)
            : expression_.match(entry.name).hasMatch();
        if (matched) {
            remotePath = joinRemotePath(path, entry.name);
            remotePathBuilt = true;
            SftpSearchHit hit;
            hit.entry = entry;
            hit.relativePath = relativePrefix + entry.name;
            hit.remotePath = remotePath;
            hits_.append(hit);
            if (hits_.size() >= limits_.maxResults) {
                truncated_ = true;
                limitReason_ =
                    QCoreApplication::translate("zetty", "结果数达到上限（%1）").arg(limits_.maxResults);
                break;
            }
        }
        if (recursive_ && entry.isDirectory && !entry.isSymlink) {
            if (!remotePathBuilt)
                remotePath = joinRemotePath(path, entry.name);
            if (!seenDirs_.contains(remotePath)) {
                seenDirs_.insert(remotePath);
                queue_.append(remotePath);
            }
        }
    }
    return !truncated_;
}

void SftpSearchEngine::finish()
{
    running_ = false;
    pendingPath_.clear();
    cancelRequested_ = false;
    queue_.clear();
    seenDirs_.clear();
    expression_ = QRegularExpression();
}

void SftpSearchEngine::reset()
{
    active_ = false;
    running_ = false;
    cancelRequested_ = false;
    mode_ = SftpSearchMode::Substring;
    recursive_ = false;
    pattern_.clear();
    expression_ = QRegularExpression();
    root_.clear();
    pendingPath_.clear();
    queue_.clear();
    seenDirs_.clear();
    hits_.clear();
    failedDirs_ = 0;
    directoriesStarted_ = 0;
    entriesChecked_ = 0;
    truncated_ = false;
    limitReason_.clear();
}

} // namespace zetty
