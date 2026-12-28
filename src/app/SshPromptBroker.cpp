#include "app/SshPromptBroker.h"

#include "core/Logging.h"
#include "core/SecureMemory.h"

#include <QPointer>
#include <QScopeGuard>
#include <QTimer>

#include <utility>

namespace zerminal {

SshPromptBroker::SshPromptBroker(QObject *parent)
    : QObject(parent)
{
}

SshPromptBroker::~SshPromptBroker()
{
    blocked_ = true;
    processing_ = false;
    cancelPending();
}

void SshPromptBroker::setPresenter(Presenter presenter)
{
    presenter_ = std::move(presenter);
}

void SshPromptBroker::setBlocked(bool blocked)
{
    blocked_ = blocked;
    if (blocked_) {
        processing_ = false;
        cancelPending();
    }
}

SshPromptResponse SshPromptBroker::handleSync(const SshPromptRequest &request)
{
    if (blocked_ || processing_ || !presenter_)
        return SshPromptResponse();
    processing_ = true;
    QPointer<SshPromptBroker> self(this);
    const auto finish = qScopeGuard([self]() {
        if (!self)
            return;
        if (self->blocked_) {
            self->processing_ = false;
            self->cancelPending();
            return;
        }
        if (!self->pending_.empty()) {
            self->scheduleNext();
            return;
        }
        self->processing_ = false;
    });
    return presenter_(request, {});
}

void SshPromptBroker::handleAsync(const SshPromptRequest &request,
                                  SshPromptResponseCallback callback,
                                  SshPromptCancelledCallback isCancelled)
{
    if (blocked_ || !presenter_ || (isCancelled && isCancelled())) {
        if (callback)
            callback(SshPromptResponse());
        return;
    }
    pending_.push_back(PendingPrompt{request, std::move(callback), std::move(isCancelled)});
    qCDebug(lcSsh) << "Queued SSH prompt type=" << static_cast<int>(request.type)
                   << "pending=" << pending_.size();
    if (!processing_) {
        processing_ = true;
        scheduleNext();
    }
}

void SshPromptBroker::cancelPending()
{
    const std::deque<PendingPrompt> pending = std::move(pending_);
    pending_.clear();
    if (!pending.empty())
        qCDebug(lcSsh) << "Cancelling pending SSH prompts:" << pending.size();
    for (const PendingPrompt &task : pending) {
        if (task.callback)
            task.callback(SshPromptResponse());
    }
}

void SshPromptBroker::scheduleNext()
{
    QTimer::singleShot(0, this, &SshPromptBroker::processNext);
}

void SshPromptBroker::processNext()
{
    if (!processing_)
        return;
    QPointer<SshPromptBroker> self(this);
    if (blocked_) {
        processing_ = false;
        cancelPending();
        return;
    }
    if (pending_.empty()) {
        processing_ = false;
        return;
    }
    PendingPrompt task = std::move(pending_.front());
    pending_.pop_front();
    if (task.isCancelled && task.isCancelled()) {
        if (task.callback)
            task.callback(SshPromptResponse());
        if (!self)
            return;
        if (pending_.empty() || blocked_) {
            const bool aborting = blocked_;
            processing_ = false;
            if (aborting)
                cancelPending();
        } else {
            scheduleNext();
        }
        return;
    }
    qCDebug(lcSsh) << "Presenting SSH prompt type="
                   << static_cast<int>(task.request.type)
                   << "pending=" << pending_.size();
    SshPromptResponse response = presenter_
        ? presenter_(task.request, task.isCancelled)
        : SshPromptResponse();
    if (!self) {
        cleanseString(&response.secret);
        if (task.callback)
            task.callback(SshPromptResponse());
        return;
    }
    if (blocked_ || (task.isCancelled && task.isCancelled())) {
        cleanseString(&response.secret);
        response = SshPromptResponse();
    }
    if (task.callback)
        task.callback(std::move(response));
    else
        cleanseString(&response.secret);
    if (!self)
        return;
    if (pending_.empty() || blocked_) {
        const bool aborting = blocked_;
        processing_ = false;
        if (aborting)
            cancelPending();
    } else {
        scheduleNext();
    }
}

} // namespace zerminal
