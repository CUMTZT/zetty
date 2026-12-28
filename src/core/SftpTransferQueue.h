#pragma once

#include <QString>
#include <QVector>
#include <QtGlobal>

#include <deque>
#include <optional>

namespace zerminal {

struct SftpTransferTask {
    enum class State {
        Pending,
        Active,
        Succeeded,
        Failed,
        Canceled,
    };

    quint64 id = 0;
    bool upload = false;
    QString localPath;
    QString remotePath;
    qint64 totalSize = -1;
    bool allowOverwrite = false;
    QString error;
    State state = State::Pending;
};

/// Pure, QtWidgets-free transfer queue state container with bounded history.
class SftpTransferQueue {
public:
    static constexpr int kMaxHistoryEntries = 500;

    bool hasCurrent() const { return current_.has_value(); }
    const std::optional<SftpTransferTask> &current() const { return current_; }
    const std::deque<SftpTransferTask> &pending() const { return pending_; }
    const QVector<SftpTransferTask> &finished() const { return finished_; }
    const QVector<SftpTransferTask> &failed() const { return failed_; }

    int pendingCount() const { return static_cast<int>(pending_.size()); }
    int activeOrPendingCount() const
    {
        return static_cast<int>(pending_.size()) + (current_ ? 1 : 0);
    }
    int failedCount() const { return failed_.size(); }
    bool hasHistory() const { return !finished_.isEmpty() || !failed_.isEmpty(); }
    int pendingIndex(quint64 id) const;

    void submitBatch(const QVector<SftpTransferTask> &tasks, bool clearFailed);
    std::optional<SftpTransferTask> takeNextPending();
    std::optional<SftpTransferTask> finishCurrent(SftpTransferTask::State state,
                                                  const QString &error = QString());
    void resetCurrent();

    void appendFinished(const SftpTransferTask &task);
    void appendFailed(const SftpTransferTask &task);
    void removeFailedMatching(const QVector<SftpTransferTask> &tasks);

    int cancelAllPending();
    bool movePending(quint64 id, int delta);
    std::optional<SftpTransferTask> removePending(quint64 id);
    void clearAll();

private:
    std::optional<SftpTransferTask> current_;
    std::deque<SftpTransferTask> pending_;
    QVector<SftpTransferTask> finished_;
    QVector<SftpTransferTask> failed_;
    quint64 nextId_ = 1;
};

} // namespace zerminal
