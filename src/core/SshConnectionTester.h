#pragma once

#include "core/Models.h"
#include "core/SshDiagnostics.h"
#include "core/SshPrompt.h"

#include <QFile>
#include <QObject>
#include <QProcess>

#include <memory>

class QFileSystemWatcher;
class QTimer;

namespace zerminal {

class BuiltinSshBackend;

/// Tests an SSH host or jump host by opening a real connection through the
/// configured backend. OpenSSH tests run non-interactively; the built-in
/// backend can use the supplied prompt handler for vault/password/MFA flows.
class SshConnectionTester : public QObject {
    Q_OBJECT

public:
    explicit SshConnectionTester(QObject *parent = nullptr);
    ~SshConnectionTester() override;

    bool isRunning() const { return running_; }
    const SshConnectionDiagnosticList &diagnostics() const { return diagnostics_; }

    void testProfile(const SshProfile &profile, const AppConfigData &config,
                     SshPromptHandler promptHandler = {});
    void testJumpHost(const JumpHost &jump, const AppConfigData &config,
                      SshPromptHandler promptHandler = {});
    void cancel();

signals:
    /// `needsInteraction` is true when the SSH service is reachable but cannot
    /// finish non-interactive authentication or host-key confirmation.
    void finished(bool success, bool needsInteraction, const QString &message);

private:
    void testBuiltin(const BuiltinSshPlan &plan, const QString &successMessage,
                     SshPromptHandler promptHandler, int timeoutMs);
    void testOpenSsh(const SshProfile &profile, const AppConfigData &config, bool jumpOnly = false);
    void initializeDiagnostics(const SshProfile &profile, const AppConfigData &config,
                               bool jumpOnly);
    void cleanupProbe();
    void startAuthWatch();
    void stopAuthWatch();
    void checkOpenSshAuthReady();
    void startOpenSshProbe();
    void finishOpenSshProbe(int exitCode, QProcess::ExitStatus status);
    void completeOpenSshProbeSuccess();
    void failOpenSshProbe(SshConnectionStage stage, bool needsInteraction,
                          const QString &detail);
    void markLaterDiagnosticsSkipped(int failedIndex);
    void updateDiagnostic(const SshConnectionDiagnostic &progress);
    QString diagnosticsReport() const;
    void finish(bool success, bool needsInteraction, const QString &message);
    void cleanup();

    bool running_ = false;
    BuiltinSshBackend *builtin_ = nullptr;
    QProcess *process_ = nullptr;
    QTimer *timer_ = nullptr;
    std::shared_ptr<QFile> configFile_;
    QString targetLabel_;
    SshConnectionDiagnosticList diagnostics_;
    SshProfile openSshProfile_;
    QVector<JumpHost> openSshJumps_;
    SshSettings openSshSettings_;
    QString openSshProgram_;
    int openSshProbeIndex_ = 0;
    bool openSshTargetIsJump_ = false;
    bool openSshProbeForward_ = false;
    bool openSshProbeAuthOnly_ = false;
    QString openSshAuthControlPath_;
    QTimer *authPollTimer_ = nullptr;
    QFileSystemWatcher *authWatcher_ = nullptr;
    QByteArray openSshStdout_;
    QByteArray openSshStderr_;
};

} // namespace zerminal
