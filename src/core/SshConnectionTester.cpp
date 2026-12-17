#include "core/SshConnectionTester.h"

#include "core/BuiltinSshBackend.h"
#include "core/ConfigStore.h"
#include "core/SessionLauncher.h"
#include "core/SshCommandBuilder.h"

#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryFile>
#include <QTimer>

namespace zerminal {

namespace {

QString endpointText(const QString &user, const QString &host, int port)
{
    QString text = user.isEmpty() ? host : user + QLatin1Char('@') + host;
    if (port != 22)
        text += QLatin1Char(':') + QString::number(port);
    return text;
}

QString limitedDiagnostic(const QString &text)
{
    const QString trimmed = text.trimmed();
    if (trimmed.size() <= 800)
        return trimmed;
    return trimmed.left(800) + QStringLiteral("…");
}

bool isInteractiveOpenSshFailure(const QString &text)
{
    const QString lower = text.toLower();
    return lower.contains(QStringLiteral("permission denied"))
        || lower.contains(QStringLiteral("authentication failed"))
        || lower.contains(QStringLiteral("host key verification failed"))
        || lower.contains(QStringLiteral("no supported authentication methods"))
        || lower.contains(QStringLiteral("too many authentication failures"))
        || lower.contains(QStringLiteral("authenticating"))
        || lower.contains(QStringLiteral("enter passphrase"));
}

struct OpenSshFailureInfo {
    SshConnectionStage stage = SshConnectionStage::None;
    bool needsInteraction = false;
    QString detail;
};

OpenSshFailureInfo classifyOpenSshFailure(const QString &text)
{
    OpenSshFailureInfo result;
    result.detail = text;
    const QString lower = text.toLower();
    const auto has = [&lower](const QString &value) { return lower.contains(value); };

    if (has(QStringLiteral("host key verification failed"))
        || has(QStringLiteral("remote host identification has changed"))
        || has(QStringLiteral("no matching host key type found"))
        || has(QStringLiteral("host key is known"))) {
        result.stage = SshConnectionStage::HostKey;
        result.needsInteraction = true;
        return result;
    }
    if ((has(QStringLiteral("identity file")) && has(QStringLiteral("not accessible")))
        || has(QStringLiteral("no such identity"))
        || (has(QStringLiteral("load key")) && has(QStringLiteral("invalid format")))
        || has(QStringLiteral("unprotected private key file"))
        || (has(QStringLiteral("permissions")) && has(QStringLiteral("are too open")))) {
        result.stage = SshConnectionStage::LocalConfig;
        result.needsInteraction = false;
        return result;
    }
    if (has(QStringLiteral("permission denied"))
        || has(QStringLiteral("authentication failed"))
        || has(QStringLiteral("no supported authentication methods"))
        || has(QStringLiteral("too many authentication failures"))
        || has(QStringLiteral("enter passphrase"))
        || has(QStringLiteral("sign_and_send_pubkey"))
        || has(QStringLiteral("agent refused operation"))
        || has(QStringLiteral("unable to authenticate"))
        || has(QStringLiteral("authenticating"))) {
        result.stage = SshConnectionStage::Authentication;
        result.needsInteraction = true;
        return result;
    }
    if (has(QStringLiteral("pty allocation request failed"))
        || has(QStringLiteral("shell request failed"))
        || has(QStringLiteral("exec request failed"))
        || has(QStringLiteral("channel request failed"))) {
        result.stage = SshConnectionStage::Shell;
        return result;
    }
    if (has(QStringLiteral("channel 0: open failed"))
        || has(QStringLiteral("open failed: connect failed"))
        || has(QStringLiteral("administratively prohibited"))
        || has(QStringLiteral("cannot connect to proxy"))) {
        result.stage = SshConnectionStage::Tunnel;
        return result;
    }
    if (has(QStringLiteral("could not resolve hostname"))
        || has(QStringLiteral("name or service not known"))
        || has(QStringLiteral("temporary failure in name resolution"))
        || has(QStringLiteral("nodename nor servname"))) {
        result.stage = SshConnectionStage::Resolve;
        return result;
    }
    if (has(QStringLiteral("kex_exchange_identification"))
        || has(QStringLiteral("ssh_exchange_identification"))
        || has(QStringLiteral("no matching key exchange"))
        || has(QStringLiteral("no matching cipher"))
        || has(QStringLiteral("no matching mac"))
        || has(QStringLiteral("handshake failed"))) {
        result.stage = SshConnectionStage::Handshake;
        return result;
    }
    if (has(QStringLiteral("connection refused"))
        || has(QStringLiteral("connection timed out"))
        || has(QStringLiteral("operation timed out"))
        || has(QStringLiteral("no route to host"))
        || has(QStringLiteral("network is unreachable"))
        || has(QStringLiteral("connection reset"))
        || has(QStringLiteral("broken pipe"))
        || has(QStringLiteral("connection closed"))
        || has(QStringLiteral("connection aborted"))
        || has(QStringLiteral("timed out"))) {
        result.stage = SshConnectionStage::Tcp;
        return result;
    }
    if (isInteractiveOpenSshFailure(text)) {
        result.stage = SshConnectionStage::Authentication;
        result.needsInteraction = true;
    }
    return result;
}

QString openSshFailureGuidance(const SshConnectionStage stage)
{
    if (stage == SshConnectionStage::Authentication
        || stage == SshConnectionStage::HostKey) {
        return QStringLiteral(
            "SSH 服务可达，但在非交互模式下无法完成认证或主机密钥确认。\n"
            "请在终端中连接该主机并完成提示。");
    }
    if (stage == SshConnectionStage::LocalConfig) {
        return QStringLiteral("请检查本地私钥路径、权限和文件格式。");
    }
    return QString();
}

QString addBatchModeToJumpBlocks(QString text)
{
    QStringList lines = text.split(QLatin1Char('\n'));
    for (int i = 0; i < lines.size(); ++i) {
        if (lines.at(i).startsWith(QStringLiteral("Host zerminal-jump-"))) {
            lines.insert(i + 1, QStringLiteral("    BatchMode yes"));
            ++i;
        }
    }
    return lines.join(QLatin1Char('\n'));
}

std::shared_ptr<QFile> materializeSshConfig(const QString &text, QString *error)
{
    auto file = std::make_shared<QTemporaryFile>(
        QDir(QDir::tempPath()).filePath(QStringLiteral("zerminal-ssh-test-XXXXXX")));
    file->setAutoRemove(true);
    if (!file->open()) {
        if (error)
            *error = QStringLiteral("无法创建临时 SSH 配置：%1").arg(file->errorString());
        return nullptr;
    }
    const QByteArray bytes = text.toUtf8();
    if (file->write(bytes) != bytes.size() || !file->flush()) {
        if (error)
            *error = QStringLiteral("无法写入临时 SSH 配置：%1").arg(file->errorString());
        return nullptr;
    }
    file->setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    file->close();
    return file;
}

} // namespace

SshConnectionTester::SshConnectionTester(QObject *parent)
    : QObject(parent)
{
}

SshConnectionTester::~SshConnectionTester()
{
    cancel();
}

void SshConnectionTester::cancel()
{
    if (!running_ && !builtin_ && !process_)
        return;
    running_ = false;
    cleanup();
}

void SshConnectionTester::cleanup()
{
    cleanupProbe();
    if (builtin_) {
        builtin_->disconnect(this);
        builtin_->stop();
        builtin_->deleteLater();
        builtin_ = nullptr;
    }
    targetLabel_.clear();
}

void SshConnectionTester::cleanupProbe()
{
    if (timer_) {
        timer_->disconnect(this);
        timer_->stop();
        timer_->deleteLater();
        timer_ = nullptr;
    }
    if (process_) {
        process_->disconnect(this);
        if (process_->state() != QProcess::NotRunning) {
            process_->kill();
            process_->waitForFinished(500);
        }
        process_->deleteLater();
        process_ = nullptr;
    }
    configFile_.reset();
}

void SshConnectionTester::finish(bool success, bool needsInteraction, const QString &message)
{
    if (!running_)
        return;
    running_ = false;
    const QString label = targetLabel_;
    cleanup();
    const QString fullMessage = label.isEmpty()
        ? message
        : QStringLiteral("%1\n\n%2").arg(label, message);
    emit finished(success, needsInteraction, fullMessage);
}

void SshConnectionTester::initializeDiagnostics(const SshProfile &profile,
                                                const AppConfigData &config, bool jumpOnly)
{
    diagnostics_.clear();
    if (jumpOnly) {
        SshConnectionDiagnostic diagnostic;
        diagnostic.isTarget = false;
        diagnostic.hopIndex = 0;
        diagnostic.name = profile.name;
        diagnostic.host = profile.host;
        diagnostic.user = profile.user;
        diagnostic.port = profile.port;
        diagnostics_.append(diagnostic);
        return;
    }
    for (const QString &jumpId : profile.jumpHostIds) {
        const JumpHost *jump = nullptr;
        for (const JumpHost &candidate : config.jumpHosts) {
            if (candidate.id == jumpId) {
                jump = &candidate;
                break;
            }
        }
        SshConnectionDiagnostic diagnostic;
        diagnostic.hopIndex = diagnostics_.size();
        diagnostic.isTarget = false;
        if (jump) {
            diagnostic.name = jump->name;
            diagnostic.host = jump->host;
            diagnostic.user = jump->user;
            diagnostic.port = jump->port;
        } else {
            diagnostic.name = jumpId;
        }
        diagnostics_.append(diagnostic);
    }
    SshConnectionDiagnostic target;
    target.isTarget = true;
    target.hopIndex = diagnostics_.size();
    target.name = profile.name;
    target.host = profile.host;
    target.user = profile.user;
    target.port = profile.port;
    diagnostics_.append(target);
}

QString SshConnectionTester::diagnosticsReport() const
{
    QStringList lines;
    lines.reserve(diagnostics_.size());
    for (const SshConnectionDiagnostic &diagnostic : diagnostics_)
        lines.append(sshConnectionDiagnosticLine(diagnostic));
    return lines.join(QLatin1Char('\n'));
}

void SshConnectionTester::updateDiagnostic(const SshConnectionDiagnostic &progress)
{
    for (SshConnectionDiagnostic &diagnostic : diagnostics_) {
        if (diagnostic.hopIndex != progress.hopIndex)
            continue;
        diagnostic.stage = progress.stage;
        diagnostic.state = progress.state;
        diagnostic.detail = progress.detail;
        return;
    }
}

void SshConnectionTester::markLaterDiagnosticsSkipped(int failedIndex)
{
    for (SshConnectionDiagnostic &diagnostic : diagnostics_) {
        if (diagnostic.hopIndex <= failedIndex)
            continue;
        diagnostic.state = SshConnectionState::Skipped;
        diagnostic.detail = QStringLiteral("上一跳失败，未继续");
    }
}

void SshConnectionTester::testProfile(const SshProfile &profile, const AppConfigData &config,
                                      SshPromptHandler promptHandler)
{
    if (running_)
        return;
    running_ = true;
    targetLabel_ = QStringLiteral("%1（%2）")
                       .arg(profile.name, endpointText(profile.user, profile.host, profile.port));
    initializeDiagnostics(profile, config, false);

    if (ConfigStore::normalizedSshBackend(profile.backend) == QLatin1String("builtin")) {
        BuiltinSshPlan plan;
        QString error;
        if (!SessionLauncher::buildBuiltinPlan(profile, config, &plan, &error)) {
            finish(false, false, error);
            return;
        }
        const QString message = QStringLiteral("连接成功 · 内置 SSH");
        const int timeoutMs = qMax(20000, qMax(1, config.ssh.connectTimeout) * 1000 + 15000);
        testBuiltin(plan, message, std::move(promptHandler), timeoutMs);
        return;
    }

    testOpenSsh(profile, config, false);
}

void SshConnectionTester::testJumpHost(const JumpHost &jump, const AppConfigData &config,
                                       SshPromptHandler promptHandler)
{
    if (running_)
        return;
    running_ = true;
    targetLabel_ = QStringLiteral("跳板机 %1（%2）")
                       .arg(jump.name, endpointText(jump.user, jump.host, jump.port));

    SshProfile profile;
    profile.id = jump.id;
    profile.name = jump.name;
    profile.host = jump.host;
    profile.user = jump.user;
    profile.port = jump.port;
    profile.identityFile = jump.identityFile;
    profile.authMethod = jump.authMethod;
    initializeDiagnostics(profile, config, true);

    // Jump hosts have no backend of their own.  Follow the backend of the
    // hosts that use them; an unreferenced jump host defaults to OpenSSH
    // unless a password was explicitly configured for the built-in client.
    // This matters because libssh2 1.8 lacks the ECDH/curve25519 key exchange
    // used by modern servers such as OpenSSH 10.
    bool referenced = false;
    bool referencedOnlyByBuiltin = true;
    for (const SshProfile &candidate : config.profiles) {
        if (!candidate.jumpHostIds.contains(jump.id))
            continue;
        referenced = true;
        if (ConfigStore::normalizedSshBackend(candidate.backend) != QLatin1String("builtin")) {
            referencedOnlyByBuiltin = false;
            break;
        }
    }
    if (referenced && !referencedOnlyByBuiltin) {
        profile.backend = QStringLiteral("openssh");
        testOpenSsh(profile, config, true);
        return;
    }
    if (!referenced
        && ConfigStore::normalizedAuthMethod(jump.authMethod) != QLatin1String("password")) {
        profile.backend = QStringLiteral("openssh");
        testOpenSsh(profile, config, true);
        return;
    }
    profile.backend = QStringLiteral("builtin");

    BuiltinSshPlan plan;
    QString error;
    if (!SessionLauncher::buildBuiltinPlan(profile, config, &plan, &error)) {
        finish(false, false, error);
        return;
    }

    const QString jumpId = jump.id;
    SshPromptHandler mapped = [promptHandler, jumpId](const SshPromptRequest &request) {
        SshPromptRequest copy = request;
        const QString prefix = QStringLiteral("profile:") + jumpId + QLatin1Char(':');
        if (copy.vaultKey.startsWith(prefix)) {
            copy.vaultKey = QStringLiteral("jump:")
                + copy.vaultKey.mid(QStringLiteral("profile:").size());
        }
        return promptHandler ? promptHandler(copy) : SshPromptResponse();
    };
    const QString message = QStringLiteral("连接成功 · 内置 SSH");
    const int timeoutMs = qMax(20000, qMax(1, config.ssh.connectTimeout) * 1000 + 15000);
    testBuiltin(plan, message, mapped, timeoutMs);
}

void SshConnectionTester::testBuiltin(const BuiltinSshPlan &plan, const QString &successMessage,
                                      SshPromptHandler promptHandler, int timeoutMs)
{
    builtin_ = new BuiltinSshBackend(this);
    timer_ = new QTimer(this);
    timer_->setSingleShot(true);

    SshPromptHandler wrapped = promptHandler;
    if (promptHandler) {
        wrapped = [this, promptHandler](const SshPromptRequest &request) {
            const bool timerWasActive = timer_ && timer_->isActive();
            const int interval = timer_ ? timer_->interval() : 0;
            if (timer_)
                timer_->stop();
            SshPromptResponse response = promptHandler(request);
            if (running_ && timerWasActive && timer_ && !timer_->isActive())
                timer_->start(interval);
            return response;
        };
    }
    builtin_->setPromptHandler(wrapped);

    connect(builtin_, &BuiltinSshBackend::connectionProgress, this,
            [this](const SshConnectionDiagnostic &progress) {
                updateDiagnostic(progress);
            });
    connect(timer_, &QTimer::timeout, this, [this, timeoutMs]() {
        const QString detail = QStringLiteral("连接超时（%1 秒）").arg(qMax(1, timeoutMs / 1000));
        for (SshConnectionDiagnostic &diagnostic : diagnostics_) {
            if (diagnostic.state != SshConnectionState::Pending
                && diagnostic.state != SshConnectionState::Running) {
                continue;
            }
            diagnostic.stage = SshConnectionStage::Tcp;
            diagnostic.state = SshConnectionState::Failed;
            diagnostic.detail = detail;
            markLaterDiagnosticsSkipped(diagnostic.hopIndex);
            break;
        }
        const QString report = diagnosticsReport();
        finish(false, false,
               report.isEmpty() ? detail : detail + QStringLiteral("\n\n") + report);
    });
    connect(builtin_, &BuiltinSshBackend::connected, this, [this, successMessage]() {
        const QString report = diagnosticsReport();
        finish(true, false,
               report.isEmpty() ? successMessage
                                : successMessage + QStringLiteral("\n\n") + report);
    });
    connect(builtin_, &BuiltinSshBackend::finished, this,
            [this](int, bool, const QString &message) {
                int failedIndex = -1;
                for (const SshConnectionDiagnostic &diagnostic : diagnostics_) {
                    if (diagnostic.state == SshConnectionState::Failed) {
                        failedIndex = diagnostic.hopIndex;
                        break;
                    }
                }
                if (failedIndex < 0) {
                    for (SshConnectionDiagnostic &diagnostic : diagnostics_) {
                        if (diagnostic.state != SshConnectionState::Pending
                            && diagnostic.state != SshConnectionState::Running) {
                            continue;
                        }
                        diagnostic.stage = SshConnectionStage::Shell;
                        diagnostic.state = SshConnectionState::Failed;
                        diagnostic.detail = message;
                        failedIndex = diagnostic.hopIndex;
                        break;
                    }
                }
                if (failedIndex >= 0)
                    markLaterDiagnosticsSkipped(failedIndex);
                const QString report = diagnosticsReport();
                QString text = message.isEmpty() ? QStringLiteral("SSH 连接失败") : message;
                if (!report.isEmpty())
                    text += QStringLiteral("\n\n") + report;
                finish(false, false, text);
            });

    timer_->start(timeoutMs);
    QString error;
    if (!builtin_->start(plan, 80, 24, &error)) {
        finish(false, false, error.isEmpty() ? QStringLiteral("无法启动 SSH 连接") : error);
    }
}

void SshConnectionTester::testOpenSsh(const SshProfile &profile, const AppConfigData &config,
                                      bool jumpOnly)
{
    openSshProfile_ = profile;
    openSshTargetIsJump_ = jumpOnly;
    openSshJumps_.clear();
    openSshProbeIndex_ = 0;
    if (!jumpOnly) {
        for (int jumpIndex = 0; jumpIndex < profile.jumpHostIds.size(); ++jumpIndex) {
            const QString &jumpId = profile.jumpHostIds.at(jumpIndex);
            const JumpHost *found = nullptr;
            for (const JumpHost &jump : config.jumpHosts) {
                if (jump.id == jumpId) {
                    found = &jump;
                    break;
                }
            }
            if (!found) {
                openSshProbeIndex_ = jumpIndex;
                failOpenSshProbe(
                    SshConnectionStage::LocalConfig, false,
                    QStringLiteral("SSH 主机“%1”引用的跳板机已不存在").arg(profile.name));
                return;
            }
            openSshJumps_.append(*found);
        }
    }
    openSshSettings_ = config.ssh;
    openSshProgram_ = SessionLauncher::findSshProgram();
    if (openSshProgram_.isEmpty()) {
        failOpenSshProbe(SshConnectionStage::LocalConfig, false,
                         QStringLiteral("未找到 ssh 命令，请先安装 OpenSSH 客户端"));
        return;
    }
    startOpenSshProbe();
}

void SshConnectionTester::startOpenSshProbe()
{
    SshProfile probeProfile = openSshProfile_;
    QVector<JumpHost> probeJumps;
    if (!openSshTargetIsJump_ && openSshProbeIndex_ < openSshJumps_.size()) {
        const JumpHost &hop = openSshJumps_.at(openSshProbeIndex_);
        SshProfile hopProfile;
        hopProfile.id = hop.id;
        hopProfile.name = hop.name;
        hopProfile.host = hop.host;
        hopProfile.user = hop.user;
        hopProfile.port = hop.port;
        hopProfile.identityFile = hop.identityFile;
        hopProfile.authMethod = hop.authMethod;
        hopProfile.backend = openSshProfile_.backend;
        for (int i = 0; i < openSshProbeIndex_; ++i)
            hopProfile.jumpHostIds.append(openSshJumps_.at(i).id);
        probeProfile = hopProfile;
        probeJumps = openSshJumps_.mid(0, openSshProbeIndex_);
    } else if (!openSshTargetIsJump_) {
        probeJumps = openSshJumps_;
    }

    SshBuildOptions options;
    options.inheritOpenSshConfig = true;
    options.systemConfigPath = QStringLiteral("/etc/ssh/ssh_config");
    const QString userConfig = QDir(QDir::homePath()).filePath(QStringLiteral(".ssh/config"));
    if (QFileInfo::exists(userConfig) && QFileInfo(userConfig).isFile())
        options.userConfigPath = userConfig;

    const SshBuildResult build = SshCommandBuilder::build(
        probeProfile, probeJumps, openSshSettings_, openSshProgram_, options);
    if (!build.ok) {
        failOpenSshProbe(SshConnectionStage::LocalConfig, false, build.error);
        return;
    }
    QStringList args = build.args;
    if (args.isEmpty()) {
        failOpenSshProbe(SshConnectionStage::LocalConfig, false,
                         QStringLiteral("生成 SSH 命令失败"));
        return;
    }
    const QString target = args.takeLast();

    QStringList command;
    if (build.usesConfigFile) {
        QString configError;
        configFile_ = materializeSshConfig(addBatchModeToJumpBlocks(build.configText),
                                           &configError);
        if (!configFile_) {
            failOpenSshProbe(SshConnectionStage::LocalConfig, false, configError);
            return;
        }
        command << QStringLiteral("-F") << configFile_->fileName();
    }
    command << QStringLiteral("-o") << QStringLiteral("BatchMode=yes");
    command << args << target << QStringLiteral("true");

    const int timeoutMs = qBound(15000, qMax(1, openSshSettings_.connectTimeout) * 2000 + 5000,
                                 120000);
    process_ = new QProcess(this);
    process_->setProcessChannelMode(QProcess::SeparateChannels);
    process_->setStandardInputFile(QProcess::nullDevice());
    timer_ = new QTimer(this);
    timer_->setSingleShot(true);
    connect(timer_, &QTimer::timeout, this, [this, timeoutMs]() {
        failOpenSshProbe(SshConnectionStage::Tcp, false,
                         QStringLiteral("连接超时（%1 秒）").arg(timeoutMs / 1000));
    });
    connect(process_, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this](int exitCode, QProcess::ExitStatus status) {
                finishOpenSshProbe(exitCode, status);
            });
    connect(process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (!running_ || !process_ || error != QProcess::FailedToStart)
            return;
        failOpenSshProbe(SshConnectionStage::LocalConfig, false,
                         process_->errorString());
    });

    timer_->start(timeoutMs);
    process_->start(openSshProgram_, command);
}

void SshConnectionTester::finishOpenSshProbe(int exitCode, QProcess::ExitStatus status)
{
    if (!running_ || !process_)
        return;
    const QString output =
        QString::fromLocal8Bit(process_->readAllStandardOutput()).trimmed();
    const QString error =
        QString::fromLocal8Bit(process_->readAllStandardError()).trimmed();
    const QString detail = error.isEmpty() ? output : error;
    const bool ok = (status == QProcess::NormalExit && exitCode == 0);
    if (ok) {
        if (openSshProbeIndex_ >= 0 && openSshProbeIndex_ < diagnostics_.size()) {
            SshConnectionDiagnostic &diagnostic = diagnostics_[openSshProbeIndex_];
            diagnostic.stage = SshConnectionStage::Ready;
            diagnostic.state = SshConnectionState::Succeeded;
            diagnostic.detail = QStringLiteral("认证并执行命令成功");
        }
        cleanupProbe();
        const int probeCount = openSshTargetIsJump_ ? 1 : openSshJumps_.size() + 1;
        if (openSshProbeIndex_ + 1 < probeCount) {
            ++openSshProbeIndex_;
            startOpenSshProbe();
            return;
        }
        const QString report = diagnosticsReport();
        finish(true, false,
               report.isEmpty() ? QStringLiteral("连接成功 · OpenSSH")
                                : QStringLiteral("连接成功 · OpenSSH\n\n") + report);
        return;
    }

    OpenSshFailureInfo failure = classifyOpenSshFailure(detail);
    if (failure.stage == SshConnectionStage::None && detail.isEmpty())
        failure.detail = QStringLiteral("SSH 连接失败（退出码 %1）").arg(exitCode);
    failOpenSshProbe(failure.stage, failure.needsInteraction, failure.detail);
}

void SshConnectionTester::failOpenSshProbe(SshConnectionStage stage, bool needsInteraction,
                                           const QString &detail)
{
    if (!running_)
        return;
    const int failedIndex = openSshProbeIndex_;
    SshConnectionDiagnostic failed;
    if (failedIndex >= 0 && failedIndex < diagnostics_.size()) {
        SshConnectionDiagnostic &diagnostic = diagnostics_[failedIndex];
        diagnostic.stage = stage;
        diagnostic.state = SshConnectionState::Failed;
        diagnostic.detail = limitedDiagnostic(detail);
        failed = diagnostic;
    }
    markLaterDiagnosticsSkipped(failedIndex);
    const QString report = diagnosticsReport();
    QString message;
    if (!failed.host.isEmpty() || !failed.name.isEmpty()) {
        message = QStringLiteral("连接失败 · %1 · %2")
                      .arg(sshConnectionDiagnosticTitle(failed),
                           sshConnectionStageText(stage));
    } else {
        message = QStringLiteral("连接失败 · %1").arg(sshConnectionStageText(stage));
    }
    if (!report.isEmpty())
        message += QStringLiteral("\n\n") + report;
    const QString guidance = openSshFailureGuidance(stage);
    if (!guidance.isEmpty())
        message += QStringLiteral("\n\n") + guidance;
    finish(false, needsInteraction, message);
}

} // namespace zerminal
