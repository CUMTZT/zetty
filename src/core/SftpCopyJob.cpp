#include "core/SftpCopyJob.h"

#include <QDir>
#include <QFileInfo>
#include <QTemporaryDir>

namespace zerminal {

namespace {

QString joinRemotePath(const QString &directory, const QString &name)
{
    if (name.isEmpty())
        return directory;
    if (name.startsWith(QLatin1Char('/')))
        return name;
    if (directory.isEmpty() || directory == QLatin1String("/"))
        return QLatin1Char('/') + name;
    if (directory.endsWith(QLatin1Char('/')))
        return directory + name;
    return directory + QLatin1Char('/') + name;
}

QString errorOr(const QString &error, const QString &fallback)
{
    return error.isEmpty() ? fallback : error;
}

} // namespace

SftpCopyJob::SftpCopyJob(SftpClient *client, const QVector<Source> &sources,
                         int initialSkipped, QObject *parent)
    : QObject(parent)
    , client_(client)
    , sources_(sources)
    , skipped_(qMax(0, initialSkipped))
{
}

SftpCopyJob::~SftpCopyJob() = default;

QString SftpCopyJob::availableCopyName(const QString &name, bool directory,
                                       QSet<QString> *used)
{
    QString base = name;
    QString extension;
    if (!directory) {
        const int dot = name.lastIndexOf(QLatin1Char('.'));
        if (dot > 0 && dot < name.size() - 1) {
            base = name.left(dot);
            extension = name.mid(dot);
        }
    }

    QString candidate = name;
    if (used && used->contains(candidate)) {
        candidate = base + QStringLiteral(" (副本)") + extension;
        int index = 2;
        while (used->contains(candidate)) {
            candidate = QStringLiteral("%1 (副本 %2)%3")
                            .arg(base)
                            .arg(index++)
                            .arg(extension);
        }
    }
    if (used)
        used->insert(candidate);
    return candidate;
}

bool SftpCopyJob::isActive() const
{
    return phase_ != Phase::Idle && phase_ != Phase::Finished;
}

void SftpCopyJob::start()
{
    if (phase_ != Phase::Idle)
        return;
    if (!client_ || sources_.isEmpty()) {
        finish(false, QStringLiteral("没有可复制的项目"));
        return;
    }

    temp_ = std::make_unique<QTemporaryDir>();
    if (!temp_->isValid()) {
        finish(false, QStringLiteral("无法创建本地临时目录"));
        return;
    }

    files_.clear();
    directories_.clear();
    pendingDirectories_.clear();
    createdFiles_.clear();
    createdDirectories_.clear();
    cleanupFailed_ = false;

    for (const Source &source : sources_) {
        if (source.remotePath.isEmpty() || source.targetPath.isEmpty())
            continue;
        if (source.directory) {
            Directory directory{source.remotePath, source.targetPath};
            directories_.append(directory);
            pendingDirectories_.append(directory);
        } else {
            File file;
            file.source = source.remotePath;
            file.target = source.targetPath;
            file.localPath = nextLocalPath();
            file.size = source.size;
            files_.append(file);
        }
    }

    if (!pendingDirectories_.isEmpty()) {
        phase_ = Phase::Scanning;
        emit statusChanged(QStringLiteral("正在扫描源目录…"));
        requestNextDirectory();
    } else {
        beginDownloads();
    }
}

void SftpCopyJob::cancel()
{
    if (phase_ == Phase::Idle || phase_ == Phase::Finished)
        return;
    cancelRequested_ = true;
    if (phase_ == Phase::Scanning) {
        finishCanceled();
        return;
    }
    if (phase_ == Phase::Downloading || phase_ == Phase::Uploading)
        client_->cancelTransfers();
}

void SftpCopyJob::abort()
{
    phase_ = Phase::Idle;
    cleanup();
}

QString SftpCopyJob::nextLocalPath()
{
    return QDir(temp_->path()).filePath(
        QStringLiteral("file-%1").arg(files_.size()));
}

void SftpCopyJob::requestNextDirectory()
{
    if (phase_ != Phase::Scanning)
        return;
    if (pendingDirectories_.isEmpty()) {
        beginDownloads();
        return;
    }
    const Directory directory = pendingDirectories_.takeFirst();
    scanCurrentSource_ = directory.source;
    scanCurrentTarget_ = directory.target;
    client_->listDirectory(directory.source, false);
}

void SftpCopyJob::handleDirectoryListed(const QString &path,
                                        const QVector<SftpEntry> &entries,
                                        const QString &error)
{
    if (phase_ != Phase::Scanning || path != scanCurrentSource_)
        return;
    const QString source = scanCurrentSource_;
    const QString target = scanCurrentTarget_;
    scanCurrentSource_.clear();
    scanCurrentTarget_.clear();

    if (!error.isEmpty()) {
        finish(false, error);
        return;
    }

    for (const SftpEntry &entry : entries) {
        if (entry.name.isEmpty() || entry.name == QLatin1String(".")
            || entry.name == QLatin1String("..")) {
            continue;
        }
        if (entry.isSymlink || (!entry.isDirectory && !entry.isRegularFile)) {
            ++skipped_;
            continue;
        }
        const QString childSource = joinRemotePath(source, entry.name);
        const QString childTarget = joinRemotePath(target, entry.name);
        if (entry.isDirectory) {
            Directory directory{childSource, childTarget};
            directories_.append(directory);
            pendingDirectories_.append(directory);
        } else {
            File file;
            file.source = childSource;
            file.target = childTarget;
            file.localPath = nextLocalPath();
            file.size = static_cast<qint64>(entry.size);
            files_.append(file);
        }
    }
    requestNextDirectory();
}

void SftpCopyJob::beginDownloads()
{
    if (phase_ == Phase::Finished)
        return;
    if (files_.isEmpty()) {
        beginCreateDirectories();
        return;
    }
    phase_ = Phase::Downloading;
    downloadRemaining_ = files_.size();
    firstError_.clear();
    emit statusChanged(QStringLiteral("正在下载待复制文件（共 %1 个）")
                           .arg(files_.size()));
    for (const File &file : files_) {
        client_->downloadFile(file.source, file.localPath, file.size, false);
        if (phase_ != Phase::Downloading)
            return;
    }
}

void SftpCopyJob::handleTransferProgress(const QString &localPath,
                                         const QString &remotePath,
                                         qint64 done, qint64 total)
{
    Q_UNUSED(localPath);
    if (phase_ != Phase::Downloading && phase_ != Phase::Uploading)
        return;
    const QString name = QFileInfo(remotePath).fileName();
    emit progress(name.isEmpty() ? remotePath : name, done, total);
}

void SftpCopyJob::handleTransferFinished(bool success, const QString &localPath,
                                         const QString &remotePath,
                                         const QString &error)
{
    Q_UNUSED(localPath);
    if (phase_ == Phase::Downloading) {
        if (!success && firstError_.isEmpty()) {
            firstError_ = errorOr(error, QStringLiteral("无法下载文件：%1").arg(remotePath));
        }
        if (--downloadRemaining_ > 0) {
            if (!cancelRequested_) {
                emit statusChanged(QStringLiteral("正在下载待复制文件 · 剩余 %1 / %2")
                                       .arg(downloadRemaining_)
                                       .arg(files_.size()));
            }
            return;
        }
        if (cancelRequested_) {
            finishCanceled();
            return;
        }
        if (!firstError_.isEmpty()) {
            finishFailure();
            return;
        }
        beginCreateDirectories();
    } else if (phase_ == Phase::Uploading) {
        if (success) {
            createdFiles_.append(remotePath);
        } else if (firstError_.isEmpty()) {
            firstError_ = errorOr(error, QStringLiteral("无法写入文件：%1").arg(remotePath));
        }
        if (--uploadRemaining_ > 0) {
            if (!cancelRequested_) {
                emit statusChanged(QStringLiteral("正在上传复制文件 · 剩余 %1 / %2")
                                       .arg(uploadRemaining_)
                                       .arg(files_.size()));
            }
            return;
        }
        if (cancelRequested_ || !firstError_.isEmpty()) {
            beginFailureCleanup();
            return;
        }
        QString message = QStringLiteral("复制完成");
        if (skipped_ > 0) {
            message += QStringLiteral("（跳过 %1 个符号链接或特殊文件）").arg(skipped_);
        }
        finish(true, message);
    }
}

void SftpCopyJob::beginCreateDirectories()
{
    if (phase_ == Phase::Finished)
        return;
    if (directories_.isEmpty()) {
        beginUploads();
        return;
    }
    phase_ = Phase::CreatingDirectories;
    pendingMkdirs_ = directories_;
    firstError_.clear();
    emit statusChanged(QStringLiteral("正在创建目标目录…"));
    requestNextMkdir();
}

void SftpCopyJob::requestNextMkdir()
{
    if (phase_ != Phase::CreatingDirectories)
        return;
    if (cancelRequested_) {
        beginFailureCleanup();
        return;
    }
    if (pendingMkdirs_.isEmpty()) {
        beginUploads();
        return;
    }
    const Directory directory = pendingMkdirs_.takeFirst();
    client_->createDirectory(directory.target);
}

void SftpCopyJob::handleOperationFinished(const QString &action, bool success,
                                          const QString &path, const QString &error)
{
    if (phase_ == Phase::Cleaning
        && (action == QLatin1String("unlink") || action == QLatin1String("rmdir"))) {
        if (!success)
            cleanupFailed_ = true;
        if (--cleanupRemaining_ > 0)
            return;
        finishFailure();
        return;
    }
    if (phase_ != Phase::CreatingDirectories || action != QLatin1String("mkdir"))
        return;
    if (success) {
        createdDirectories_.append(path);
    } else if (firstError_.isEmpty()) {
        firstError_ = errorOr(error, QStringLiteral("无法创建目录：%1").arg(path));
    }
    if (cancelRequested_ || !firstError_.isEmpty()) {
        beginFailureCleanup();
        return;
    }
    requestNextMkdir();
}

void SftpCopyJob::beginFailureCleanup()
{
    if (phase_ == Phase::Finished)
        return;
    cleanupRemaining_ = createdFiles_.size() + createdDirectories_.size();
    if (cleanupRemaining_ <= 0) {
        finishFailure();
        return;
    }

    phase_ = Phase::Cleaning;
    cleanupFailed_ = false;
    emit statusChanged(QStringLiteral("正在清理未完成的复制…"));
    for (const QString &file : createdFiles_) {
        client_->removeFile(file);
        if (phase_ != Phase::Cleaning)
            return;
    }
    for (int i = createdDirectories_.size() - 1; i >= 0; --i) {
        client_->removeDirectory(createdDirectories_.at(i));
        if (phase_ != Phase::Cleaning)
            return;
    }
}

void SftpCopyJob::finishFailure()
{
    if (cancelRequested_) {
        finishCanceled();
        return;
    }
    QString message = firstError_.isEmpty() ? QStringLiteral("复制失败") : firstError_;
    if (cleanupFailed_) {
        message += QStringLiteral("\n部分已创建的目标未能自动清理，请检查远端目录。");
    }
    finish(false, message);
}

void SftpCopyJob::finishCanceled()
{
    if (phase_ == Phase::Finished)
        return;
    phase_ = Phase::Finished;
    const int skipped = skipped_;
    QString message = QStringLiteral("已取消复制");
    if (cleanupFailed_) {
        message += QStringLiteral(
            "\n部分已创建的目标未能自动清理，请检查远端目录。");
    }
    cleanup();
    emit canceled(message, skipped);
}

void SftpCopyJob::beginUploads()
{
    if (phase_ == Phase::Finished)
        return;
    if (files_.isEmpty()) {
        QString message = QStringLiteral("复制完成");
        if (skipped_ > 0) {
            message += QStringLiteral("（跳过 %1 个符号链接或特殊文件）").arg(skipped_);
        }
        finish(true, message);
        return;
    }
    phase_ = Phase::Uploading;
    uploadRemaining_ = files_.size();
    firstError_.clear();
    emit statusChanged(QStringLiteral("正在上传复制文件（共 %1 个）")
                           .arg(files_.size()));
    for (const File &file : files_) {
        client_->uploadFile(file.localPath, file.target, false);
        if (phase_ != Phase::Uploading)
            return;
    }
}

void SftpCopyJob::finish(bool success, const QString &message)
{
    if (phase_ == Phase::Finished)
        return;
    phase_ = Phase::Finished;
    const int skipped = skipped_;
    cleanup();
    emit finished(success, message, skipped);
}

void SftpCopyJob::cleanup()
{
    temp_.reset();
    pendingDirectories_.clear();
    pendingMkdirs_.clear();
    scanCurrentSource_.clear();
    scanCurrentTarget_.clear();
}

} // namespace zerminal
