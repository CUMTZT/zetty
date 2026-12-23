#include "core/SshConnectionTester.h"

#include "core/BoundedIo.h"
#include "core/BuiltinSshBackend.h"
#include "core/ConfigStore.h"
#include "core/SecureMemory.h"
#include "core/SessionLauncher.h"
#include "core/SshCommandBuilder.h"

#include <QDir>
#include <atomic>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QPointer>
#include <QProcess>
#include <QTemporaryFile>
#include <QTimer>
#include <QUuid>

namespace zerminal {

namespace {

QString endpointText(const QString &user, const QString &host, int port)
{
    QString text = user.isEmpty() ? host : user + QLatin1Char('@') + host;
    if (port != 22)
        text += QLatin1Char(':') + QString::number(port);
    return text;
}

QString forwardTargetText(const QString &host, int port)
{
    const QString targetHost = host.contains(QLatin1Char(':'))
            && !host.startsWith(QLatin1Char('['))
        ? QStringLiteral("[%1]").arg(host)
        : host;
    return targetHost + QLatin1Char(':') + QString::number(port);
}

QString limitedDiagnostic(const QString &text)
{
    const QString trimmed = text.trimmed();
    if (trimmed.size() <= 800)
        return trimmed;
    return trimmed.left(800) + QStringLiteral("…");
}

void drainProcessChannel(QProcess *process, QProcess::ProcessChannel channel,
                         QByteArray *buffer, int maxBytes)
{
    if (!process || !buffer)
        return;
    const QProcess::ProcessChannel previous = process->readChannel();
    process->setReadChannel(channel);
    char chunk[8192];
    for (;;) {
        const qint64 n = process->read(chunk, sizeof(chunk));
        if (n <= 0)
            break;
        appendBoundedTail(buffer, QByteArray(chunk, static_cast<int>(n)), maxBytes);
    }
    process->setReadChannel(previous);
}

struct OpenSshFailureInfo {
    SshConnectionStage stage = SshConnectionStage::None;
    bool needsInteraction = false;
    QString detail;
};

bool authenticationMethodsAllowInteractive(const QString &lower)
{
    int marker = lower.indexOf(QStringLiteral("permission denied"));
    if (marker < 0)
        marker = lower.indexOf(QStringLiteral("authentication failed"));
    if (marker < 0)
        return false;
    const int open = lower.indexOf(QLatin1Char('('), marker);
    if (open < 0)
        return false;
    const int close = lower.indexOf(QLatin1Char(')'), open + 1);
    if (close < 0)
        return false;
    const QStringList methods = lower.mid(open + 1, close - open - 1).split(QLatin1Char(','));
    for (const QString &method : methods) {
        const QString value = method.trimmed();
        if (value == QLatin1String("password")
            || value == QLatin1String("keyboard-interactive")) {
            return true;
        }
    }
    return false;
}

OpenSshFailureInfo classifyOpenSshFailure(const QString &text)
{
    OpenSshFailureInfo result;
    result.detail = text;
    const QString lower = text.toLower();
    const auto has = [&lower](const QString &value) { return lower.contains(value); };

    if (has(QStringLiteral("remote host identification has changed"))
        || has(QStringLiteral("host key has changed"))
        || has(QStringLiteral("offending key"))
        || has(QStringLiteral("revoked host key"))
        || has(QStringLiteral("no matching host key type found"))) {
        result.stage = SshConnectionStage::HostKey;
        result.needsInteraction = false;
        return result;
    }
    if (has(QStringLiteral("host key verification failed"))) {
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
    if (has(QStringLiteral("enter passphrase"))
        || has(QStringLiteral("incorrect passphrase"))) {
        result.stage = SshConnectionStage::Authentication;
        result.needsInteraction = true;
        return result;
    }
    if (has(QStringLiteral("permission denied"))
        || has(QStringLiteral("authentication failed"))) {
        result.stage = SshConnectionStage::Authentication;
        result.needsInteraction = authenticationMethodsAllowInteractive(lower);
        return result;
    }
    if (has(QStringLiteral("no supported authentication methods"))
        || has(QStringLiteral("too many authentication failures"))
        || has(QStringLiteral("sign_and_send_pubkey"))
        || has(QStringLiteral("agent refused operation"))
        || has(QStringLiteral("unable to authenticate"))
        || has(QStringLiteral("authenticating"))) {
        result.stage = SshConnectionStage::Authentication;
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
    if (has(QStringLiteral("unable to negotiate"))
        || has(QStringLiteral("kex_exchange_identification"))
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
    return result;
}

QString openSshFailureGuidance(const SshConnectionStage stage, bool needsInteraction)
{
    if (needsInteraction
        && (stage == SshConnectionStage::Authentication
            || stage == SshConnectionStage::HostKey)) {
        return QStringLiteral(
            "SSH 服务可达，但在非交互模式下无法完成认证或主机密钥确认。\n"
            "请在终端中连接该主机并完成提示。");
    }
    if (stage == SshConnectionStage::HostKey) {
        return QStringLiteral(
            "主机密钥校验失败，请检查 known_hosts 或服务器主机密钥是否变更。");
    }
    if (stage == SshConnectionStage::Authentication) {
        return QStringLiteral(
            "请检查用户名、私钥、SSH Agent 以及服务器允许的认证方式。");
    }
    if (stage == SshConnectionStage::LocalConfig) {
        return QStringLiteral("请检查本地私钥路径、权限和文件格式。");
    }
    if (stage == SshConnectionStage::Handshake) {
        return QStringLiteral(
            "客户端与服务器没有共同支持的 SSH 算法，请检查 ssh 配置。");
    }
    if (stage == SshConnectionStage::Tunnel) {
        return QStringLiteral(
            "请检查跳板机是否允许端口转发以及下一跳地址和端口。");
    }
    if (stage == SshConnectionStage::Shell) {
        return QStringLiteral("请检查服务端是否允许分配终端或执行命令。");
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
        BuiltinSshBackend *backend = builtin_;
        builtin_ = nullptr;
        backend->setPromptHandler({});
        backend->disconnect(this);
        backend->stop();
        // A prompt handler may destroy the tester while promptUser() is still
        // on the stack.  Detach the backend so parent destruction does not
        // delete it mid-call; deleteLater reaps it after the callback returns.
        backend->setParent(nullptr);
        backend->deleteLater();
    }
    targetLabel_.clear();
}

void SshConnectionTester::cleanupProbe()
{
    stopAuthWatch();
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
    if (!openSshAuthControlPath_.isEmpty()) {
        QFile::remove(openSshAuthControlPath_);
        openSshAuthControlPath_.clear();
    }
    openSshStdout_.clear();
    openSshStderr_.clear();
    configFile_.reset();
}

void SshConnectionTester::startAuthWatch()
{
    stopAuthWatch();
    if (!running_ || !openSshProbeAuthOnly_ || openSshAuthControlPath_.isEmpty())
        return;
    authWatcher_ = new QFileSystemWatcher(this);
    connect(authWatcher_, &QFileSystemWatcher::fileChanged, this,
            &SshConnectionTester::checkOpenSshAuthReady);
    connect(authWatcher_, &QFileSystemWatcher::directoryChanged, this,
            &SshConnectionTester::checkOpenSshAuthReady);
    const QFileInfo info(openSshAuthControlPath_);
    const QString directory = info.absolutePath();
    if (!directory.isEmpty() && QDir(directory).exists())
        authWatcher_->addPath(directory);
    if (info.exists())
        authWatcher_->addPath(openSshAuthControlPath_);
    if (authWatcher_->files().isEmpty() && authWatcher_->directories().isEmpty()) {
        authPollTimer_ = new QTimer(this);
        authPollTimer_->setInterval(250);
        connect(authPollTimer_, &QTimer::timeout, this,
                &SshConnectionTester::checkOpenSshAuthReady);
        authPollTimer_->start();
    }
    checkOpenSshAuthReady();
}

void SshConnectionTester::stopAuthWatch()
{
    if (authWatcher_) {
        authWatcher_->disconnect(this);
        const QStringList files = authWatcher_->files();
        if (!files.isEmpty())
            authWatcher_->removePaths(files);
        const QStringList directories = authWatcher_->directories();
        if (!directories.isEmpty())
            authWatcher_->removePaths(directories);
        authWatcher_->deleteLater();
        authWatcher_ = nullptr;
    }
    if (authPollTimer_) {
        authPollTimer_->disconnect(this);
        authPollTimer_->stop();
        authPollTimer_->deleteLater();
        authPollTimer_ = nullptr;
    }
}

void SshConnectionTester::checkOpenSshAuthReady()
{
    if (!running_ || !openSshProbeAuthOnly_ || openSshAuthControlPath_.isEmpty()) {
        stopAuthWatch();
        return;
    }
    if (!QFileInfo::exists(openSshAuthControlPath_))
        return;
    completeOpenSshProbeSuccess();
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
        const int timeoutMs = qMax(20000, qBound(1, config.ssh.connectTimeout, 120) * 1000 + 15000);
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
    // unless password or keyboard-interactive auth was explicitly configured
    // for the built-in client.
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
    const QString jumpAuth = ConfigStore::normalizedAuthMethod(jump.authMethod);
    if (!referenced && jumpAuth != QLatin1String("password")
        && jumpAuth != QLatin1String("keyboard-interactive")) {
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
    SshPromptHandler mapped = [promptHandler, jumpId](
                                  const SshPromptRequest &request,
                                  SshPromptResponseCallback callback,
                                  SshPromptCancelledCallback isCancelled) {
        SshPromptRequest copy = request;
        const QString prefix = QStringLiteral("profile:") + jumpId + QLatin1Char(':');
        if (copy.vaultKey.startsWith(prefix)) {
            copy.vaultKey = QStringLiteral("jump:")
                + copy.vaultKey.mid(QStringLiteral("profile:").size());
        }
        if (!promptHandler) {
            if (callback)
                callback(SshPromptResponse());
            return;
        }
        promptHandler(copy, std::move(callback), std::move(isCancelled));
    };
    const QString message = QStringLiteral("连接成功 · 内置 SSH");
    const int timeoutMs = qMax(20000, qBound(1, config.ssh.connectTimeout, 120) * 1000 + 15000);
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
        QPointer<SshConnectionTester> self(this);
        QPointer<QTimer> expectedTimer(timer_);
        wrapped = [self, expectedTimer, promptHandler](
                      const SshPromptRequest &request,
                      SshPromptResponseCallback callback,
                      SshPromptCancelledCallback isCancelled) {
            if (!self || !self->running_) {
                if (callback)
                    callback(SshPromptResponse());
                return;
            }
            const bool timerWasActive = expectedTimer && expectedTimer->isActive();
            const int interval = expectedTimer ? expectedTimer->interval() : 0;
            if (expectedTimer)
                expectedTimer->stop();
            auto completed = std::make_shared<std::atomic<bool>>(false);
            auto combinedCancelled = [self, isCancelled]() {
                return !self || !self->running_
                    || (isCancelled && isCancelled());
            };
            promptHandler(
                request,
                [self, expectedTimer, timerWasActive, interval, completed,
                 completionCancelled = isCancelled,
                 callback = std::move(callback)](SshPromptResponse response) mutable {
                    if (completed->exchange(true)) {
                        cleanseString(&response.secret);
                        return;
                    }
                    if (!self || !self->running_
                        || (completionCancelled && completionCancelled())) {
                        cleanseString(&response.secret);
                        if (callback)
                            callback(SshPromptResponse());
                        return;
                    }
                    if (timerWasActive && expectedTimer && self->timer_ == expectedTimer
                        && !expectedTimer->isActive()) {
                        expectedTimer->start(interval);
                    }
                    if (callback)
                        callback(std::move(response));
                    else
                        cleanseString(&response.secret);
                },
                std::move(combinedCancelled));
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
    openSshProbeForward_ = !openSshTargetIsJump_
        && openSshProbeIndex_ < openSshJumps_.size();
    openSshProbeAuthOnly_ = openSshTargetIsJump_ && !openSshProbeForward_;

    SshBuildOptions options;
    options.inheritOpenSshConfig = true;
    options.systemConfigPath = QStringLiteral("/etc/ssh/ssh_config");
    const QString userConfig = QDir(QDir::homePath()).filePath(QStringLiteral(".ssh/config"));
    if (QFileInfo::exists(userConfig) && QFileInfo(userConfig).isFile())
        options.userConfigPath = userConfig;
    const QByteArray knownHostsOverride = qgetenv("ZERMINAL_KNOWN_HOSTS");
    if (!knownHostsOverride.isEmpty())
        options.knownHostsPath = QString::fromLocal8Bit(knownHostsOverride);
    SshProfile probeProfile = openSshProfile_;
    probeProfile.remoteCommand.clear();
    if (openSshProbeAuthOnly_) {
        const QString controlPath = SshCommandBuilder::sharedControlPath(
            openSshProfile_, {}, QUuid::createUuid().toString(QUuid::WithoutBraces));
        if (!controlPath.isEmpty()) {
            options.controlPath = controlPath;
            openSshAuthControlPath_ = controlPath;
            const QString userExtraArgs = probeProfile.extraArgs.trimmed();
            probeProfile.extraArgs = userExtraArgs.isEmpty()
                ? QStringLiteral("-N -o ControlPersist=no")
                : QStringLiteral("-N -o ControlPersist=no ") + userExtraArgs;
        } else {
            openSshProbeAuthOnly_ = false;
        }
    }

    const SshBuildResult build = openSshProbeForward_
        ? SshCommandBuilder::buildJumpAliasProbe(
              openSshProfile_, openSshJumps_, openSshProbeIndex_,
              openSshSettings_, openSshProgram_, options)
        : SshCommandBuilder::build(
              probeProfile, openSshTargetIsJump_ ? QVector<JumpHost>() : openSshJumps_,
              openSshSettings_, openSshProgram_, options);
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
    QString separator;
    if (!args.isEmpty() && args.last() == QLatin1String("--"))
        separator = args.takeLast();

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
    command << args;
    if (openSshProbeForward_) {
        const bool nextIsJump = openSshProbeIndex_ + 1 < openSshJumps_.size();
        const QString nextHost = nextIsJump
            ? openSshJumps_.at(openSshProbeIndex_ + 1).host
            : openSshProfile_.host;
        const int nextPort = nextIsJump
            ? openSshJumps_.at(openSshProbeIndex_ + 1).port
            : openSshProfile_.port;
        command << QStringLiteral("-W") << forwardTargetText(nextHost, nextPort);
    }
    if (!separator.isEmpty())
        command << separator;
    command << target;
    if (!openSshProbeForward_ && !openSshProbeAuthOnly_)
        command << QStringLiteral("true");

    const int timeoutMs = qBound(15000, qBound(1, openSshSettings_.connectTimeout, 120) * 2000 + 5000,
                                 120000);
    openSshStdout_.clear();
    openSshStderr_.clear();
    process_ = new QProcess(this);
    process_->setProcessChannelMode(QProcess::SeparateChannels);
    process_->setStandardInputFile(QProcess::nullDevice());
    auto drainStdout = [this]() {
        if (!process_)
            return;
        drainProcessChannel(process_, QProcess::StandardOutput, &openSshStdout_,
                            256 * 1024);
    };
    auto drainStderr = [this]() {
        if (!process_)
            return;
        drainProcessChannel(process_, QProcess::StandardError, &openSshStderr_,
                            256 * 1024);
    };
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
    connect(process_, &QProcess::readyReadStandardOutput, this,
            [this, drainStdout]() {
                if (!running_ || !process_)
                    return;
                drainStdout();
                if (openSshProbeForward_ && !openSshStdout_.isEmpty())
                    completeOpenSshProbeSuccess();
            });
    connect(process_, &QProcess::readyReadStandardError, this,
            [this, drainStderr]() {
                if (!running_ || !process_)
                    return;
                drainStderr();
            });
    connect(process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (!running_ || !process_ || error != QProcess::FailedToStart)
            return;
        failOpenSshProbe(SshConnectionStage::LocalConfig, false,
                         process_->errorString());
    });
    QPointer<QProcess> startedProcess(process_);
    timer_->start(timeoutMs);
    if (openSshProbeAuthOnly_)
        startAuthWatch();
    if (!running_ || !process_ || !startedProcess || process_ != startedProcess)
        return;
    process_->start(openSshProgram_, command);
}

void SshConnectionTester::finishOpenSshProbe(int exitCode, QProcess::ExitStatus status)
{
    if (!running_ || !process_)
        return;
    constexpr int kMaxProbeOutput = 256 * 1024;
    drainProcessChannel(process_, QProcess::StandardOutput, &openSshStdout_,
                        kMaxProbeOutput);
    drainProcessChannel(process_, QProcess::StandardError, &openSshStderr_,
                        kMaxProbeOutput);
    const QString output = QString::fromLocal8Bit(openSshStdout_).trimmed();
    const QString error = QString::fromLocal8Bit(openSshStderr_).trimmed();
    const QString detail = error.isEmpty() ? output : error;
    const bool ok = (status == QProcess::NormalExit && exitCode == 0);
    if (ok || (openSshProbeForward_ && !output.isEmpty())) {
        completeOpenSshProbeSuccess();
        return;
    }

    OpenSshFailureInfo failure = classifyOpenSshFailure(detail);
    if (failure.stage == SshConnectionStage::None && detail.isEmpty())
        failure.detail = QStringLiteral("SSH 连接失败（退出码 %1）").arg(exitCode);
    failOpenSshProbe(failure.stage, failure.needsInteraction, failure.detail);
}

void SshConnectionTester::completeOpenSshProbeSuccess()
{
    if (!running_)
        return;
    const int probeIndex = openSshProbeIndex_;
    if (probeIndex >= 0 && probeIndex < diagnostics_.size()) {
        SshConnectionDiagnostic &diagnostic = diagnostics_[probeIndex];
        diagnostic.state = SshConnectionState::Succeeded;
        if (openSshProbeForward_) {
            diagnostic.stage = SshConnectionStage::Tunnel;
            diagnostic.detail = QStringLiteral("已认证并建立到下一跳的转发");
        } else if (openSshProbeAuthOnly_) {
            diagnostic.stage = SshConnectionStage::Ready;
            diagnostic.detail = QStringLiteral("认证成功（未执行远端命令）");
        } else {
            diagnostic.stage = SshConnectionStage::Ready;
            diagnostic.detail = QStringLiteral("认证并执行命令成功");
        }
    }
    cleanupProbe();
    const int probeCount = openSshTargetIsJump_ ? 1 : openSshJumps_.size() + 1;
    if (probeIndex + 1 < probeCount) {
        openSshProbeIndex_ = probeIndex + 1;
        startOpenSshProbe();
        return;
    }
    const QString report = diagnosticsReport();
    finish(true, false,
           report.isEmpty() ? QStringLiteral("连接成功 · OpenSSH")
                            : QStringLiteral("连接成功 · OpenSSH\n\n") + report);
}

void SshConnectionTester::failOpenSshProbe(SshConnectionStage stage, bool needsInteraction,
                                           const QString &detail)
{
    if (!running_)
        return;
    const int failedIndex = openSshProbeIndex_;
    const bool hasPrecedingJumps = !openSshTargetIsJump_ && failedIndex > 0;
    const bool failedJump = failedIndex >= 0
        && failedIndex < openSshProfile_.jumpHostIds.size();
    SshConnectionDiagnostic failed;
    if (failedIndex >= 0 && failedIndex < diagnostics_.size()) {
        SshConnectionDiagnostic &diagnostic = diagnostics_[failedIndex];
        diagnostic.stage = stage;
        diagnostic.state = SshConnectionState::Failed;
        diagnostic.detail = hasPrecedingJumps
            ? QStringLiteral("%1：%2")
                  .arg(failedJump ? QStringLiteral("到该跳的链路失败")
                                  : QStringLiteral("到目标主机的链路失败"),
                       limitedDiagnostic(detail))
            : limitedDiagnostic(detail);
        failed = diagnostic;
    }
    markLaterDiagnosticsSkipped(failedIndex);
    const QString report = diagnosticsReport();
    QString message;
    if (hasPrecedingJumps && failedJump) {
        const QString name = failedIndex >= 0 && failedIndex < diagnostics_.size()
            ? diagnostics_.at(failedIndex).name
            : QString();
        message = QStringLiteral("连接失败 · %1 · %2")
                      .arg(name.isEmpty()
                               ? QStringLiteral("到跳板机 %1 的链路").arg(failedIndex + 1)
                               : QStringLiteral("到跳板机 %1（%2）的链路")
                                     .arg(failedIndex + 1)
                                     .arg(name),
                           sshConnectionStageText(stage));
    } else if (hasPrecedingJumps) {
        message = QStringLiteral("连接失败 · 到目标主机的链路 · %1")
                      .arg(sshConnectionStageText(stage));
    } else if (!failed.host.isEmpty() || !failed.name.isEmpty()) {
        message = QStringLiteral("连接失败 · %1 · %2")
                      .arg(sshConnectionDiagnosticTitle(failed),
                           sshConnectionStageText(stage));
    } else {
        message = QStringLiteral("连接失败 · %1").arg(sshConnectionStageText(stage));
    }
    if (!report.isEmpty())
        message += QStringLiteral("\n\n") + report;
    const QString guidance = openSshFailureGuidance(stage, needsInteraction);
    if (!guidance.isEmpty())
        message += QStringLiteral("\n\n") + guidance;
    finish(false, needsInteraction, message);
}

} // namespace zerminal
