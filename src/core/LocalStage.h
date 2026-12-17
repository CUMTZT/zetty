#pragma once

#include <QFile>
#include <QString>

#include <atomic>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

namespace zerminal {

struct LocalStageState {
    std::atomic<bool> cancelled{false};
    // Set only after this task's O_EXCL creation succeeded.  Cleanup paths
    // must never remove a pre-existing file that merely shares our staged
    // path.
    std::atomic<bool> owned{false};
    bool success = false;
    QString error;
    QString sourceMode;
};

/// Copies a regular local source file to a private 0600 stage before any
/// remote transfer starts.  The source is opened with O_NONBLOCK/O_NOFOLLOW
/// and validated through fstat on that same descriptor, so a path replaced
/// after validation cannot redirect the upload.  The stage is only reported
/// as owned after O_EXCL creation succeeds.
inline void stageLocalRegularFile(const QString &sourcePath, const QString &targetPath,
                                  const std::shared_ptr<LocalStageState> &state)
{
    const QByteArray sourceName = QFile::encodeName(sourcePath);
    const QByteArray targetName = QFile::encodeName(targetPath);
    const int sourceFd = ::open(sourceName.constData(),
                                O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (sourceFd < 0) {
        state->error = QStringLiteral("无法打开本地文件 %1：%2")
                           .arg(sourcePath, QString::fromLocal8Bit(std::strerror(errno)));
        return;
    }
    struct stat st;
    if (::fstat(sourceFd, &st) != 0) {
        state->error = QStringLiteral("无法检查本地文件 %1：%2")
                           .arg(sourcePath, QString::fromLocal8Bit(std::strerror(errno)));
        ::close(sourceFd);
        return;
    }
    if (!S_ISREG(st.st_mode)) {
        state->error = QStringLiteral("只能上传普通文件：%1").arg(sourcePath);
        ::close(sourceFd);
        return;
    }
    // Ordinary put() only carries the rwx bits; do not propagate setuid,
    // setgid or sticky bits to a newly created remote file.
    state->sourceMode = QString::number(static_cast<qulonglong>(st.st_mode & 0777), 8)
                            .rightJustified(3, QLatin1Char('0'));
    const int sourceFlags = ::fcntl(sourceFd, F_GETFL);
    if (sourceFlags >= 0)
        ::fcntl(sourceFd, F_SETFL, sourceFlags & ~O_NONBLOCK);
    if (state->cancelled.load()) {
        state->error = QStringLiteral("传输已取消");
        ::close(sourceFd);
        return;
    }

    const int targetFd = ::open(targetName.constData(),
                                O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (targetFd < 0) {
        state->error = QStringLiteral("无法创建本地暂存文件：%1")
                           .arg(QString::fromLocal8Bit(std::strerror(errno)));
        ::close(sourceFd);
        return;
    }
    state->owned.store(true);
    if (::fchmod(targetFd, 0600) != 0) {
        state->error = QStringLiteral("无法设置本地暂存文件权限：%1")
                           .arg(QString::fromLocal8Bit(std::strerror(errno)));
        ::close(targetFd);
        ::close(sourceFd);
        ::unlink(targetName.constData());
        return;
    }

    bool success = true;
    QString error;
    char buffer[64 * 1024];
    while (!state->cancelled.load()) {
        const ssize_t readCount = ::read(sourceFd, buffer, sizeof(buffer));
        if (readCount > 0) {
            const char *data = buffer;
            qint64 remaining = readCount;
            while (remaining > 0 && !state->cancelled.load()) {
                const ssize_t written = ::write(targetFd, data, static_cast<size_t>(remaining));
                if (written > 0) {
                    data += written;
                    remaining -= written;
                    continue;
                }
                if (written < 0 && errno == EINTR)
                    continue;
                error = QStringLiteral("写入本地暂存文件失败：%1")
                            .arg(QString::fromLocal8Bit(std::strerror(errno)));
                success = false;
                break;
            }
            if (!success)
                break;
            continue;
        }
        if (readCount == 0)
            break;
        if (errno == EINTR)
            continue;
        error = QStringLiteral("读取本地文件失败：%1")
                    .arg(QString::fromLocal8Bit(std::strerror(errno)));
        success = false;
        break;
    }
    if (state->cancelled.load()) {
        success = false;
        error = QStringLiteral("传输已取消");
    }
    ::close(sourceFd);
    if (::close(targetFd) != 0 && success) {
        success = false;
        error = QStringLiteral("关闭本地暂存文件失败：%1")
                    .arg(QString::fromLocal8Bit(std::strerror(errno)));
    }
    if (!success) {
        ::unlink(targetName.constData());
        state->error = error;
        return;
    }
    state->success = true;
}

} // namespace zerminal
