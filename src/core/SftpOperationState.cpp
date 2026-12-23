#include "core/SftpOperationState.h"

namespace zerminal {

void SftpOperationCoordinator::setConnectionState(SftpConnectionState state)
{
    connectionState_ = state;
}

void SftpOperationCoordinator::finishWork()
{
    work_ = SftpIdleWork{};
}

void SftpOperationCoordinator::reset()
{
    connectionState_ = SftpConnectionState::Disconnected;
    work_ = SftpIdleWork{};
}

} // namespace zerminal
