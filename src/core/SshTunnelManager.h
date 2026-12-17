#pragma once

#include "core/Models.h"

#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QProcess>

#include <functional>
#include <memory>

class QFile;

namespace zerminal {

/// Owns the background OpenSSH processes that implement configured -L/-R/-D
/// tunnels.  Interactive authentication is avoided by reusing an active
/// terminal's ControlMaster when one matches the tunnel's host snapshot; a
/// standalone BatchMode connection is used otherwise.
class SshTunnelManager : public QObject {
    Q_OBJECT

public:
    enum class State {
        Stopped,
        Starting,
        Running,
        Failed,
    };

    using ControlPathLookup =
        std::function<QString(const SshProfile &, const QVector<JumpHost> &)>;

    explicit SshTunnelManager(QObject *parent = nullptr);
    ~SshTunnelManager() override;

    void setControlPathLookup(ControlPathLookup lookup) { controlPathLookup_ = std::move(lookup); }

    bool startTunnel(const SshTunnel &tunnel, const SshProfile &profile,
                     const QVector<JumpHost> &jumps, const SshSettings &sshSettings,
                     QString *error = nullptr);
    void stopTunnel(const QString &tunnelId);
    void stopAll();

    bool isActive(const QString &tunnelId) const;
    QStringList activeTunnelIds() const;
    State state(const QString &tunnelId) const;
    QString lastError(const QString &tunnelId) const;

signals:
    void tunnelStateChanged(const QString &tunnelId);

private:
    struct Runtime {
        SshTunnel tunnel;
        QProcess *process = nullptr;
        std::shared_ptr<QFile> configFile;
        QByteArray output;
        State state = State::Stopped;
        QString error;
        quint64 generation = 0;
        bool reusedControlMaster = false;
    };

    void finishTunnel(const QString &tunnelId, QProcess *process, int exitCode,
                      QProcess::ExitStatus status);
    QString friendlyError(const Runtime &runtime, int exitCode,
                          QProcess::ExitStatus status) const;

    QHash<QString, Runtime> runtimes_;
    ControlPathLookup controlPathLookup_;
};

} // namespace zerminal
