#pragma once

#include "core/SftpError.h"

#include <QtGlobal>

namespace zerminal {

/// Single source of truth for SFTP/session reconnect backoff and retry policy,
/// shared by Libssh2SftpClient, SystemSftpClient and AutoReconnectCoordinator.
struct SftpRetryPolicy {
    static constexpr int kMaxBackoffMs = 60000;
    static constexpr int kMaxBackoffSeconds = 60;

    static int maxAttempts(int configured) noexcept
    {
        return qMax(1, configured);
    }

    static int backoffDelayMs(int baseIntervalMs, int attempt,
                              int capMs = kMaxBackoffMs) noexcept
    {
        const int safeCap = qMax(1, capMs);
        int delay = qBound(1, baseIntervalMs, safeCap);
        for (int i = 1; i < attempt && delay < safeCap; ++i)
            delay = qMin(safeCap, delay * 2);
        return delay;
    }

    static int backoffDelaySeconds(int baseIntervalSeconds, int attempt,
                                   int capSeconds = kMaxBackoffSeconds) noexcept
    {
        return backoffDelayMs(baseIntervalSeconds, attempt, capSeconds);
    }

    static bool shouldScheduleReconnect(bool autoReconnect, bool stopping,
                                        int currentAttempt,
                                        int configuredMaxAttempts) noexcept
    {
        return autoReconnect && !stopping
            && currentAttempt < maxAttempts(configuredMaxAttempts);
    }

    static bool isTransient(const QString &error)
    {
        return classifySftpError(error).isTransient();
    }
};

} // namespace zerminal
