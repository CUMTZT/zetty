#pragma once

#include <QString>

#include <sys/socket.h>

#include <atomic>

namespace zerminal {

#ifdef Q_OS_MACOS
constexpr int kSocketSendFlags = 0; // SO_NOSIGPIPE is set on created sockets.
#else
constexpr int kSocketSendFlags = MSG_NOSIGNAL;
#endif

/// Sets or clears O_NONBLOCK on a socket descriptor.
bool setSocketNonBlocking(int fd, bool enabled);

/// Creates a socket with FD_CLOEXEC (and SO_NOSIGPIPE on macOS).
int createCloexecSocket(int family, int type, int protocol);

/// Connects to `host:port` with a cancellable DNS + TCP timeout budget.
/// Returns a connected socket in blocking mode on success, or -1 on failure.
int connectTcpSocket(const QString &host, int port, int timeoutMs,
                     const std::atomic<bool> &cancel, QString *error,
                     bool *resolveFailed = nullptr);

} // namespace zerminal
