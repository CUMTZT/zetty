#pragma once

#include "core/SftpSearchEngine.h"
#include "core/SftpTypes.h"

#include <QString>

#include <utility>
#include <variant>

namespace zerminal {

enum class SftpConnectionState {
    Disconnected,
    Connecting,
    Ready,
    Reconnecting,
    Closed,
};

struct SftpIdleWork {};

struct SftpNavigatingWork {
    QString requestedPath;
    SftpRequestId requestId = kInvalidSftpRequestId;
};

struct SftpSearchingWork {
    QString pattern;
    SftpSearchMode mode = SftpSearchMode::Substring;
    bool recursive = true;
};

struct SftpCopyWork {
    int sourceCount = 0;
};

struct SftpDirectoryDownloadWork {
    QString remoteRoot;
    QString localRoot;
    int skipped = 0;
};

struct SftpDirectoryUploadWork {
    QString localDirectory;
    QString remoteDirectory;
    bool scanning = false;
    int skipped = 0;
};

struct SftpDeleteWork {
    int totalCount = 0;
    int remaining = 0;
    bool setupComplete = false;
};

struct SftpPermissionWork {
    int totalCount = 0;
    int remaining = 0;
    bool setupComplete = false;
};

struct SftpTransferWork {
    int total = 0;
    int remaining = 0;
    bool uploads = false;
    bool cancelRequested = false;
    SftpRequestId requestId = kInvalidSftpRequestId;
};

struct SftpResolvingLinkWork {
    QString remotePath;
    SftpRequestId requestId = kInvalidSftpRequestId;
};

struct SftpMovingWork {
    QString sourcePath;
    QString destinationPath;
    SftpRequestId requestId = kInvalidSftpRequestId;
};

using SftpActiveWork =
    std::variant<SftpIdleWork, SftpNavigatingWork, SftpSearchingWork,
                 SftpCopyWork, SftpDirectoryDownloadWork,
                 SftpDirectoryUploadWork, SftpDeleteWork,
                 SftpPermissionWork, SftpTransferWork, SftpResolvingLinkWork,
                 SftpMovingWork>;

/// Pure state holder for SftpPanel's connection and mutually exclusive work
/// modes.  Replacing independent booleans with a std::variant makes invalid
/// combinations unrepresentable while keeping the panel's state logic
/// testable without QtWidgets.
class SftpOperationCoordinator {
public:
    SftpConnectionState connectionState() const noexcept
    {
        return connectionState_;
    }
    void setConnectionState(SftpConnectionState state);

    bool isConnected() const noexcept
    {
        return connectionState_ == SftpConnectionState::Ready;
    }
    bool isConnecting() const noexcept
    {
        return connectionState_ == SftpConnectionState::Connecting;
    }
    bool isReconnecting() const noexcept
    {
        return connectionState_ == SftpConnectionState::Reconnecting;
    }
    bool isClosed() const noexcept
    {
        return connectionState_ == SftpConnectionState::Closed;
    }
    bool isBusy() const noexcept
    {
        return !isIdle() || isConnecting() || isReconnecting();
    }
    bool canStartOperation() const noexcept
    {
        return isConnected() && isIdle();
    }

    const SftpActiveWork &work() const noexcept { return work_; }
    bool isIdle() const noexcept
    {
        return std::holds_alternative<SftpIdleWork>(work_);
    }
    bool hasActiveWork() const noexcept { return !isIdle(); }
    void finishWork();
    void reset();

    template <typename T>
    bool is() const noexcept
    {
        return std::holds_alternative<T>(work_);
    }

    template <typename T>
    const T *workAs() const noexcept
    {
        return std::get_if<T>(&work_);
    }

    template <typename T>
    T *workAs() noexcept
    {
        return std::get_if<T>(&work_);
    }

    template <typename T>
    T &beginWork(T work)
    {
        work_.emplace<T>(std::move(work));
        return std::get<T>(work_);
    }

private:
    SftpConnectionState connectionState_ = SftpConnectionState::Disconnected;
    SftpActiveWork work_ = SftpIdleWork{};
};

} // namespace zerminal
