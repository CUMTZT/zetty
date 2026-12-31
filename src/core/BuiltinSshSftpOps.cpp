#include "core/LocalStage.h"
#include "core/BuiltinSshInternal.h"

#include "core/SftpPathUtils.h"
#include "core/SftpTransfer.h"
#include "core/UnixFd.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QThread>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <limits>
#include <QCoreApplication>

namespace zetty {

using namespace builtin_ssh;

void BuiltinSshWorker::listSftpDirectory(const QString &path, bool resolveSymlinks,
                                         SftpRequestId requestId)
{
    if (finished_ || session_->cancelled.load())
        return;
    if (!sftp_) {
        emit sftpDirectoryListed(path, SftpEntryList(),
                                 QCoreApplication::translate("zetty", "SFTP 会话尚未连接"), requestId);
        return;
    }
    const QByteArray encodedPath = path.toUtf8();
    LIBSSH2_SFTP_HANDLE *handle = libssh2_sftp_open_ex(
        sftp_, encodedPath.constData(), static_cast<unsigned int>(encodedPath.size()),
        0, 0, LIBSSH2_SFTP_OPENDIR);
    if (!handle) {
        emit sftpDirectoryListed(path, SftpEntryList(),
                                 sftpError(finalSession_, sftp_,
                                           QCoreApplication::translate("zetty", "无法读取目录 %1").arg(path)), requestId);
        return;
    }

    SftpEntryList entries;
    QString error;
    while (!session_->cancelled.load()) {
        char nameBuffer[4096];
        LIBSSH2_SFTP_ATTRIBUTES attrs;
        std::memset(&attrs, 0, sizeof(attrs));
        const int count = libssh2_sftp_readdir_ex(handle, nameBuffer, sizeof(nameBuffer),
                                                  nullptr, 0, &attrs);
        if (count > 0) {
            const QString name = QString::fromUtf8(nameBuffer, count);
            if (name == QLatin1String(".") || name == QLatin1String(".."))
                continue;
            if (entries.size() >= 200000) {
                error = QCoreApplication::translate("zetty", "目录条目数量超过上限（200000）：%1").arg(path);
                break;
            }
            SftpEntry entry;
            entry.name = name;
            if (attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) {
                entry.permissions = attrs.permissions;
                entry.isDirectory = LIBSSH2_SFTP_S_ISDIR(attrs.permissions);
                entry.isSymlink = LIBSSH2_SFTP_S_ISLNK(attrs.permissions);
                entry.isRegularFile = LIBSSH2_SFTP_S_ISREG(attrs.permissions);
            }
            if (attrs.flags & LIBSSH2_SFTP_ATTR_SIZE)
                entry.size = attrs.filesize;
            if (attrs.flags & LIBSSH2_SFTP_ATTR_ACMODTIME)
                entry.mtime = static_cast<quint32>(attrs.mtime);
            entries.append(entry);
            continue;
        }
        if (count == 0)
            break;
        error = sftpError(finalSession_, sftp_,
                          QCoreApplication::translate("zetty", "读取目录 %1 失败").arg(path));
        break;
    }
    libssh2_sftp_close(handle);
    if (error.isEmpty() && resolveSymlinks && !session_->cancelled.load()) {
        for (SftpEntry &entry : entries) {
            if (!entry.isSymlink)
                continue;
            const QByteArray encodedChild = joinRemotePath(path, entry.name).toUtf8();
            LIBSSH2_SFTP_ATTRIBUTES targetAttrs;
            std::memset(&targetAttrs, 0, sizeof(targetAttrs));
            if (libssh2_sftp_stat_ex(
                    sftp_, encodedChild.constData(),
                    static_cast<unsigned int>(encodedChild.size()),
                    LIBSSH2_SFTP_STAT, &targetAttrs) == 0
                && (targetAttrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS)
                && LIBSSH2_SFTP_S_ISDIR(targetAttrs.permissions)) {
                entry.isDirectory = true;
                entry.isRegularFile = false;
            }
            if (session_->cancelled.load())
                break;
        }
    }
    if (!session_->cancelled.load())
        emit sftpDirectoryListed(path, entries, error, requestId);
}

void BuiltinSshWorker::resolveSftpPath(const QString &path, SftpRequestId requestId)
{
    if (finished_ || session_->cancelled.load())
        return;
    if (!sftp_) {
        emit sftpPathResolved(path, false, QCoreApplication::translate("zetty", "SFTP 会话尚未连接"), requestId);
        return;
    }
    const QByteArray encoded = path.toUtf8();
    LIBSSH2_SFTP_ATTRIBUTES attrs;
    std::memset(&attrs, 0, sizeof(attrs));
    if (libssh2_sftp_stat_ex(sftp_, encoded.constData(),
                             static_cast<unsigned int>(encoded.size()),
                             LIBSSH2_SFTP_STAT, &attrs) != 0) {
        emit sftpPathResolved(
            path, false,
            sftpError(finalSession_, sftp_,
                      QCoreApplication::translate("zetty", "无法解析符号链接 %1").arg(path)), requestId);
        return;
    }
    if (!(attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS)) {
        emit sftpPathResolved(path, false,
                              QCoreApplication::translate("zetty", "无法确认符号链接目标类型：%1").arg(path), requestId);
        return;
    }
    emit sftpPathResolved(path, LIBSSH2_SFTP_S_ISDIR(attrs.permissions), QString(), requestId);
}

void BuiltinSshWorker::uploadSftpFile(const QString &localPath, const QString &remotePath,
                                      bool allowOverwrite, quint64 transferId,
                                      const QString &tempRemotePath, bool resume,
                                      bool keepTempOnFailure, SftpRequestId requestId)
{
    if (finished_ || session_->cancelled.load())
        return;
    auto fail = [this, &localPath, &remotePath, requestId](const QString &message) {
        emit sftpTransferFinished(false, localPath, remotePath, message, requestId);
    };
    if (sftpTransferCanceled(transferId)) {
        fail(QCoreApplication::translate("zetty", "传输已取消"));
        return;
    }
    if (!sftp_) {
        fail(QCoreApplication::translate("zetty", "SFTP 会话尚未连接"));
        return;
    }
    const QByteArray encodedTarget = remotePath.toUtf8();
    auto statTarget = [this, &remotePath](const QByteArray &encoded,
                                         LIBSSH2_SFTP_ATTRIBUTES *attrs,
                                         bool *exists, QString *statError) {
        std::memset(attrs, 0, sizeof(*attrs));
        const int rc = libssh2_sftp_stat_ex(
            sftp_, encoded.constData(), static_cast<unsigned int>(encoded.size()),
            LIBSSH2_SFTP_LSTAT, attrs);
        if (rc == 0) {
            *exists = true;
            return true;
        }
        if (libssh2_sftp_last_error(sftp_) == LIBSSH2_FX_NO_SUCH_FILE) {
            *exists = false;
            return true;
        }
        *statError = sftpError(finalSession_, sftp_,
                               QCoreApplication::translate("zetty", "无法检查远端目标 %1").arg(remotePath));
        return false;
    };

    LIBSSH2_SFTP_ATTRIBUTES targetAttrs;
    bool targetExists = false;
    QString targetError;
    if (!statTarget(encodedTarget, &targetAttrs, &targetExists, &targetError)) {
        fail(targetError);
        return;
    }
    if (targetExists) {
        if (!(targetAttrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS)) {
            fail(QCoreApplication::translate("zetty", "无法确认远端目标类型：%1").arg(remotePath));
            return;
        }
        if (LIBSSH2_SFTP_S_ISDIR(targetAttrs.permissions)) {
            fail(QCoreApplication::translate("zetty", "远端目标是目录，无法用文件覆盖：%1").arg(remotePath));
            return;
        }
        if (!LIBSSH2_SFTP_S_ISREG(targetAttrs.permissions)) {
            fail(QCoreApplication::translate("zetty", "远端目标不是普通文件，拒绝覆盖：%1").arg(remotePath));
            return;
        }
        if (!allowOverwrite) {
            fail(QCoreApplication::translate("zetty", "远端文件已存在，未确认覆盖：%1").arg(remotePath));
            return;
        }
    }

    QFile source;
    QString openError;
    if (!openLocalRegularFile(localPath, &source, nullptr, &openError)) {
        fail(openError);
        return;
    }
    const qint64 total = qMax<qint64>(0, source.size());
    const long tempMode = targetExists
        ? static_cast<long>(targetAttrs.permissions & 07777) : 0644L;
    const QString tempRemote =
        tempRemotePath.isEmpty() ? transferTempPath(remotePath) : tempRemotePath;
    const QByteArray encodedTempRemote = tempRemote.toUtf8();
    auto cleanupTemp = [this, &encodedTempRemote]() {
        libssh2_sftp_unlink_ex(sftp_, encodedTempRemote.constData(),
                               static_cast<unsigned int>(encodedTempRemote.size()));
    };
    auto transferCanceled = [this, transferId]() {
        return finished_ || session_->cancelled.load()
            || sftpTransferCanceled(transferId);
    };

    QString error;
    bool success = false;
    for (int attempt = 0; attempt <= kSftpTransferMaxRetries; ++attempt) {
        if (transferCanceled()) {
            error = QCoreApplication::translate("zetty", "传输已取消");
            break;
        }
        bool attemptSuccess = true;
        bool retryable = false;
        qint64 offset = 0;
        if (resume || attempt > 0) {
            LIBSSH2_SFTP_ATTRIBUTES tempAttrs;
            std::memset(&tempAttrs, 0, sizeof(tempAttrs));
            const int rc = libssh2_sftp_stat_ex(
                sftp_, encodedTempRemote.constData(),
                static_cast<unsigned int>(encodedTempRemote.size()),
                LIBSSH2_SFTP_LSTAT, &tempAttrs);
            if (rc != 0) {
                if (libssh2_sftp_last_error(sftp_) != LIBSSH2_FX_NO_SUCH_FILE) {
                    error = sftpError(finalSession_, sftp_,
                                      QCoreApplication::translate("zetty", "无法检查上传临时文件 %1").arg(remotePath));
                    attemptSuccess = false;
                    retryable = true;
                }
            } else if (!(tempAttrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS)
                       || !(tempAttrs.flags & LIBSSH2_SFTP_ATTR_SIZE)
                       || !LIBSSH2_SFTP_S_ISREG(tempAttrs.permissions)
                       || static_cast<quint64>(tempAttrs.filesize)
                              > static_cast<quint64>(total)) {
                error = QCoreApplication::translate("zetty", "上传临时文件状态异常：%1").arg(remotePath);
                attemptSuccess = false;
                retryable = false;
            } else {
                offset = static_cast<qint64>(tempAttrs.filesize);
            }
        }

        LIBSSH2_SFTP_HANDLE *handle = nullptr;
        if (attemptSuccess) {
            unsigned long flags = LIBSSH2_FXF_WRITE | LIBSSH2_FXF_CREAT;
            if (offset == 0)
                flags |= LIBSSH2_FXF_TRUNC;
            handle = libssh2_sftp_open_ex(
                sftp_, encodedTempRemote.constData(),
                static_cast<unsigned int>(encodedTempRemote.size()), flags, tempMode,
                LIBSSH2_SFTP_OPENFILE);
            if (!handle) {
                error = sftpError(finalSession_, sftp_,
                                  QCoreApplication::translate("zetty", "无法创建远程文件 %1").arg(remotePath));
                attemptSuccess = false;
                retryable = true;
            } else if (offset > 0) {
                if (!source.seek(offset)) {
                    error = QCoreApplication::translate("zetty", "定位本地文件失败：%1")
                                .arg(source.errorString());
                    attemptSuccess = false;
                    retryable = false;
                } else {
                    libssh2_sftp_seek64(handle, offset);
                }
            }
        }

        qint64 done = offset;
        emit sftpTransferProgress(localPath, remotePath, done, total, requestId);
        if (attemptSuccess) {
            QElapsedTimer throttle;
            throttle.start();
            char buffer[64 * 1024];
            while (!transferCanceled()) {
                const qint64 readCount = source.read(buffer, sizeof(buffer));
                if (readCount < 0) {
                    error = QCoreApplication::translate("zetty", "读取本地文件失败：%1")
                                .arg(source.errorString());
                    attemptSuccess = false;
                    break;
                }
                if (readCount == 0)
                    break;
                const char *data = buffer;
                qint64 remaining = readCount;
                while (remaining > 0) {
                    if (transferCanceled()) {
                        attemptSuccess = false;
                        error = QCoreApplication::translate("zetty", "传输已取消");
                        break;
                    }
                    const ssize_t written = libssh2_sftp_write(
                        handle, data, static_cast<size_t>(remaining));
                    if (written > 0) {
                        data += written;
                        remaining -= written;
                        done += written;
                        continue;
                    }
                    if (written == LIBSSH2_ERROR_EAGAIN) {
                        QThread::msleep(5);
                        continue;
                    }
                    error = sftpError(finalSession_, sftp_,
                                      QCoreApplication::translate("zetty", "上传 %1 失败").arg(remotePath));
                    attemptSuccess = false;
                    retryable = true;
                    break;
                }
                if (!attemptSuccess)
                    break;
                if (throttle.elapsed() >= 100) {
                    emit sftpTransferProgress(localPath, remotePath, done, total, requestId);
                    throttle.restart();
                }
            }
            if (attemptSuccess && transferCanceled()) {
                attemptSuccess = false;
                error = QCoreApplication::translate("zetty", "传输已取消");
            }
            if (attemptSuccess && done != total) {
                attemptSuccess = false;
                retryable = false;
                error = QCoreApplication::translate("zetty", "本地文件在传输期间发生变化：%1").arg(localPath);
            }
        }

        const int closeResult = handle ? libssh2_sftp_close(handle) : 0;
        if (attemptSuccess && closeResult != 0) {
            attemptSuccess = false;
            retryable = true;
            error = sftpError(finalSession_, sftp_,
                              QCoreApplication::translate("zetty", "关闭上传临时文件失败：%1").arg(remotePath));
        }
        if (attemptSuccess) {
            success = true;
            break;
        }
        if (retryable && attempt < kSftpTransferMaxRetries && !transferCanceled()) {
            emit sftpTransferRetrying(localPath, remotePath, attempt + 1,
                                      kSftpTransferMaxRetries, error, requestId);
            continue;
        }
        break;
    }
    source.close();
    if (success && transferCanceled()) {
        success = false;
        error = QCoreApplication::translate("zetty", "传输已取消");
    }
    if (!success) {
        if (!keepTempOnFailure || !isTransientSftpConnectionError(error))
            cleanupTemp();
        emit sftpTransferFinished(false, localPath, remotePath, error, requestId);
        return;
    }
    if (success) {
        LIBSSH2_SFTP_ATTRIBUTES currentAttrs;
        bool currentExists = false;
        QString statError;
        if (!statTarget(encodedTarget, &currentAttrs, &currentExists, &statError)) {
            success = false;
            error = statError;
        } else if (currentExists) {
            if (!(currentAttrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS)) {
                success = false;
                error = QCoreApplication::translate("zetty", "无法确认远端目标类型：%1").arg(remotePath);
            } else if (LIBSSH2_SFTP_S_ISDIR(currentAttrs.permissions)) {
                success = false;
                error = QCoreApplication::translate("zetty", "远端目标是目录，无法用文件覆盖：%1").arg(remotePath);
            } else if (!LIBSSH2_SFTP_S_ISREG(currentAttrs.permissions)) {
                success = false;
                error = QCoreApplication::translate("zetty", "远端目标不是普通文件，拒绝覆盖：%1").arg(remotePath);
            } else if (!allowOverwrite) {
                success = false;
                error = QCoreApplication::translate("zetty", "远端文件已存在，未确认覆盖：%1").arg(remotePath);
            } else {
                LIBSSH2_SFTP_ATTRIBUTES perms;
                std::memset(&perms, 0, sizeof(perms));
                perms.flags = LIBSSH2_SFTP_ATTR_PERMISSIONS;
                perms.permissions = currentAttrs.permissions & 07777;
                if (libssh2_sftp_stat_ex(
                        sftp_, encodedTempRemote.constData(),
                        static_cast<unsigned int>(encodedTempRemote.size()),
                        LIBSSH2_SFTP_SETSTAT, &perms) != 0) {
                    success = false;
                    error = sftpError(finalSession_, sftp_,
                                      QCoreApplication::translate("zetty", "无法保留远端文件权限 %1").arg(remotePath));
                } else if (libssh2_sftp_rename_ex(
                               sftp_, encodedTempRemote.constData(),
                               static_cast<unsigned int>(encodedTempRemote.size()),
                               encodedTarget.constData(),
                               static_cast<unsigned int>(encodedTarget.size()),
                               LIBSSH2_SFTP_RENAME_OVERWRITE | LIBSSH2_SFTP_RENAME_ATOMIC
                                   | LIBSSH2_SFTP_RENAME_NATIVE) != 0) {
                    success = false;
                    error = sftpError(finalSession_, sftp_,
                                      QCoreApplication::translate("zetty", "无法原子替换远端文件 %1").arg(remotePath));
                }
            }
        } else if (libssh2_sftp_rename_ex(
                       sftp_, encodedTempRemote.constData(),
                       static_cast<unsigned int>(encodedTempRemote.size()),
                       encodedTarget.constData(),
                       static_cast<unsigned int>(encodedTarget.size()), 0) != 0) {
            success = false;
            error = sftpError(finalSession_, sftp_,
                              QCoreApplication::translate("zetty", "无法提交上传文件 %1").arg(remotePath));
        }
    }
    if (!success) {
        if (!keepTempOnFailure || !isTransientSftpConnectionError(error))
            cleanupTemp();
        emit sftpTransferFinished(false, localPath, remotePath, error, requestId);
        return;
    }
    emit sftpTransferProgress(localPath, remotePath, total, total, requestId);
    emit sftpTransferFinished(true, localPath, remotePath, QString(), requestId);
}

void BuiltinSshWorker::downloadSftpFile(const QString &remotePath, const QString &localPath,
                                        bool allowOverwrite, quint64 transferId,
                                        const QString &tempLocalPath, bool resume,
                                        bool keepTempOnFailure, SftpRequestId requestId)
{
    if (finished_ || session_->cancelled.load())
        return;
    auto fail = [this, &remotePath, &localPath, requestId](const QString &message) {
        emit sftpTransferFinished(false, localPath, remotePath, message, requestId);
    };
    if (sftpTransferCanceled(transferId)) {
        fail(QCoreApplication::translate("zetty", "传输已取消"));
        return;
    }
    if (!sftp_) {
        fail(QCoreApplication::translate("zetty", "SFTP 会话尚未连接"));
        return;
    }
    if (!allowOverwrite && QFileInfo::exists(localPath)) {
        fail(QCoreApplication::translate("zetty", "本地文件已存在，未确认覆盖：%1").arg(localPath));
        return;
    }
    const QByteArray encodedRemote = remotePath.toUtf8();
    const QString tempLocal =
        tempLocalPath.isEmpty() ? transferTempPath(QDir::fromNativeSeparators(localPath)) : tempLocalPath;
    auto transferCanceled = [this, transferId]() {
        return finished_ || session_->cancelled.load()
            || sftpTransferCanceled(transferId);
    };
    QString error;
    for (int attempt = 0; attempt <= kSftpTransferMaxRetries; ++attempt) {
        if (transferCanceled()) {
            error = QCoreApplication::translate("zetty", "传输已取消");
            break;
        }
        bool attemptSuccess = true;
        bool retryable = false;
        qint64 offset = 0;
        qint64 total = 0;
        bool totalKnown = false;

        LIBSSH2_SFTP_HANDLE *handle = libssh2_sftp_open_ex(
            sftp_, encodedRemote.constData(),
            static_cast<unsigned int>(encodedRemote.size()),
            LIBSSH2_FXF_READ, 0, LIBSSH2_SFTP_OPENFILE);
        if (!handle) {
            error = sftpError(finalSession_, sftp_,
                              QCoreApplication::translate("zetty", "无法打开远程文件 %1").arg(remotePath));
            attemptSuccess = false;
            retryable = true;
        }
        if (attemptSuccess) {
            LIBSSH2_SFTP_ATTRIBUTES attrs;
            std::memset(&attrs, 0, sizeof(attrs));
            if (libssh2_sftp_fstat_ex(handle, &attrs, 0) == 0
                && (attrs.flags & LIBSSH2_SFTP_ATTR_SIZE)) {
                const quint64 remoteSize = static_cast<quint64>(attrs.filesize);
                total = remoteSize
                        > static_cast<quint64>(std::numeric_limits<qint64>::max())
                    ? std::numeric_limits<qint64>::max()
                    : static_cast<qint64>(remoteSize);
                totalKnown = true;
            }
        }

        QFile local(tempLocal);
        if (attemptSuccess && (resume || attempt > 0)) {
            const QFileInfo tempInfo(tempLocal);
            if (tempInfo.exists()) {
                if (tempInfo.isSymLink() || !tempInfo.isFile()) {
                    error = QCoreApplication::translate("zetty", "下载临时文件不是普通文件：%1").arg(tempLocal);
                    attemptSuccess = false;
                    retryable = false;
                } else {
                    offset = tempInfo.size();
                    if (totalKnown && offset > total) {
                        error = QCoreApplication::translate("zetty", "下载临时文件大于远端文件：%1").arg(localPath);
                        attemptSuccess = false;
                        retryable = false;
                    }
                }
            }
        }
        if (attemptSuccess) {
            const bool resumeFile = (resume || attempt > 0) && offset > 0;
            const QIODevice::OpenMode mode = resumeFile
                ? QIODevice::ReadWrite : (QIODevice::WriteOnly | QIODevice::Truncate);
            if (!local.open(mode)) {
                error = QCoreApplication::translate("zetty", "无法写入本地文件：%1").arg(local.errorString());
                attemptSuccess = false;
                retryable = false;
            } else if (resumeFile) {
                if (!local.seek(offset)) {
                    error = QCoreApplication::translate("zetty", "无法定位本地临时文件：%1").arg(local.errorString());
                    attemptSuccess = false;
                    retryable = false;
                } else {
                    libssh2_sftp_seek64(handle, offset);
                }
            }
        }

        qint64 done = offset;
        emit sftpTransferProgress(localPath, remotePath, done, total, requestId);
        if (attemptSuccess) {
            QElapsedTimer throttle;
            throttle.start();
            char buffer[64 * 1024];
            while (!transferCanceled()) {
                const ssize_t read = libssh2_sftp_read(handle, buffer, sizeof(buffer));
                if (read > 0) {
                    const qint64 written = local.write(buffer, read);
                    if (written != read) {
                        error = QCoreApplication::translate("zetty", "写入本地文件失败：%1")
                                    .arg(local.errorString());
                        attemptSuccess = false;
                        retryable = false;
                        break;
                    }
                    done += read;
                    if (throttle.elapsed() >= 100) {
                        emit sftpTransferProgress(localPath, remotePath, done, total, requestId);
                        throttle.restart();
                    }
                    continue;
                }
                if (read == 0)
                    break;
                if (read == LIBSSH2_ERROR_EAGAIN) {
                    QThread::msleep(5);
                    continue;
                }
                error = sftpError(finalSession_, sftp_,
                                  QCoreApplication::translate("zetty", "下载 %1 失败").arg(remotePath));
                attemptSuccess = false;
                retryable = true;
                break;
            }
            if (attemptSuccess && transferCanceled()) {
                attemptSuccess = false;
                error = QCoreApplication::translate("zetty", "传输已取消");
            }
            if (attemptSuccess && !local.flush()) {
                error = QCoreApplication::translate("zetty", "写入本地文件失败：%1").arg(local.errorString());
                attemptSuccess = false;
                retryable = false;
            }
        }

        if (local.isOpen())
            local.close();
        const int closeResult = handle ? libssh2_sftp_close(handle) : 0;
        if (attemptSuccess && closeResult != 0) {
            error = sftpError(finalSession_, sftp_,
                              QCoreApplication::translate("zetty", "关闭下载临时文件失败：%1").arg(remotePath));
            attemptSuccess = false;
            retryable = true;
        }
        if (attemptSuccess) {
            QString replaceError;
            if (!commitLocalTransferFile(tempLocal, localPath, allowOverwrite,
                                         &replaceError)) {
                error = QCoreApplication::translate("zetty", "无法保存下载文件 %1：%2")
                            .arg(localPath, replaceError);
            } else {
                emit sftpTransferProgress(localPath, remotePath, total, total, requestId);
                emit sftpTransferFinished(true, localPath, remotePath, QString(), requestId);
                return;
            }
        }
        if (retryable && attempt < kSftpTransferMaxRetries && !transferCanceled()) {
            emit sftpTransferRetrying(localPath, remotePath, attempt + 1,
                                      kSftpTransferMaxRetries, error, requestId);
            continue;
        }
        break;
    }
    if (!keepTempOnFailure || !isTransientSftpConnectionError(error))
        QFile::remove(tempLocal);
    emit sftpTransferFinished(false, localPath, remotePath, error, requestId);
}

void BuiltinSshWorker::createSftpDirectory(const QString &path, SftpRequestId requestId)
{
    if (finished_ || session_->cancelled.load())
        return;
    if (!sftp_) {
        emit sftpOperationFinished(QStringLiteral("mkdir"), false, path,
                                   QCoreApplication::translate("zetty", "SFTP 会话尚未连接"), requestId);
        return;
    }
    const QByteArray encodedPath = path.toUtf8();
    const int rc = libssh2_sftp_mkdir_ex(
        sftp_, encodedPath.constData(), static_cast<unsigned int>(encodedPath.size()), 0755);
    if (rc == 0) {
        emit sftpOperationFinished(QStringLiteral("mkdir"), true, path, QString(), requestId);
        return;
    }
    const QString message = sftpError(
        finalSession_, sftp_, QCoreApplication::translate("zetty", "无法创建目录 %1").arg(path));
    LIBSSH2_SFTP_ATTRIBUTES attrs;
    std::memset(&attrs, 0, sizeof(attrs));
    if (libssh2_sftp_stat_ex(sftp_, encodedPath.constData(),
                             static_cast<unsigned int>(encodedPath.size()),
                             LIBSSH2_SFTP_STAT, &attrs) == 0
        && (attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS)
        && LIBSSH2_SFTP_S_ISDIR(attrs.permissions)) {
        emit sftpOperationFinished(QStringLiteral("mkdir"), true, path, QString(), requestId);
        return;
    }
    emit sftpOperationFinished(QStringLiteral("mkdir"), false, path, message, requestId);
}

void BuiltinSshWorker::removeSftpFile(const QString &path, SftpRequestId requestId)
{
    if (finished_ || session_->cancelled.load())
        return;
    if (!sftp_) {
        emit sftpOperationFinished(QStringLiteral("unlink"), false, path,
                                   QCoreApplication::translate("zetty", "SFTP 会话尚未连接"), requestId);
        return;
    }
    const QByteArray encodedPath = path.toUtf8();
    const int rc = libssh2_sftp_unlink_ex(
        sftp_, encodedPath.constData(), static_cast<unsigned int>(encodedPath.size()));
    if (rc == 0)
        emit sftpOperationFinished(QStringLiteral("unlink"), true, path, QString(), requestId);
    else
        emit sftpOperationFinished(QStringLiteral("unlink"), false, path,
                                   sftpError(finalSession_, sftp_,
                                             QCoreApplication::translate("zetty", "无法删除文件 %1").arg(path)), requestId);
}

void BuiltinSshWorker::removeSftpDirectory(const QString &path, SftpRequestId requestId)
{
    if (finished_ || session_->cancelled.load())
        return;
    if (!sftp_) {
        emit sftpOperationFinished(QStringLiteral("rmdir"), false, path,
                                   QCoreApplication::translate("zetty", "SFTP 会话尚未连接"), requestId);
        return;
    }
    const QByteArray encodedPath = path.toUtf8();
    const int rc = libssh2_sftp_rmdir_ex(
        sftp_, encodedPath.constData(), static_cast<unsigned int>(encodedPath.size()));
    if (rc == 0)
        emit sftpOperationFinished(QStringLiteral("rmdir"), true, path, QString(), requestId);
    else
        emit sftpOperationFinished(QStringLiteral("rmdir"), false, path,
                                   sftpError(finalSession_, sftp_,
                                             QCoreApplication::translate("zetty", "无法删除目录 %1").arg(path)), requestId);
}

void BuiltinSshWorker::renameSftpPath(const QString &sourcePath,
                                      const QString &destinationPath,
                                      SftpRequestId requestId)
{
    if (finished_ || session_->cancelled.load())
        return;
    if (!sftp_) {
        emit sftpOperationFinished(QStringLiteral("rename"), false, sourcePath,
                                   QCoreApplication::translate("zetty", "SFTP 会话尚未连接"), requestId);
        return;
    }
    const QByteArray encodedDestination = destinationPath.toUtf8();
    LIBSSH2_SFTP_ATTRIBUTES attributes;
    const int statResult = libssh2_sftp_stat_ex(
        sftp_, encodedDestination.constData(),
        static_cast<unsigned int>(encodedDestination.size()), LIBSSH2_SFTP_LSTAT,
        &attributes);
    if (statResult == 0) {
        emit sftpOperationFinished(
            QStringLiteral("rename"), false, sourcePath,
            QCoreApplication::translate("zetty", "目标名称已存在，未覆盖：%1").arg(destinationPath), requestId);
        return;
    }
    if (libssh2_sftp_last_error(sftp_) != LIBSSH2_FX_NO_SUCH_FILE) {
        emit sftpOperationFinished(
            QStringLiteral("rename"), false, sourcePath,
            sftpError(finalSession_, sftp_,
                      QCoreApplication::translate("zetty", "无法检查目标路径 %1").arg(destinationPath)), requestId);
        return;
    }
    const QByteArray encodedSource = sourcePath.toUtf8();
    const int renameResult = libssh2_sftp_rename_ex(
        sftp_, encodedSource.constData(),
        static_cast<unsigned int>(encodedSource.size()), encodedDestination.constData(),
        static_cast<unsigned int>(encodedDestination.size()), 0);
    if (renameResult == 0)
        emit sftpOperationFinished(QStringLiteral("rename"), true, sourcePath, QString(), requestId);
    else
        emit sftpOperationFinished(
            QStringLiteral("rename"), false, sourcePath,
            sftpError(finalSession_, sftp_,
                      QCoreApplication::translate("zetty", "无法重命名 %1").arg(sourcePath)), requestId);
}

void BuiltinSshWorker::chmodSftpPath(const QString &path, quint32 mode,
                                     SftpRequestId requestId)
{
    if (finished_ || session_->cancelled.load())
        return;
    if (!sftp_) {
        emit sftpOperationFinished(QStringLiteral("chmod"), false, path,
                                   QCoreApplication::translate("zetty", "SFTP 会话尚未连接"), requestId);
        return;
    }
    const QByteArray encodedPath = path.toUtf8();
    LIBSSH2_SFTP_ATTRIBUTES attributes;
    std::memset(&attributes, 0, sizeof(attributes));
    attributes.flags = LIBSSH2_SFTP_ATTR_PERMISSIONS;
    attributes.permissions = mode & 07777;
    const int rc = libssh2_sftp_stat_ex(
        sftp_, encodedPath.constData(), static_cast<unsigned int>(encodedPath.size()),
        LIBSSH2_SFTP_SETSTAT, &attributes);
    if (rc == 0)
        emit sftpOperationFinished(QStringLiteral("chmod"), true, path, QString(), requestId);
    else
        emit sftpOperationFinished(
            QStringLiteral("chmod"), false, path,
            sftpError(finalSession_, sftp_,
                      QCoreApplication::translate("zetty", "无法修改权限 %1").arg(path)), requestId);
}


} // namespace zetty
