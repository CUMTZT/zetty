#pragma once

#include "core/SecureMemory.h"

#include <QMetaType>
#include <QString>

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <type_traits>
#include <utility>

namespace zerminal {

/// A request from the built-in SSH worker. The UI can use the encrypted vault
/// or show a dialog. Cancellation wakes the worker without waiting for the UI.
struct SshPromptRequest {
    enum class Type {
        Password = 0,
        Passphrase = 1,
        HostKeyUnknown = 2,
        KeyboardInteractive = 3,
        SocksPassword = 4,
        ProxyPassword = 5,
    };

    Type type = Type::Password;
    QString vaultKey;         // e.g. "profile:<id>:password" or "jump:<id>:passphrase"
    QString fallbackVaultKey; // e.g. reusable "identity:<id>:password"
    QString hopTitle;         // e.g. "跳板机 1 · 堡垒机"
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

using SshPromptResponseCallback = std::function<void(SshPromptResponse)>;
using SshPromptCancelledCallback = std::function<bool()>;

/// Type-erased prompt handler.  A synchronous callback returning
/// SshPromptResponse is accepted for tests and simple callers; UI code can
/// pass an asynchronous callback taking completion and cancellation callbacks
/// so concurrent connection prompts can be serialized without rejecting the
/// later request.  Generic variadic lambdas are intentionally not supported:
/// use an explicit one-argument sync lambda or a two/three-argument async
/// lambda.
class SshPromptHandler {
public:
    SshPromptHandler() = default;
    SshPromptHandler(std::nullptr_t) {}
    SshPromptHandler(const SshPromptHandler &) = default;
    SshPromptHandler(SshPromptHandler &&) noexcept = default;
    SshPromptHandler &operator=(const SshPromptHandler &) = default;
    SshPromptHandler &operator=(SshPromptHandler &&) noexcept = default;

    template <typename Fn,
              typename std::enable_if<
                  !std::is_same_v<std::decay_t<Fn>, SshPromptHandler>
                      && std::is_invocable_v<Fn &, const SshPromptRequest &,
                                             SshPromptResponseCallback,
                                             SshPromptCancelledCallback>,
                  int>::type = 0>
    SshPromptHandler(Fn &&fn)
    {
        if constexpr (std::is_convertible_v<Fn, bool>) {
            if (!fn)
                return;
        }
        auto callable = std::make_shared<std::decay_t<Fn>>(std::forward<Fn>(fn));
        async_ = [callable](const SshPromptRequest &request,
                            SshPromptResponseCallback callback,
                            SshPromptCancelledCallback isCancelled) {
            (*callable)(request, std::move(callback), std::move(isCancelled));
        };
    }

    template <typename Fn,
              typename std::enable_if<
                  !std::is_same_v<std::decay_t<Fn>, SshPromptHandler>
                      && !std::is_invocable_v<Fn &, const SshPromptRequest &,
                                              SshPromptResponseCallback,
                                              SshPromptCancelledCallback>
                      && std::is_invocable_v<Fn &, const SshPromptRequest &,
                                             SshPromptResponseCallback>,
                  int>::type = 0>
    SshPromptHandler(Fn &&fn)
    {
        if constexpr (std::is_convertible_v<Fn, bool>) {
            if (!fn)
                return;
        }
        auto callable = std::make_shared<std::decay_t<Fn>>(std::forward<Fn>(fn));
        async_ = [callable](const SshPromptRequest &request,
                            SshPromptResponseCallback callback,
                            SshPromptCancelledCallback) {
            (*callable)(request, std::move(callback));
        };
    }

    template <typename Fn,
              typename std::enable_if<
                  !std::is_same_v<std::decay_t<Fn>, SshPromptHandler>
                      && !std::is_invocable_v<Fn &, const SshPromptRequest &,
                                              SshPromptResponseCallback,
                                              SshPromptCancelledCallback>
                      && !std::is_invocable_v<Fn &, const SshPromptRequest &,
                                              SshPromptResponseCallback>
                      && std::is_invocable_r_v<SshPromptResponse, Fn &,
                                               const SshPromptRequest &>,
                  int>::type = 0>
    SshPromptHandler(Fn &&fn)
    {
        if constexpr (std::is_convertible_v<Fn, bool>) {
            if (!fn)
                return;
        }
        auto callable = std::make_shared<std::decay_t<Fn>>(std::forward<Fn>(fn));
        async_ = [callable](const SshPromptRequest &request,
                            SshPromptResponseCallback callback,
                            SshPromptCancelledCallback) {
            if (callback)
                callback((*callable)(request));
        };
    }

    explicit operator bool() const { return static_cast<bool>(async_); }

    void operator()(const SshPromptRequest &request,
                    SshPromptResponseCallback callback,
                    SshPromptCancelledCallback isCancelled = {}) const
    {
        auto delivered = std::make_shared<std::atomic<bool>>(false);
        SshPromptResponseCallback once =
            [callback = std::move(callback), delivered, isCancelled](
                SshPromptResponse response) mutable {
                if (isCancelled && isCancelled()) {
                    cleanseString(&response.secret);
                    response = SshPromptResponse();
                }
                if (!callback) {
                    cleanseString(&response.secret);
                    return;
                }
                if (delivered->exchange(true)) {
                    cleanseString(&response.secret);
                    return;
                }
                callback(std::move(response));
            };
        if (isCancelled && isCancelled()) {
            once(SshPromptResponse());
            return;
        }
        if (!async_) {
            once(SshPromptResponse());
            return;
        }
        async_(request, std::move(once), std::move(isCancelled));
    }

private:
    std::function<void(const SshPromptRequest &, SshPromptResponseCallback,
                       SshPromptCancelledCallback)>
        async_;
};

} // namespace zerminal

Q_DECLARE_METATYPE(zerminal::SshPromptRequest)
Q_DECLARE_METATYPE(zerminal::SshPromptResponse)
