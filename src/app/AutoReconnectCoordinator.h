#pragma once

#include "core/Models.h"

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QString>

#include <functional>

class QTimer;

namespace zerminal {

/// Exponential-backoff auto-reconnect scheduler for terminal panes.
/// Pure QtCore/app-layer logic keyed by QObject lifetime with QPointer guards.
class AutoReconnectCoordinator : public QObject {
    Q_OBJECT

public:
    struct Callbacks {
        std::function<bool()> isBlocked;
        std::function<SessionSettings()> settings;
        std::function<void(QObject *key, const QString &message)> setStatus;
        std::function<void(QObject *key)> clearStatus;
        std::function<bool(QObject *key)> attemptReconnect;
    };

    explicit AutoReconnectCoordinator(QObject *parent = nullptr);
    ~AutoReconnectCoordinator() override;

    static int backoffDelaySeconds(int baseIntervalSeconds, int attempt);

    void setCallbacks(Callbacks callbacks);
    void handleSessionEndedUnexpectedly(QObject *key, bool wasEstablished);
    void schedule(QObject *key);
    void cancel(QObject *key, bool clearStatus);
    void cancelAll(bool clearStatus);
    bool isTracking(QObject *key) const;

private:
    struct Entry {
        QPointer<QObject> target;
        QTimer *timer = nullptr;
        int attempts = 0;
    };

    bool isBlocked() const { return callbacks_.isBlocked && callbacks_.isBlocked(); }
    SessionSettings currentSettings() const
    {
        return callbacks_.settings ? callbacks_.settings() : SessionSettings();
    }
    void startAttempt(QObject *key);

    Callbacks callbacks_;
    QHash<QObject *, Entry> states_;
};

} // namespace zerminal
