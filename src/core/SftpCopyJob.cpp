#include "core/SftpCopyJob.h"
#include "core/SftpPathUtils.h"

#include <QDir>
#include <QFileInfo>
#include <QTemporaryDir>

#include <limits>
#include <QCoreApplication>

namespace zetty {

namespace {

constexpr int kMaxCopyDepth = 64;
constexpr int kMaxCopyEntries = 200000;
constexpr qint64 kMaxCopyTotalBytes = 64LL * 1024 * 1024 * 1024;

bool validChildName(const QString &name)
{
    return isValidRemoteChildName(name);
}

qint64 clampToQint64(quint64 value)
{
    return clampRemoteSizeToQint64(value);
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
        candidate = base + QCoreApplication::translate("zetty", " (副本)") + extension;
        int index = 2;
        while (used->contains(candidate)) {
            candidate = QCoreApplication::translate("zetty", "%1 (副本 %2)%3")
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
        finish(false, QCoreApplication::translate("zetty", "没有可复制的项目"));
        return;
    }

    temp_ = std::make_unique<QTemporaryDir>();
    if (!temp_->isValid()) {
        finish(false, QCoreApplication::translate("zetty", "无法创建本地临时目录"));
        return;
    }

    files_.clear();
    directories_.clear();
    pendingDirectories_.clear();
    createdFiles_.clear();
    createdDirectories_.clear();
    cleanupFailed_ = false;
    cancelRequested_ = false;
    totalScannedBytes_ = 0;
    scanRequestId_ = kInvalidSftpRequestId;
    mkdirRequestId_ = kInvalidSftpRequestId;
    activeTransferIds_.clear();
    cleanupRequestIds_.clear();

    for (const Source &source : sources_) {
        if (source.remotePath.isEmpty() || source.targetPath.isEmpty())
            continue;
        if (files_.size() + directories_.size() >= kMaxCopyEntries) {
            finish(false, QCoreApplication::translate("zetty", "复制项目数量超过上限（%1）").arg(kMaxCopyEntries));
            return;
        }
        if (source.directory) {
            Directory directory{source.remotePath, source.targetPath, 0};
            directories_.append(directory);
            pendingDirectories_.append(directory);
        } else {
            if (source.size < 0
                || source.size > kMaxCopyTotalBytes - totalScannedBytes_) {
                finish(false, QCoreApplication::translate("zetty", "复制内容总大小超过上限"));
                return;
            }
            totalScannedBytes_ += source.size;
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
        emit statusChanged(QCoreApplication::translate("zetty", "正在扫描源目录…"));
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
    if ((phase_ == Phase::Downloading || phase_ == Phase::Uploading) && client_)
        client_->cancelTransfers();
}

void SftpCopyJob::abort()
{
    phase_ = Phase::Idle;
    cancelRequested_ = false;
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
    const Directory directory = pendingDirectories_.takeNext();
    scanCurrentSource_ = directory.source;
    scanCurrentTarget_ = directory.target;
    scanCurrentDepth_ = directory.depth;
    if (!client_) {
        finish(false, QCoreApplication::translate("zetty", "SFTP 连接已关闭"));
        return;
    }
    scanRequestId_ = client_->listDirectory(directory.source, false);
}

void SftpCopyJob::handleDirectoryListed(const QString &path,
                                        const QVector<SftpEntry> &entries,
                                        const QString &error,
                                        SftpRequestId requestId)
{
    if (phase_ != Phase::Scanning || requestId == kInvalidSftpRequestId
        || requestId != scanRequestId_) {
        return;
    }
    const QString source = scanCurrentSource_;
    const QString target = scanCurrentTarget_;
    const int depth = scanCurrentDepth_;
    scanRequestId_ = kInvalidSftpRequestId;
    scanCurrentSource_.clear();
    scanCurrentTarget_.clear();
    scanCurrentDepth_ = 0;

    if (!error.isEmpty()) {
        finish(false, error);
        return;
    }

    for (const SftpEntry &entry : entries) {
        if (!validChildName(entry.name)) {
            ++skipped_;
            continue;
        }
        if (entry.isSymlink || (!entry.isDirectory && !entry.isRegularFile)) {
            ++skipped_;
            continue;
        }
        if (files_.size() + directories_.size() >= kMaxCopyEntries) {
            finish(false, QCoreApplication::translate("zetty", "复制项目数量超过上限（%1）").arg(kMaxCopyEntries));
            return;
        }
        const QString childSource = joinRemoteChildPath(source, entry.name);
        const QString childTarget = joinRemoteChildPath(target, entry.name);
        if (childSource.isEmpty() || childTarget.isEmpty()) {
            ++skipped_;
            continue;
        }
        if (entry.isDirectory) {
            if (depth + 1 > kMaxCopyDepth) {
                finish(false, QCoreApplication::translate("zetty", "复制目录嵌套过深（超过 %1 层）")
                                   .arg(kMaxCopyDepth));
                return;
            }
            Directory directory{childSource, childTarget, depth + 1};
            directories_.append(directory);
            pendingDirectories_.append(directory);
        } else {
            const qint64 size = clampToQint64(entry.size);
            if (size < 0 || size > kMaxCopyTotalBytes - totalScannedBytes_) {
                finish(false, QCoreApplication::translate("zetty", "复制内容总大小超过上限"));
                return;
            }
            totalScannedBytes_ += size;
            File file;
            file.source = childSource;
            file.target = childTarget;
            file.localPath = nextLocalPath();
            file.size = size;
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
    QPointer<SftpCopyJob> self(this);
    emit self->statusChanged(QCoreApplication::translate("zetty", "正在下载待复制文件（共 %1 个）")
                                 .arg(files_.size()));
    if (!self || self->phase_ != Phase::Downloading)
        return;
    const QVector<File> files = files_;
    for (const File &file : files) {
        if (!self)
            return;
        if (!self->client_) {
            self->finish(false, QCoreApplication::translate("zetty", "SFTP 连接已关闭"));
            return;
        }
        const SftpRequestId requestId =
            self->client_->downloadFile(file.source, file.localPath, file.size, false);
        if (!self || self->phase_ != Phase::Downloading)
            return;
        if (requestId != kInvalidSftpRequestId)
            self->activeTransferIds_.insert(requestId);
    }
}

void SftpCopyJob::handleTransferProgress(const QString &localPath,
                                         const QString &remotePath,
                                         qint64 done, qint64 total,
                                         SftpRequestId requestId)
{
    Q_UNUSED(localPath);
    if (phase_ != Phase::Downloading && phase_ != Phase::Uploading)
        return;
    if (requestId == kInvalidSftpRequestId
        || !activeTransferIds_.contains(requestId)) {
        return;
    }
    const QString name = QFileInfo(remotePath).fileName();
    emit progress(name.isEmpty() ? remotePath : name, done, total);
}

void SftpCopyJob::handleTransferFinished(bool success, const QString &localPath,
                                         const QString &remotePath,
                                         const QString &error,
                                         SftpRequestId requestId)
{
    Q_UNUSED(localPath);
    if (requestId == kInvalidSftpRequestId
        || !activeTransferIds_.remove(requestId)) {
        return;
    }
    if (phase_ == Phase::Downloading) {
        if (!success && firstError_.isEmpty()) {
            firstError_ = errorOr(error, QCoreApplication::translate("zetty", "无法下载文件：%1").arg(remotePath));
        }
        if (--downloadRemaining_ > 0) {
            if (!cancelRequested_) {
                emit statusChanged(QCoreApplication::translate("zetty", "正在下载待复制文件 · 剩余 %1 / %2")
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
            firstError_ = errorOr(error, QCoreApplication::translate("zetty", "无法写入文件：%1").arg(remotePath));
        }
        if (--uploadRemaining_ > 0) {
            if (!cancelRequested_) {
                emit statusChanged(QCoreApplication::translate("zetty", "正在上传复制文件 · 剩余 %1 / %2")
                                       .arg(uploadRemaining_)
                                       .arg(files_.size()));
            }
            return;
        }
        if (cancelRequested_ || !firstError_.isEmpty()) {
            beginFailureCleanup();
            return;
        }
        QString message = QCoreApplication::translate("zetty", "复制完成");
        if (skipped_ > 0) {
            message += QCoreApplication::translate("zetty", "（跳过 %1 个符号链接或特殊文件）").arg(skipped_);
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
    pendingMkdirs_.assign(directories_);
    firstError_.clear();
    emit statusChanged(QCoreApplication::translate("zetty", "正在创建目标目录…"));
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
    if (!client_) {
        finish(false, QCoreApplication::translate("zetty", "SFTP 连接已关闭"));
        return;
    }
    const Directory directory = pendingMkdirs_.takeNext();
    mkdirRequestId_ = client_->createDirectory(directory.target);
}

void SftpCopyJob::handleOperationFinished(const QString &action, bool success,
                                          const QString &path, const QString &error,
                                          SftpRequestId requestId)
{
    if (phase_ == Phase::Cleaning
        && (action == QLatin1String("unlink") || action == QLatin1String("rmdir"))
        && requestId != kInvalidSftpRequestId
        && cleanupRequestIds_.remove(requestId)) {
        if (!success)
            cleanupFailed_ = true;
        if (--cleanupRemaining_ > 0)
            return;
        finishFailure();
        return;
    }
    if (phase_ != Phase::CreatingDirectories || action != QLatin1String("mkdir")
        || requestId == kInvalidSftpRequestId || requestId != mkdirRequestId_) {
        return;
    }
    mkdirRequestId_ = kInvalidSftpRequestId;
    if (success) {
        createdDirectories_.append(path);
    } else if (firstError_.isEmpty()) {
        firstError_ = errorOr(error, QCoreApplication::translate("zetty", "无法创建目录：%1").arg(path));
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
    QPointer<SftpCopyJob> self(this);
    emit self->statusChanged(QCoreApplication::translate("zetty", "正在清理未完成的复制…"));
    if (!self || self->phase_ != Phase::Cleaning)
        return;
    const QStringList createdFiles = createdFiles_;
    const QStringList createdDirectories = createdDirectories_;
    for (const QString &file : createdFiles) {
        if (!self)
            return;
        if (!self->client_) {
            self->finish(false, QCoreApplication::translate("zetty", "SFTP 连接已关闭"));
            return;
        }
        const SftpRequestId requestId = self->client_->removeFile(file);
        if (!self || self->phase_ != Phase::Cleaning)
            return;
        if (requestId != kInvalidSftpRequestId)
            self->cleanupRequestIds_.insert(requestId);
    }
    for (int i = createdDirectories.size() - 1; i >= 0; --i) {
        if (!self)
            return;
        if (!self->client_) {
            self->finish(false, QCoreApplication::translate("zetty", "SFTP 连接已关闭"));
            return;
        }
        const SftpRequestId requestId =
            self->client_->removeDirectory(createdDirectories.at(i));
        if (!self || self->phase_ != Phase::Cleaning)
            return;
        if (requestId != kInvalidSftpRequestId)
            self->cleanupRequestIds_.insert(requestId);
    }
}

void SftpCopyJob::finishFailure()
{
    if (cancelRequested_) {
        finishCanceled();
        return;
    }
    QString message = firstError_.isEmpty() ? QCoreApplication::translate("zetty", "复制失败") : firstError_;
    if (cleanupFailed_) {
        message += QCoreApplication::translate("zetty", "\n部分已创建的目标未能自动清理，请检查远端目录。");
    }
    finish(false, message);
}

void SftpCopyJob::finishCanceled()
{
    if (phase_ == Phase::Finished)
        return;
    phase_ = Phase::Finished;
    const int skipped = skipped_;
    QString message = QCoreApplication::translate("zetty", "已取消复制");
    if (cleanupFailed_) {
        message += QCoreApplication::translate("zetty",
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
        QString message = QCoreApplication::translate("zetty", "复制完成");
        if (skipped_ > 0) {
            message += QCoreApplication::translate("zetty", "（跳过 %1 个符号链接或特殊文件）").arg(skipped_);
        }
        finish(true, message);
        return;
    }
    phase_ = Phase::Uploading;
    uploadRemaining_ = files_.size();
    firstError_.clear();
    QPointer<SftpCopyJob> self(this);
    emit self->statusChanged(QCoreApplication::translate("zetty", "正在上传复制文件（共 %1 个）")
                                 .arg(files_.size()));
    if (!self || self->phase_ != Phase::Uploading)
        return;
    const QVector<File> files = self->files_;
    for (const File &file : files) {
        if (!self)
            return;
        if (!self->client_) {
            self->finish(false, QCoreApplication::translate("zetty", "SFTP 连接已关闭"));
            return;
        }
        const SftpRequestId requestId =
            self->client_->uploadFile(file.localPath, file.target, false);
        if (!self || self->phase_ != Phase::Uploading)
            return;
        if (requestId != kInvalidSftpRequestId)
            self->activeTransferIds_.insert(requestId);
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
    sources_.clear();
    files_.clear();
    directories_.clear();
    pendingDirectories_.clear();
    pendingMkdirs_.clear();
    createdFiles_.clear();
    createdDirectories_.clear();
    scanCurrentSource_.clear();
    scanCurrentTarget_.clear();
    scanCurrentDepth_ = 0;
    scanRequestId_ = kInvalidSftpRequestId;
    mkdirRequestId_ = kInvalidSftpRequestId;
    activeTransferIds_.clear();
    cleanupRequestIds_.clear();
    totalScannedBytes_ = 0;
}

} // namespace zetty
