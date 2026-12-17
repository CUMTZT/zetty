#pragma once

#include <QMetaType>
#include <QString>

#include <functional>

namespace zerminal {

/// A request from the built-in SSH worker. The UI can use the encrypted vault
/// or show a dialog. Cancellation wakes the worker without waiting for the UI.
struct SshPromptRequest {
    enum Type {
        Password = 0,
        Passphrase = 1,
        HostKeyUnknown = 2,
        KeyboardInteractive = 3,
        SocksPassword = 4,
    };

    Type type = Password;
    QString vaultKey;       // e.g. "profile:<id>:password" or "jump:<id>:passphrase"
    QString hopTitle;       // e.g. "跳板机 1 · 堡垒机"
    QString host;
    int port = 22;
    QString user;
    QString identityFile;
    QString keyTypeName;
    QString fingerprint;
    QString knownHostsPath;
    QString promptText;     // keyboard-interactive prompt
    bool echo = false;      // keyboard-interactive prompt echo
    QString instruction;    // keyboard-interactive instruction
    int promptIndex = 0;
    int promptCount = 1;
};

struct SshPromptResponse {
    bool accepted = false;
    bool remember = false;
    QString secret;
};

using SshPromptHandler = std::function<SshPromptResponse(const SshPromptRequest &)>;

} // namespace zerminal

Q_DECLARE_METATYPE(zerminal::SshPromptRequest)
Q_DECLARE_METATYPE(zerminal::SshPromptResponse)
