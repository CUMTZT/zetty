#pragma once

#include <QtGlobal>

#ifdef Q_OS_MACOS
#include <mutex>

namespace zerminal {

// Darwin has no SOCK_CLOEXEC or accept4. Keep forkpty from inheriting a
// socket between its creation and the subsequent F_SETFD.
inline std::mutex socketForkMutex;

} // namespace zerminal
#endif
