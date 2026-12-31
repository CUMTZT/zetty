#pragma once

#include "core/PosixError.h"
#include <QCoreApplication>

#include <QByteArray>
#include <QFile>
#include <QFileInfo>
#include <QString>

#include <cerrno>
#include <cstring>

#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace zetty {

/// Reads a regular file while rejecting special files (FIFOs, devices,
/// sockets) and files larger than maxBytes.  Symlinks are followed when their
/// target is a regular file so dotfile-managed configs keep working.  On Unix
/// the descriptor is opened non-blocking and validated with fstat before
/// reading, so a FIFO cannot block the caller and the size limit is enforced
/// on the opened descriptor rather than a stale path-based check.
inline bool readRegularFileBounded(const QString &path, qint64 maxBytes,
                                   QByteArray *out, QString *error = nullptr)
{
    if (out)
        out->clear();
    if (error)
        error->clear();
    if (maxBytes < 0) {
        if (error)
            *error = QCoreApplication::translate("zetty", "文件大小上限无效");
        return false;
    }

#ifdef Q_OS_UNIX
    const QByteArray native = QFile::encodeName(path);
    const int fd = ::open(native.constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        if (error) {
            *error = QCoreApplication::translate("zetty", "无法读取文件 %1：%2")
                         .arg(path, posixErrorString(errno));
        }
        return false;
    }
    struct stat st {};
    if (::fstat(fd, &st) != 0) {
        const int saved = errno;
        ::close(fd);
        if (error) {
            *error = QCoreApplication::translate("zetty", "无法检查文件 %1：%2")
                         .arg(path, posixErrorString(saved));
        }
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        ::close(fd);
        if (error)
            *error = QCoreApplication::translate("zetty", "文件不是普通文件：%1").arg(path);
        return false;
    }
    if (st.st_size < 0 || static_cast<qint64>(st.st_size) > maxBytes) {
        ::close(fd);
        if (error)
            *error = QCoreApplication::translate("zetty", "文件过大：%1（上限 %2 字节）").arg(path).arg(maxBytes);
        return false;
    }
    const int flags = ::fcntl(fd, F_GETFL);
    if (flags >= 0)
        ::fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);

    QByteArray data;
    const qint64 reserve = qMin<qint64>(static_cast<qint64>(st.st_size), maxBytes);
    if (reserve > 0)
        data.reserve(static_cast<int>(qMin<qint64>(reserve, 1024 * 1024)));
    char buffer[64 * 1024];
    for (;;) {
        const ssize_t n = ::read(fd, buffer, sizeof(buffer));
        if (n > 0) {
            if (static_cast<qint64>(data.size()) + n > maxBytes) {
                ::close(fd);
                if (error)
                    *error = QCoreApplication::translate("zetty", "文件过大：%1（上限 %2 字节）")
                                 .arg(path)
                                 .arg(maxBytes);
                return false;
            }
            data.append(buffer, static_cast<int>(n));
            continue;
        }
        if (n == 0)
            break;
        if (errno == EINTR)
            continue;
        const int saved = errno;
        ::close(fd);
        if (error) {
            *error = QCoreApplication::translate("zetty", "读取文件 %1 失败：%2")
                         .arg(path, posixErrorString(saved));
        }
        return false;
    }
    ::close(fd);
    if (out)
        *out = data;
    return true;
#else
    const QFileInfo info(path);
    if (!info.exists() || info.isSymLink() || !info.isFile()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "文件不是普通文件：%1").arg(path);
        return false;
    }
    if (info.size() > maxBytes) {
        if (error)
            *error = QCoreApplication::translate("zetty", "文件过大：%1（上限 %2 字节）").arg(path).arg(maxBytes);
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) {
            *error = QCoreApplication::translate("zetty", "无法读取文件 %1：%2").arg(path, file.errorString());
        }
        return false;
    }
    const QByteArray data = file.read(maxBytes + 1);
    if (data.size() > maxBytes || file.error() != QFile::NoError) {
        if (error) {
            *error = data.size() > maxBytes
                ? QCoreApplication::translate("zetty", "文件过大：%1（上限 %2 字节）").arg(path).arg(maxBytes)
                : QCoreApplication::translate("zetty", "读取文件 %1 失败：%2").arg(path, file.errorString());
        }
        return false;
    }
    if (out)
        *out = data;
    return true;
#endif
}

/// Bounds a rolling byte tail.  Chunks older than the last maxBytes bytes are
/// discarded without ever allocating an unbounded intermediate buffer.
inline void appendBoundedTail(QByteArray *buffer, const QByteArray &chunk, int maxBytes)
{
    if (!buffer)
        return;
    if (maxBytes <= 0) {
        buffer->clear();
        return;
    }
    if (chunk.size() >= maxBytes) {
        *buffer = chunk.right(maxBytes);
        return;
    }
    if (buffer->size() > maxBytes - chunk.size()) {
        const int keep = maxBytes - chunk.size();
        if (buffer->size() > keep) {
            const int drop = buffer->size() - keep;
            buffer->remove(0, qMin(drop, buffer->size()));
        }
    }
    buffer->append(chunk);
}

} // namespace zetty
