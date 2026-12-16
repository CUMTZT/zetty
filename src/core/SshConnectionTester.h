#pragma once

#include "core/Models.h"
#include "core/SshPrompt.h"

#include <QFile>
#include <QObject>

#include <memory>

class QProcess;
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
    void testOpenSsh(const SshProfile &profile, const AppConfigData &config);
    void finish(bool success, bool needsInteraction, const QString &message);
    void cleanup();

    bool running_ = false;
    BuiltinSshBackend *builtin_ = nullptr;
    QProcess *process_ = nullptr;
    QTimer *timer_ = nullptr;
    std::shared_ptr<QFile> configFile_;
    QString targetLabel_;
};

} // namespace zerminal
