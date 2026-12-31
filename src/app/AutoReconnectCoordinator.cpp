#include "app/AutoReconnectCoordinator.h"

#include "core/SftpRetryPolicy.h"

#include <QTimer>
#include <QCoreApplication>

namespace zetty {

AutoReconnectCoordinator::AutoReconnectCoordinator(QObject *parent)
    : QObject(parent)
{
}

AutoReconnectCoordinator::~AutoReconnectCoordinator()
{
    cancelAll(false);
}

int AutoReconnectCoordinator::backoffDelaySeconds(int baseIntervalSeconds, int attempt)
{
    return SftpRetryPolicy::backoffDelaySeconds(baseIntervalSeconds, attempt);
}

void AutoReconnectCoordinator::setCallbacks(Callbacks callbacks)
{
    callbacks_ = std::move(callbacks);
}

void AutoReconnectCoordinator::handleSessionEndedUnexpectedly(QObject *key,
                                                              bool wasEstablished)
{
    if (!key)
        return;
    const bool tracking = states_.contains(key);
    const SessionSettings settings = currentSettings();
    if (isBlocked() || !settings.autoReconnectOnDisconnect) {
        if (tracking)
            cancel(key, true);
        return;
    }
    if (!tracking && !wasEstablished)
        return;
    schedule(key);
}

void AutoReconnectCoordinator::schedule(QObject *key)
{
    if (!key)
        return;
    const SessionSettings settings = currentSettings();
    if (isBlocked() || !settings.autoReconnectOnDisconnect) {
        cancel(key, true);
        return;
    }
    QPointer<QObject> keyGuard(key);
    auto it = states_.find(key);
    if (it == states_.end()) {
        Entry entry;
        entry.target = key;
        it = states_.insert(key, entry);
        connect(key, &QObject::destroyed, this, [this, key]() {
            auto found = states_.find(key);
            if (found == states_.end())
                return;
            if (found->timer) {
                found->timer->stop();
                found->timer->deleteLater();
            }
            states_.erase(found);
        });
    }
    if (it->timer) {
        it->timer->stop();
        it->timer->deleteLater();
        it->timer = nullptr;
    }
    const int maxAttempts = qBound(1, settings.reconnectAttempts, 10);
    if (it->attempts >= maxAttempts) {
        if (callbacks_.setStatus) {
            callbacks_.setStatus(
                key, QCoreApplication::translate("zetty", "自动重连失败，已停止重试"));
        }
        if (!keyGuard)
            return;
        auto found = states_.find(key);
        if (found != states_.end())
            states_.erase(found);
        return;
    }
    ++it->attempts;
    const int attempt = it->attempts;
    const int delay = backoffDelaySeconds(settings.reconnectInterval, attempt);
    if (callbacks_.setStatus) {
        callbacks_.setStatus(
            key,
            QCoreApplication::translate("zetty", "连接中断 · 自动重连中（第 %1/%2 次，%3 秒后）")
                .arg(attempt)
                .arg(maxAttempts)
                .arg(delay));
    }
    if (!keyGuard)
        return;
    it = states_.find(key);
    if (it == states_.end())
        return;
    auto *timer = new QTimer(this);
    timer->setSingleShot(true);
    it->timer = timer;
    connect(timer, &QTimer::timeout, this, [this, key, timer]() {
        auto found = states_.find(key);
        if (found == states_.end() || found->timer != timer) {
            timer->deleteLater();
            return;
        }
        found->timer = nullptr;
        timer->deleteLater();
        if (!found->target) {
            states_.erase(found);
            return;
        }
        if (isBlocked() || !currentSettings().autoReconnectOnDisconnect) {
            cancel(key, true);
            return;
        }
        startAttempt(key);
    });
    timer->start(delay * 1000);
}

void AutoReconnectCoordinator::startAttempt(QObject *key)
{
    if (!key)
        return;
    if (!states_.contains(key))
        return;
    if (isBlocked() || !currentSettings().autoReconnectOnDisconnect) {
        cancel(key, true);
        return;
    }
    QPointer<QObject> keyGuard(key);
    if (callbacks_.clearStatus)
        callbacks_.clearStatus(key);
    if (!keyGuard)
        return;
    const bool started =
        callbacks_.attemptReconnect && callbacks_.attemptReconnect(key);
    if (!started && keyGuard)
        schedule(key);
}

void AutoReconnectCoordinator::cancel(QObject *key, bool clearStatus)
{
    auto it = states_.find(key);
    if (it != states_.end()) {
        if (it->timer) {
            it->timer->stop();
            it->timer->deleteLater();
        }
        states_.erase(it);
    }
    if (clearStatus && key && callbacks_.clearStatus)
        callbacks_.clearStatus(key);
}

void AutoReconnectCoordinator::cancelAll(bool clearStatus)
{
    const QList<QObject *> keys = states_.keys();
    const QHash<QObject *, Entry> snapshot = states_;
    for (auto it = snapshot.constBegin(); it != snapshot.constEnd(); ++it) {
        if (it->timer) {
            it->timer->stop();
            it->timer->deleteLater();
        }
    }
    states_.clear();
    if (clearStatus && callbacks_.clearStatus) {
        for (QObject *key : keys) {
            if (key)
                callbacks_.clearStatus(key);
        }
    }
}

bool AutoReconnectCoordinator::isTracking(QObject *key) const
{
    return key && states_.contains(key);
}

} // namespace zetty
