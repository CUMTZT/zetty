#pragma once

#include <QtGlobal>

#include <utility>

#ifdef Q_OS_MACOS
#include <mutex>
#endif

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

namespace zerminal {

#ifdef Q_OS_MACOS
// Darwin has no SOCK_CLOEXEC or accept4. Keep forkpty from inheriting a
// socket between its creation and the subsequent F_SETFD.
inline std::mutex socketForkMutex;
#endif

#ifdef Q_OS_UNIX
/// Move-only RAII wrapper for POSIX file descriptors.
class UniqueFd {
public:
    UniqueFd() noexcept = default;
    explicit UniqueFd(int fd) noexcept
        : fd_(fd)
    {
    }
    ~UniqueFd() noexcept { reset(); }

    UniqueFd(const UniqueFd &) = delete;
    UniqueFd &operator=(const UniqueFd &) = delete;

    UniqueFd(UniqueFd &&other) noexcept
        : fd_(std::exchange(other.fd_, -1))
    {
    }
    UniqueFd &operator=(UniqueFd &&other) noexcept
    {
        if (this != &other)
            reset(other.release());
        return *this;
    }

    int get() const noexcept { return fd_; }
    bool isValid() const noexcept { return fd_ >= 0; }
    explicit operator bool() const noexcept { return isValid(); }

    int release() noexcept { return std::exchange(fd_, -1); }

    int reset(int fd = -1) noexcept
    {
        int closeResult = 0;
        if (fd_ >= 0) {
            closeResult = ::close(fd_);
            fd_ = -1;
        }
        fd_ = fd;
        return closeResult;
    }

private:
    int fd_ = -1;
};
#endif

} // namespace zerminal
