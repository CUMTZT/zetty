#include "core/KnownHostsStore.h"
#include <QCoreApplication>

#include "core/PosixError.h"
#include "core/UnixFd.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>

#ifdef Q_OS_WIN
#include <windows.h>
#include <QScopeGuard>
#include <system_error>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace zetty {

namespace KnownHostsStore {

bool appendEntry(const QString &knownHostsPath, const QString &host, int port,
                 const QString &keyType, const QByteArray &keyBlob, QString *error)
{
    if (knownHostsPath.isEmpty()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "没有配置 known_hosts 路径，无法保存主机密钥");
        return false;
    }
    const QString dir = QFileInfo(knownHostsPath).absolutePath();
    if (!QDir().mkpath(dir)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法创建 known_hosts 目录 %1").arg(dir);
        return false;
    }
    const QString hostField = port == 22
        ? host
        : QStringLiteral("[%1]:%2").arg(host).arg(port);
    QByteArray line;
    line.append(hostField.toUtf8());
    line.append(' ');
    line.append(keyType.toUtf8());
    line.append(' ');
    line.append(keyBlob.toBase64());
    line.append('\n');

#ifdef Q_OS_WIN
    const auto fail = [error, &knownHostsPath](DWORD code) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法更新 known_hosts 文件 %1：%2")
                         .arg(knownHostsPath, QString::fromLocal8Bit(
                             std::system_category().message(code).c_str()));
        return false;
    };
    // Deny concurrent writers and inspect the opened object, never a symlink target.
    HANDLE file = CreateFileW(QDir::toNativeSeparators(knownHostsPath).toStdWString().c_str(),
                              GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                              OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return fail(GetLastError());
    const auto close = qScopeGuard([file] { CloseHandle(file); });
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file, &info))
        return fail(GetLastError());
    if (GetFileType(file) != FILE_TYPE_DISK ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
        return fail(ERROR_INVALID_DATA);
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size))
        return fail(GetLastError());
    DWORD count = 0;
    if (size.QuadPart) {
        LARGE_INTEGER last = size;
        --last.QuadPart;
        char ch = 0;
        if (!SetFilePointerEx(file, last, nullptr, FILE_BEGIN)
            || !ReadFile(file, &ch, 1, &count, nullptr) || count != 1)
            return fail(GetLastError());
        if (ch != '\n')
            line.prepend('\n');
    }
    if (!WriteFile(file, line.constData(), static_cast<DWORD>(line.size()), &count, nullptr)
        || count != line.size() || !FlushFileBuffers(file)) {
        const DWORD code = GetLastError();
        if (SetFilePointerEx(file, size, nullptr, FILE_BEGIN))
            SetEndOfFile(file);
        return fail(code ? code : ERROR_WRITE_FAULT);
    }
#else
    const QByteArray nativePath = QFile::encodeName(knownHostsPath);
    UniqueFd fd;
    bool created = false;
    for (int attempt = 0; attempt < 2; ++attempt) {
        const int rawFd = ::open(nativePath.constData(),
                                 O_RDWR | O_CREAT | O_EXCL | O_APPEND | O_CLOEXEC, 0600);
        if (rawFd >= 0) {
            fd.reset(rawFd);
            created = true;
            break;
        }
        if (errno != EEXIST) {
            if (error)
                *error = QCoreApplication::translate("zetty", "无法写入 known_hosts：%1")
                             .arg(posixErrorString(errno));
            return false;
        }
        const int existingFd = ::open(nativePath.constData(),
                                      O_RDWR | O_APPEND | O_CLOEXEC | O_NOFOLLOW);
        if (existingFd >= 0) {
            fd.reset(existingFd);
            created = false;
            break;
        }
        if (errno == ENOENT && attempt == 0)
            continue;
        if (error)
            *error = QCoreApplication::translate("zetty", "无法写入 known_hosts：%1")
                         .arg(posixErrorString(errno));
        return false;
    }
    if (!fd) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法写入 known_hosts");
        return false;
    }
    int lockResult = 0;
    do {
        lockResult = ::flock(fd.get(), LOCK_EX);
    } while (lockResult != 0 && errno == EINTR);
    if (lockResult != 0) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法锁定 known_hosts：%1").arg(posixErrorString(errno));
        return false;
    }
    struct stat st {};
    if (::fstat(fd.get(), &st) != 0) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法检查 known_hosts：%1").arg(posixErrorString(errno));
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "known_hosts 不是普通文件：%1").arg(knownHostsPath);
        return false;
    }
    const off_t originalSize = st.st_size;
    if (created && ::fchmod(fd.get(), S_IRUSR | S_IWUSR) != 0) {
        if (error)
            *error = QCoreApplication::translate("zetty", "设置 known_hosts 权限失败：%1")
                         .arg(posixErrorString(errno));
        return false;
    }
    bool needsNewline = false;
    if (st.st_size > 0) {
        char last = 0;
        ssize_t readBytes = 0;
        do {
            errno = 0;
            readBytes = ::pread(fd.get(), &last, 1, st.st_size - 1);
        } while (readBytes < 0 && errno == EINTR);
        if (readBytes != 1) {
            const int saved = readBytes == 0 ? EIO : errno;
            if (error)
                *error = QCoreApplication::translate("zetty", "读取 known_hosts 失败：%1")
                             .arg(posixErrorString(saved));
            return false;
        }
        needsNewline = last != '\n';
    }
    if (needsNewline)
        line.prepend('\n');
    const auto restoreSize = [&fd, originalSize]() {
        int truncateResult = 0;
        do {
            truncateResult = ::ftruncate(fd.get(), originalSize);
        } while (truncateResult != 0 && errno == EINTR);
    };
    ssize_t remaining = static_cast<ssize_t>(line.size());
    const char *cursor = line.constData();
    while (remaining > 0) {
        ssize_t written = 0;
        do {
            written = ::write(fd.get(), cursor, static_cast<size_t>(remaining));
        } while (written < 0 && errno == EINTR);
        if (written < 0) {
            const int saved = errno;
            restoreSize();
            if (error)
                *error = QCoreApplication::translate("zetty", "写入 known_hosts 失败：%1")
                             .arg(posixErrorString(saved));
            return false;
        }
        if (written == 0) {
            restoreSize();
            if (error)
                *error = QCoreApplication::translate("zetty", "写入 known_hosts 失败：%1")
                             .arg(posixErrorString(EIO));
            return false;
        }
        cursor += written;
        remaining -= written;
    }
    int syncResult = 0;
    do {
        syncResult = ::fsync(fd.get());
    } while (syncResult != 0 && errno == EINTR);
    if (syncResult != 0) {
        const int saved = errno;
        restoreSize();
        if (error)
            *error = QCoreApplication::translate("zetty", "同步 known_hosts 失败：%1").arg(posixErrorString(saved));
        return false;
    }
    if (fd.reset() != 0) {
        if (error)
            *error = QCoreApplication::translate("zetty", "关闭 known_hosts 失败：%1").arg(posixErrorString(errno));
        return false;
    }
#endif
    return true;
}

} // namespace KnownHostsStore

} // namespace zetty
