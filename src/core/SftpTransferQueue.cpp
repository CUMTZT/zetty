#include "core/SftpTransferQueue.h"

namespace zerminal {

int SftpTransferQueue::pendingIndex(quint64 id) const
{
    if (id == 0)
        return -1;
    for (int i = 0; i < pending_.size(); ++i) {
        if (pending_.at(i).id == id)
            return i;
    }
    return -1;
}

void SftpTransferQueue::submitBatch(const QVector<SftpTransferTask> &tasks, bool clearFailed)
{
    pending_ = tasks;
    for (SftpTransferTask &task : pending_) {
        if (task.id == 0)
            task.id = nextId_++;
        task.state = SftpTransferTask::State::Pending;
        task.error.clear();
    }
    current_.reset();
    finished_.clear();
    if (clearFailed)
        failed_.clear();
}

std::optional<SftpTransferTask> SftpTransferQueue::takeNextPending()
{
    if (current_ || pending_.isEmpty())
        return std::nullopt;
    SftpTransferTask task = pending_.takeFirst();
    task.state = SftpTransferTask::State::Active;
    current_ = task;
    return current_;
}

std::optional<SftpTransferTask> SftpTransferQueue::finishCurrent(
    SftpTransferTask::State state, const QString &error)
{
    if (!current_)
        return std::nullopt;
    SftpTransferTask finished = *current_;
    current_.reset();
    finished.state = state;
    finished.error = error;
    appendFinished(finished);
    if (state == SftpTransferTask::State::Failed)
        appendFailed(finished);
    return finished;
}

void SftpTransferQueue::resetCurrent()
{
    current_.reset();
}

void SftpTransferQueue::appendFinished(const SftpTransferTask &task)
{
    finished_.append(task);
    if (finished_.size() > kMaxHistoryEntries)
        finished_.removeFirst();
}

void SftpTransferQueue::appendFailed(const SftpTransferTask &task)
{
    failed_.append(task);
    if (failed_.size() > kMaxHistoryEntries)
        failed_.removeFirst();
}

void SftpTransferQueue::removeFailedMatching(const QVector<SftpTransferTask> &tasks)
{
    for (const SftpTransferTask &task : tasks) {
        for (int i = 0; i < failed_.size(); ++i) {
            if (failed_.at(i).id == task.id) {
                failed_.removeAt(i);
                break;
            }
        }
    }
}

int SftpTransferQueue::cancelAllPending()
{
    const int count = pending_.size();
    for (SftpTransferTask &task : pending_) {
        task.state = SftpTransferTask::State::Canceled;
        task.error.clear();
        appendFinished(task);
    }
    pending_.clear();
    return count;
}

bool SftpTransferQueue::movePending(quint64 id, int delta)
{
    const int index = pendingIndex(id);
    if (index < 0)
        return false;
    const int target = index + delta;
    if (target < 0 || target >= pending_.size())
        return false;
    const SftpTransferTask task = pending_.takeAt(index);
    pending_.insert(target, task);
    return true;
}

std::optional<SftpTransferTask> SftpTransferQueue::removePending(quint64 id)
{
    const int index = pendingIndex(id);
    if (index < 0)
        return std::nullopt;
    SftpTransferTask task = pending_.takeAt(index);
    task.state = SftpTransferTask::State::Canceled;
    task.error.clear();
    appendFinished(task);
    return task;
}

void SftpTransferQueue::clearAll()
{
    current_.reset();
    pending_.clear();
    finished_.clear();
    failed_.clear();
}

} // namespace zerminal
