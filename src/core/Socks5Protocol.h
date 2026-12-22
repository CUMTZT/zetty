#pragma once

#include <QByteArray>
#include <QString>

#include <QtGlobal>

namespace zerminal {

enum class Socks5Stage {
    None,
    Greeting,
    Auth,
    Request,
    Connected,
    Failed,
};

struct Socks5Config {
    bool authEnabled = false;
    QString username;
    QString password;
};

struct Socks5Target {
    QString host;
    int port = 0;
};

enum class Socks5Step {
    NeedMoreData,
    Continue,
    OpenChannel,
    Failed,
};

struct Socks5Result {
    Socks5Step step = Socks5Step::NeedMoreData;
    Socks5Target target;
};

QByteArray socks5Reply(quint8 code);
bool constantTimeEquals(const QByteArray &left, const QByteArray &right);

/// Advances a SOCKS5 server handshake state machine by one protocol step.
/// Pure and socket-free: consumes bytes from `handshake` and appends protocol
/// replies to `toClient`.  When `OpenChannel` is returned, the caller should
/// connect to `result.target` and append `socks5Reply(0x00)` (or `0x01`).
Socks5Result advanceSocks5(Socks5Stage *stage, QByteArray *handshake,
                           QByteArray *toClient, const Socks5Config &config);

} // namespace zerminal
