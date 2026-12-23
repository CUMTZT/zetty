#include "core/SftpOperationState.h"

namespace zerminal {

void SftpOperationCoordinator::setConnectionState(SftpConnectionState state)
{
    if (state == SftpConnectionState::Closed
        || state == SftpConnectionState::Disconnected) {
        work_ = SftpIdleWork{};
        displayRefresh_ = SftpDisplayRefreshState{};
    }
    connectionState_ = state;
}

bool SftpOperationCoordinator::beginDisplayRefresh(bool holdBusy,
                                                   bool currentlyBusy) noexcept
{
    displayRefresh_.active = true;
    if (holdBusy) {
        displayRefresh_.ownsBusy = false;
        displayRefresh_.releasesBusy = true;
        return false;
    }
    if (!currentlyBusy && !displayRefresh_.ownsBusy) {
        displayRefresh_.ownsBusy = true;
        displayRefresh_.releasesBusy = true;
        return true;
    }
    if (displayRefresh_.ownsBusy) {
        displayRefresh_.releasesBusy = true;
        return false;
    }
    displayRefresh_.releasesBusy = false;
    return false;
}

bool SftpOperationCoordinator::finishDisplayRefresh() noexcept
{
    const bool releaseBusy = displayRefresh_.releasesBusy;
    displayRefresh_ = SftpDisplayRefreshState{};
    return releaseBusy;
}

void SftpOperationCoordinator::finishWork()
{
    work_ = SftpIdleWork{};
}

void SftpOperationCoordinator::reset()
{
    connectionState_ = SftpConnectionState::Disconnected;
    displayRefresh_ = SftpDisplayRefreshState{};
    work_ = SftpIdleWork{};
}

} // namespace zerminal
