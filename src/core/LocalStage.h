#pragma once

#include "core/PosixError.h"

#include <QFile>
#include <QString>

#include <atomic>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace zerminal {

enum class LocalStagePhase : int {
    Running = 0,
    HandedOff = 1,
    Failed = 2,
    Cancelled = 3,
};

struct LocalStageState {
    // The worker owns cleanup while the phase is Running.  Only
    // Running -> HandedOff transfers ownership to the GUI; a cancellation or
    // failure makes the worker perform the final unlink.
    std::atomic<int> phase{static_cast<int>(LocalStagePhase::Running)};
    // Set only after this task's O_EXCL creation succeeded.  Cleanup paths
    // must never remove a pre-existing file that merely shares our staged
    // path.
    std::atomic<bool> owned{false};
    bool success = false;
    QString error;
    QString sourceMode;
};

inline bool localStageRunning(const LocalStageState &state)
{
    return state.phase.load() == static_cast<int>(LocalStagePhase::Running);
}

inline void failLocalStage(LocalStageState &state)
{
    int expected = static_cast<int>(LocalStagePhase::Running);
    state.phase.compare_exchange_strong(expected, static_cast<int>(LocalStagePhase::Failed));
    state.owned.store(false);
}

/// Copies a regular local source file to a private 0600 stage before any
/// remote transfer starts.  The source is opened with O_NONBLOCK/O_NOFOLLOW
/// and validated through fstat on that same descriptor, so a path replaced
/// after validation cannot redirect the upload.  The stage is only handed to
/// the GUI after O_EXCL creation and a successful copy, which keeps cleanup
/// single-owner in both failure and cancellation paths.
inline void stageLocalRegularFile(const QString &sourcePath, const QString &targetPath,
                                  const std::shared_ptr<LocalStageState> &state)
{
    const QByteArray sourceName = QFile::encodeName(sourcePath);
    const QByteArray targetName = QFile::encodeName(targetPath);
    const int sourceFd = ::open(sourceName.constData(),
                                O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (sourceFd < 0) {
        state->error = QStringLiteral("无法打开本地文件 %1：%2")
                           .arg(sourcePath, posixErrorString(errno));
        failLocalStage(*state);
        return;
    }
    struct stat st {};
    if (::fstat(sourceFd, &st) != 0) {
        const int saved = errno;
        state->error = QStringLiteral("无法检查本地文件 %1：%2")
                           .arg(sourcePath, posixErrorString(saved));
        ::close(sourceFd);
        failLocalStage(*state);
        return;
    }
    if (!S_ISREG(st.st_mode)) {
        state->error = QStringLiteral("只能上传普通文件：%1").arg(sourcePath);
        ::close(sourceFd);
        failLocalStage(*state);
        return;
    }
    // Ordinary put() only carries the rwx bits; do not propagate setuid,
    // setgid or sticky bits to a newly created remote file.
    state->sourceMode = QString::number(static_cast<qulonglong>(st.st_mode & 0777), 8)
                            .rightJustified(3, QLatin1Char('0'));
    const int sourceFlags = ::fcntl(sourceFd, F_GETFL);
    if (sourceFlags >= 0)
        ::fcntl(sourceFd, F_SETFL, sourceFlags & ~O_NONBLOCK);
    if (!localStageRunning(*state)) {
        state->error = QStringLiteral("传输已取消");
        ::close(sourceFd);
        failLocalStage(*state);
        return;
    }

    const int targetFd = ::open(targetName.constData(),
                                O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (targetFd < 0) {
        state->error = QStringLiteral("无法创建本地暂存文件：%1")
                           .arg(posixErrorString(errno));
        ::close(sourceFd);
        failLocalStage(*state);
        return;
    }
    state->owned.store(true);
    if (::fchmod(targetFd, 0600) != 0) {
        const int saved = errno;
        state->error = QStringLiteral("无法设置本地暂存文件权限：%1")
                           .arg(posixErrorString(saved));
        ::close(targetFd);
        ::close(sourceFd);
        ::unlink(targetName.constData());
        failLocalStage(*state);
        return;
    }

    bool success = true;
    QString error;
    std::vector<char> buffer(64 * 1024);
    while (localStageRunning(*state)) {
        const ssize_t readCount =
            ::read(sourceFd, buffer.data(), buffer.size());
        if (readCount > 0) {
            const char *data = buffer.data();
            qint64 remaining = readCount;
            while (remaining > 0 && localStageRunning(*state)) {
                const ssize_t written = ::write(targetFd, data, static_cast<size_t>(remaining));
                if (written > 0) {
                    data += written;
                    remaining -= written;
                    continue;
                }
                if (written < 0 && errno == EINTR)
                    continue;
                error = written < 0
                    ? QStringLiteral("写入本地暂存文件失败：%1")
                          .arg(posixErrorString(errno))
                    : QStringLiteral("写入本地暂存文件失败：写入返回 0");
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
                    .arg(posixErrorString(errno));
        success = false;
        break;
    }
    if (!localStageRunning(*state)) {
        success = false;
        error = QStringLiteral("传输已取消");
    }
    ::close(sourceFd);
    if (::close(targetFd) != 0 && success) {
        error = QStringLiteral("关闭本地暂存文件失败：%1")
                    .arg(posixErrorString(errno));
        success = false;
    }
    if (!success) {
        ::unlink(targetName.constData());
        state->error = error;
        failLocalStage(*state);
        return;
    }

    // Publish the non-atomic result before the release/acq_rel store that
    // hands ownership to the GUI thread.
    state->success = true;
    int expected = static_cast<int>(LocalStagePhase::Running);
    if (state->phase.compare_exchange_strong(expected,
                                             static_cast<int>(LocalStagePhase::HandedOff),
                                             std::memory_order_acq_rel,
                                             std::memory_order_acquire)) {
        return;
    }
    state->success = false;
    ::unlink(targetName.constData());
    state->error = QStringLiteral("传输已取消");
    failLocalStage(*state);
}

} // namespace zerminal
