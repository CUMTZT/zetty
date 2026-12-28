#pragma once

#include "core/BuiltinSshBackend.h"
#include "core/Models.h"
#include "core/SshCommandBuilder.h"

#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QProcess>

#include <functional>
#include <memory>
#include <utility>

class QFile;

namespace zerminal {

/// Owns the background transports that implement configured -L/-R/-D tunnels.
/// OpenSSH hosts use `ssh -N` and reuse an active terminal's ControlMaster when
/// possible; built-in hosts use libssh2 and the normal prompt/vault flow.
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
    using PromptHandler = BuiltinSshBackend::PromptHandler;

    explicit SshTunnelManager(QObject *parent = nullptr);
    ~SshTunnelManager() override;

    void setControlPathLookup(ControlPathLookup lookup) { controlPathLookup_ = std::move(lookup); }
    void setPromptHandler(PromptHandler handler) { promptHandler_ = std::move(handler); }

    bool startTunnel(const SshTunnel &tunnel, const AppConfigData &config,
                     QString *error = nullptr);
    bool startTunnel(const SshTunnel &tunnel, const SshProfile &profile,
                     const QVector<JumpHost> &jumps, const SshSettings &sshSettings,
                     QString *error = nullptr);
    void stopTunnel(const QString &tunnelId);
    void stopAll();
    void stopAll(bool emitSignals);

    bool isActive(const QString &tunnelId) const;
    QStringList activeTunnelIds() const;
    State state(const QString &tunnelId) const;
    QString lastError(const QString &tunnelId) const;
    bool needsInteractiveAuthentication(const QString &tunnelId) const;

signals:
    void tunnelStateChanged(const QString &tunnelId);

private:
    struct Runtime {
        SshTunnel tunnel;
        QProcess *process = nullptr;
        BuiltinSshBackend *builtinBackend = nullptr;
        std::shared_ptr<QFile> configFile;
        std::shared_ptr<QFile> proxyAuthKeepAlive;
        QByteArray output;
        State state = State::Stopped;
        QString error;
        quint64 generation = 0;
        bool reusedControlMaster = false;
        bool needsInteractiveAuth = false;
    };

    void stopTunnelInternal(const QString &tunnelId, bool emitSignal);
    void finishTunnel(const QString &tunnelId, QProcess *process, int exitCode,
                      QProcess::ExitStatus status);
    void finishBuiltinTunnel(const QString &tunnelId, BuiltinSshBackend *backend,
                             const QString &message);
    bool startTunnelInternal(const SshTunnel &tunnel, const SshProfile &profile,
                             const QVector<JumpHost> &jumps, const SshSettings &sshSettings,
                             const AppConfigData *config, QString *error);
    bool launchOpenSshTunnel(const QString &id, const SshProfile &profile,
                             const QVector<JumpHost> &jumps,
                             const SshSettings &sshSettings, const SshBuildOptions &options,
                             const QString &ssh, quint64 generation,
                             bool emitStartingSignal, QString *error);
    QString friendlyError(const Runtime &runtime, int exitCode,
                          QProcess::ExitStatus status) const;
    bool requiresInteractiveTerminal(const Runtime &runtime) const;

    QHash<QString, Runtime> runtimes_;
    ControlPathLookup controlPathLookup_;
    PromptHandler promptHandler_;
};

} // namespace zerminal
