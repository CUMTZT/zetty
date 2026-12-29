#pragma once

#include "core/SocketCompat.h"

#include <QString>


#include <atomic>

namespace zerminal {

#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
constexpr int kSocketSendFlags = 0;
#else
constexpr int kSocketSendFlags = MSG_NOSIGNAL;
#endif

/// Connects to `host:port` with a cancellable DNS + TCP timeout budget.
/// Returns a connected socket in blocking mode on success, or invalidSocket on failure.
SocketHandle connectTcpSocket(const QString &host, int port, int timeoutMs,
                     const std::atomic<bool> &cancel, QString *error,
                     bool *resolveFailed = nullptr);

} // namespace zerminal
