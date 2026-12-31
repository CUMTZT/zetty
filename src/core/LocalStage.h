#pragma once

#include "core/PosixError.h"
#include <QCoreApplication>
#include "core/PrivateFile.h"

#include <QFile>
#include <QString>

#include <atomic>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <vector>
#ifdef Q_OS_WIN
#include <QDir>
#include <io.h>
#include <windows.h>
#include <system_error>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace zetty {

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

// Validate the opened handle, not just the path. Neither upload backend may
// follow a last-component symlink/reparse point or block reading a FIFO.
inline bool openLocalRegularFile(const QString &path, QFile *file, QString *mode, QString *error)
{
#ifdef Q_OS_WIN
    const std::wstring name = QDir::toNativeSeparators(path).toStdWString();
    HANDLE handle = CreateFileW(name.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        const auto message = std::system_category().message(GetLastError());
        *error = QCoreApplication::translate("zetty", "无法打开本地文件 %1：%2")
                     .arg(path, QString::fromLocal8Bit(message.c_str()));
        return false;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileType(handle) != FILE_TYPE_DISK || !GetFileInformationByHandle(handle, &info)
        || (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        CloseHandle(handle);
        *error = QCoreApplication::translate("zetty", "只能上传普通文件：%1").arg(path);
        return false;
    }
    const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(handle), _O_RDONLY | _O_BINARY);
    if (fd < 0) {
        CloseHandle(handle);
        *error = QCoreApplication::translate("zetty", "无法读取本地文件：%1").arg(path);
        return false;
    }
    if (mode)
        *mode = QStringLiteral("644");
#else
    const int fd = ::open(QFile::encodeName(path).constData(),
                          O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        *error = QCoreApplication::translate("zetty", "无法打开本地文件 %1：%2")
                     .arg(path, posixErrorString(errno));
        return false;
    }
    struct stat st;
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(fd);
        *error = QCoreApplication::translate("zetty", "只能上传普通文件：%1").arg(path);
        return false;
    }
    if (mode)
        *mode = QString::number(static_cast<qulonglong>(st.st_mode & 0777), 8)
                    .rightJustified(3, QLatin1Char('0'));
    const int flags = ::fcntl(fd, F_GETFL);
    if (flags >= 0)
        ::fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
#endif
    if (file->open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle))
        return true;
#ifdef Q_OS_WIN
    _close(fd);
#else
    ::close(fd);
#endif
    *error = QCoreApplication::translate("zetty", "无法读取本地文件 %1：%2").arg(path, file->errorString());
    return false;
}

// Create the stage exclusively. Never remove another transfer's file if
// creation fails; only a successful hand-off transfers ownership to the GUI.
inline void stageLocalRegularFile(const QString &sourcePath, const QString &targetPath,
                                  const std::shared_ptr<LocalStageState> &state)
{
    QFile source;
    if (!openLocalRegularFile(sourcePath, &source, &state->sourceMode, &state->error)) {
        failLocalStage(*state);
        return;
    }
    if (!localStageRunning(*state)) {
        state->error = QCoreApplication::translate("zetty", "传输已取消");
        failLocalStage(*state);
        return;
    }

    QFile target(targetPath);
#ifdef Q_OS_WIN
    if (!target.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        state->error = QCoreApplication::translate("zetty", "无法创建本地暂存文件：%1").arg(target.errorString());
        failLocalStage(*state);
        return;
    }
    if (!makePrivate(target, &state->error)) {
        target.remove();
        failLocalStage(*state);
        return;
    }
#else
    const int targetFd = ::open(QFile::encodeName(targetPath).constData(),
                                O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (targetFd < 0) {
        state->error = QCoreApplication::translate("zetty", "无法创建本地暂存文件：%1")
                           .arg(posixErrorString(errno));
        failLocalStage(*state);
        return;
    }
    if (::fchmod(targetFd, 0600) != 0 || !target.open(targetFd, QIODevice::WriteOnly)) {
        state->error = QCoreApplication::translate("zetty", "无法初始化本地暂存文件：%1")
                           .arg(posixErrorString(errno));
        ::close(targetFd);
        QFile::remove(targetPath);
        failLocalStage(*state);
        return;
    }
#endif
    state->owned.store(true);
    std::vector<char> buffer(64 * 1024);
    while (localStageRunning(*state)) {
        const qint64 count = source.read(buffer.data(), buffer.size());
        if (count == 0)
            break;
        if (count < 0) {
            state->error = QCoreApplication::translate("zetty", "读取本地文件失败：%1").arg(source.errorString());
            break;
        }
        if (target.write(buffer.data(), count) != count) {
            state->error = QCoreApplication::translate("zetty", "写入本地暂存文件失败：%1").arg(target.errorString());
            break;
        }
    }
    if (!target.flush() && state->error.isEmpty())
        state->error = QCoreApplication::translate("zetty", "写入本地暂存文件失败：%1").arg(target.errorString());
    target.close();
#ifndef Q_OS_WIN
    if (::close(targetFd) != 0 && state->error.isEmpty())
        state->error = QCoreApplication::translate("zetty", "关闭本地暂存文件失败：%1")
                           .arg(posixErrorString(errno));
#endif
    if (!state->error.isEmpty()) {
        QFile::remove(targetPath);
        failLocalStage(*state);
        return;
    }

    // Publish the result before handing ownership to the GUI thread.
    state->success = true;
    int expected = static_cast<int>(LocalStagePhase::Running);
    if (state->phase.compare_exchange_strong(expected,
                                             static_cast<int>(LocalStagePhase::HandedOff),
                                             std::memory_order_acq_rel,
                                             std::memory_order_acquire)) {
        return;
    }
    state->success = false;
    QFile::remove(targetPath);
    state->error = QCoreApplication::translate("zetty", "传输已取消");
    failLocalStage(*state);
}

} // namespace zetty
