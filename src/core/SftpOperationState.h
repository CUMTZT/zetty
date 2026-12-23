#pragma once

#include "core/LocalUploadPlanner.h"
#include "core/SftpDirectoryDownloadScan.h"
#include "core/SftpSearchEngine.h"
#include "core/SftpTypes.h"

#include <QSet>
#include <QString>
#include <QStringList>

#include <utility>
#include <variant>

namespace zerminal {

class SftpCopyJob;

enum class SftpConnectionState {
    Disconnected,
    Connecting,
    Ready,
    Reconnecting,
    Closed,
};

struct SftpDisplayRefreshState {
    bool active = false;
    bool ownsBusy = false;
    bool releasesBusy = false;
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
    SftpRequestId requestId = kInvalidSftpRequestId;
};

struct SftpCopyWork {
    int sourceCount = 0;
    SftpCopyJob *job = nullptr;
};

struct SftpDirectoryDownloadWork {
    QString remoteRoot;
    QString localRoot;
    int skipped = 0;
    SftpRequestId requestId = kInvalidSftpRequestId;
    SftpDirectoryDownloadScan scan;
};

struct SftpDirectoryUploadWork {
    QString localDirectory;
    QString remoteDirectory;
    bool scanning = false;
    int skipped = 0;
    SftpRequestId requestId = kInvalidSftpRequestId;
    LocalUploadPlanner planner;
    bool hasDirectories = false;
};

struct SftpDeleteWork {
    enum class Phase {
        Scanning,
        Batch,
    };

    int totalCount = 0;
    int remaining = 0;
    bool setupComplete = false;
    Phase phase = Phase::Scanning;
    SftpRequestId scanRequestId = kInvalidSftpRequestId;
    QSet<SftpRequestId> requestIds;
    QStringList errors;
};

struct SftpPermissionWork {
    int totalCount = 0;
    int remaining = 0;
    bool setupComplete = false;
    QSet<SftpRequestId> requestIds;
    QStringList errors;
    int skippedSymlinks = 0;
    int failedCount = 0;
};

struct SftpTransferWork {
    enum class BatchKind {
        Generic,
        DirectoryDownload,
        DirectoryUpload,
    };

    int total = 0;
    int remaining = 0;
    bool uploads = false;
    bool cancelRequested = false;
    SftpRequestId requestId = kInvalidSftpRequestId;
    BatchKind batchKind = BatchKind::Generic;
    int skipped = 0;
    int succeeded = 0;
    int removedCount = 0;
    bool paused = false;
    QString error;
    QString successStatus;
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

struct SftpFileOperationWork {
    QString action;
    QString path;
    SftpRequestId requestId = kInvalidSftpRequestId;
};

using SftpActiveWork =
    std::variant<SftpIdleWork, SftpNavigatingWork, SftpSearchingWork,
                 SftpCopyWork, SftpDirectoryDownloadWork,
                 SftpDirectoryUploadWork, SftpDeleteWork,
                 SftpPermissionWork, SftpTransferWork, SftpResolvingLinkWork,
                 SftpMovingWork, SftpFileOperationWork>;

/// Pure state holder for SftpPanel's connection, display refresh and mutually
/// exclusive work modes.  Replacing independent booleans with a std::variant
/// makes invalid combinations unrepresentable while keeping the panel's state
/// logic testable without QtWidgets.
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

    const SftpDisplayRefreshState &displayRefresh() const noexcept
    {
        return displayRefresh_;
    }
    bool displayRefreshActive() const noexcept
    {
        return displayRefresh_.active;
    }
    bool displayRefreshOwnsBusy() const noexcept
    {
        return displayRefresh_.ownsBusy;
    }
    bool displayRefreshReleasesBusy() const noexcept
    {
        return displayRefresh_.releasesBusy;
    }
    /// Starts a display refresh generation.  Returns true when the caller must
    /// acquire busy for a refresh started while idle.
    bool beginDisplayRefresh(bool holdBusy, bool currentlyBusy) noexcept;
    void setDisplayRefreshActive(bool active) noexcept
    {
        displayRefresh_.active = active;
    }
    /// Completes the active display refresh and returns whether busy must be
    /// released.  Ownership flags are cleared for the next generation.
    bool finishDisplayRefresh() noexcept;
    void clearDisplayRefresh() noexcept { displayRefresh_ = SftpDisplayRefreshState{}; }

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

    /// Begins a new mutually exclusive work mode.  Returns nullptr when the
    /// connection is not ready or another work mode is already active.
    template <typename T>
    T *beginWork(T work)
    {
        if (!canStartOperation())
            return nullptr;
        work_.emplace<T>(std::move(work));
        return std::get_if<T>(&work_);
    }

private:
    SftpConnectionState connectionState_ = SftpConnectionState::Disconnected;
    SftpDisplayRefreshState displayRefresh_;
    SftpActiveWork work_ = SftpIdleWork{};
};

} // namespace zerminal
