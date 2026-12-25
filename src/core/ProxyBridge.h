#pragma once

#include "core/SecretBuffer.h"

#include <QFile>
#include <QString>

#include <memory>

namespace zerminal {

/// True when argv requests the headless OpenSSH ProxyCommand bridge mode.
bool isProxyBridgeInvocation(int argc, char **argv);

/// Runs the headless SOCKS5 / HTTP CONNECT bridge between stdin/stdout and the
/// configured proxy. Designed to run before constructing QApplication.
int runProxyBridge(int argc, char **argv);

/// Writes a proxy password into an owner-only (0600) single-use temp file that
/// `--proxy-bridge` reads and unlinks immediately.  Keep the returned file
/// handle alive until the ssh process exits so abnormal exits still clean up.
std::shared_ptr<QFile> materializeProxyAuthFile(const SecretBuffer &password,
                                                QString *pathOut,
                                                QString *error = nullptr);

} // namespace zerminal
