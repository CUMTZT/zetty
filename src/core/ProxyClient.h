#pragma once

#include "core/Models.h"
#include "core/SecretBuffer.h"
#include "core/SshDiagnostics.h"

#include <QString>

#include <atomic>

namespace zerminal {

struct ProxyConnectRequest {
    ProxyConfig config;
    QString targetHost;
    int targetPort = 22;
    SecretBuffer password;
    int timeoutMs = 15000;
};

struct ProxyConnectResult {
    /// Connected socket in blocking mode on success, or -1 on failure.
    int fd = -1;
    SshConnectionStage failedStage = SshConnectionStage::None;
    bool authFailed = false;
    QString error;
};

/// Opens a TCP connection to `request.targetHost:request.targetPort` through
/// the configured SOCKS5 or HTTP CONNECT proxy.
ProxyConnectResult connectViaProxy(const ProxyConnectRequest &request,
                                   const std::atomic<bool> &cancel);

} // namespace zerminal
