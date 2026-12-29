#pragma once

#include "core/SocketCompat.h"

#include <QString>
#include <QtGlobal>


#include <atomic>
#include <vector>

namespace zerminal {

struct ResolvedAddress {
    int family = AF_UNSPEC;
    int socktype = SOCK_STREAM;
    int protocol = 0;
    sockaddr_storage address {};
    SocketLength length = 0;
};

/// Resolves host/port without blocking the caller on getaddrinfo().
///
/// Numeric addresses are parsed synchronously; hostnames are looked up on a
/// detached helper thread while the caller waits with cancellation and timeout
/// checks.  If cancelled or timed out the helper thread finishes later and
/// releases its result through shared ownership safely.
bool resolveHostAddresses(const QString &host, int port, int timeoutMs,
                          const std::atomic<bool> &cancel,
                          std::vector<ResolvedAddress> *addresses,
                          QString *error = nullptr);

} // namespace zerminal
