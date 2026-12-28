#pragma once

#include "core/SshPrompt.h"

#include <QObject>

#include <deque>
#include <functional>

namespace zerminal {

/// Serializes synchronous and asynchronous SSH credential/host-key prompts so
/// concurrent connections never drop or stack modal dialogs.  UI layers supply
/// a presenter callback; headless tests can substitute a mock presenter.
class SshPromptBroker : public QObject {
    Q_OBJECT

public:
    using Presenter = std::function<SshPromptResponse(
        const SshPromptRequest &request,
        SshPromptCancelledCallback isCancelled)>;

    explicit SshPromptBroker(QObject *parent = nullptr);
    ~SshPromptBroker() override;

    void setPresenter(Presenter presenter);
    void setBlocked(bool blocked);
    bool isBlocked() const { return blocked_; }
    bool isProcessing() const { return processing_; }
    int pendingCount() const { return static_cast<int>(pending_.size()); }

    SshPromptResponse handleSync(const SshPromptRequest &request);
    void handleAsync(const SshPromptRequest &request,
                     SshPromptResponseCallback callback,
                     SshPromptCancelledCallback isCancelled = {});
    void cancelPending();

private:
    struct PendingPrompt {
        SshPromptRequest request;
        SshPromptResponseCallback callback;
        SshPromptCancelledCallback isCancelled;
    };

    void processNext();
    void scheduleNext();

    Presenter presenter_;
    std::deque<PendingPrompt> pending_;
    bool blocked_ = false;
    bool processing_ = false;
};

} // namespace zerminal
