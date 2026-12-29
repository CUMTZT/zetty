#pragma once

#include <QString>

#include <cerrno>
#include <cstring>

namespace zerminal {

/// Thread-safe POSIX error formatting.  std::strerror() returns a pointer to
/// a process-wide static buffer and must not be used from worker threads.
inline QString posixErrorString(int error)
{
    char buffer[256] = {};
#if defined(_MSC_VER)
    if (::strerror_s(buffer, sizeof(buffer), error) == 0)
        return QString::fromLocal8Bit(buffer);
    return QStringLiteral("errno %1").arg(error);
#elif defined(_GNU_SOURCE) && defined(__GLIBC__)
    const char *text = ::strerror_r(error, buffer, sizeof(buffer));
    return QString::fromLocal8Bit(text ? text : "");
#else
    if (::strerror_r(error, buffer, sizeof(buffer)) == 0)
        return QString::fromLocal8Bit(buffer);
    return QStringLiteral("errno %1").arg(error);
#endif
}

} // namespace zerminal
