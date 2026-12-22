#pragma once

#include <QByteArray>
#include <QtGlobal>

namespace zerminal {

/// Non-QObject polymorphic interface unifying local/OpenSSH PTY sessions and
/// built-in libssh2 SSH sessions for TerminalView and headless tests.
class ITerminalTransport {
public:
    virtual ~ITerminalTransport() = default;

    /// Queues raw terminal input; returns false when the backend refuses it.
    virtual bool sendInput(const QByteArray &data) = 0;
    /// Maximum immediate capacity (or total queue limit for async backends).
    virtual qint64 writeCapacity() const = 0;
    /// True when input buffer usage is reported asynchronously via signals.
    virtual bool isAsyncWriteManaged() const = 0;
    virtual void resizeTransport(int cols, int rows) = 0;
    virtual void stopTransport() = 0;
    virtual bool isTransportRunning() const = 0;
    virtual bool hasForegroundJob() const { return false; }
};

} // namespace zerminal
