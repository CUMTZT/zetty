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
    if (timer_) {
        timer_->disconnect(this);
        timer_->stop();
        timer_->deleteLater();
        timer_ = nullptr;
    }
    if (builtin_) {
        builtin_->disconnect(this);
        builtin_->stop();
        builtin_->deleteLater();
        builtin_ = nullptr;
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
    targetLabel_.clear();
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

void SshConnectionTester::testProfile(const SshProfile &profile, const AppConfigData &config,
                                      SshPromptHandler promptHandler)
{
    if (running_)
        return;
    running_ = true;
    targetLabel_ = QStringLiteral("%1（%2）")
                       .arg(profile.name, endpointText(profile.user, profile.host, profile.port));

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

    testOpenSsh(profile, config);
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
        testOpenSsh(profile, config);
        return;
    }
    if (!referenced
        && ConfigStore::normalizedAuthMethod(jump.authMethod) != QLatin1String("password")) {
        profile.backend = QStringLiteral("openssh");
        testOpenSsh(profile, config);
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

    connect(timer_, &QTimer::timeout, this, [this, timeoutMs]() {
        finish(false, false, QStringLiteral("连接超时（%1 秒）").arg(qMax(1, timeoutMs / 1000)));
    });
    connect(builtin_, &BuiltinSshBackend::connected, this, [this, successMessage]() {
        finish(true, false, successMessage);
    });
    connect(builtin_, &BuiltinSshBackend::finished, this,
            [this](int, bool, const QString &message) {
                finish(false, false, message.isEmpty() ? QStringLiteral("SSH 连接失败") : message);
            });

    timer_->start(timeoutMs);
    QString error;
    if (!builtin_->start(plan, 80, 24, &error)) {
        finish(false, false, error.isEmpty() ? QStringLiteral("无法启动 SSH 连接") : error);
    }
}

void SshConnectionTester::testOpenSsh(const SshProfile &profile, const AppConfigData &config)
{
    QVector<JumpHost> jumps;
    for (const QString &jumpId : profile.jumpHostIds) {
        const JumpHost *found = nullptr;
        for (const JumpHost &jump : config.jumpHosts) {
            if (jump.id == jumpId) {
                found = &jump;
                break;
            }
        }
        if (!found) {
            finish(false, false,
                   QStringLiteral("SSH 主机“%1”引用的跳板机已不存在").arg(profile.name));
            return;
        }
        jumps.append(*found);
    }

    const QString ssh = SessionLauncher::findSshProgram();
    if (ssh.isEmpty()) {
        finish(false, false, QStringLiteral("未找到 ssh 命令，请先安装 OpenSSH 客户端"));
        return;
    }

    SshBuildOptions options;
    options.inheritOpenSshConfig = true;
    options.systemConfigPath = QStringLiteral("/etc/ssh/ssh_config");
    const QString userConfig = QDir(QDir::homePath()).filePath(QStringLiteral(".ssh/config"));
    if (QFileInfo::exists(userConfig) && QFileInfo(userConfig).isFile())
        options.userConfigPath = userConfig;

    const SshBuildResult build =
        SshCommandBuilder::build(profile, jumps, config.ssh, ssh, options);
    if (!build.ok) {
        finish(false, false, build.error);
        return;
    }
    QStringList args = build.args;
    if (args.isEmpty()) {
        finish(false, false, QStringLiteral("生成 SSH 命令失败"));
        return;
    }
    const QString target = args.takeLast();

    QStringList command;
    if (build.usesConfigFile) {
        QString configError;
        configFile_ = materializeSshConfig(addBatchModeToJumpBlocks(build.configText),
                                           &configError);
        if (!configFile_) {
            finish(false, false, configError);
            return;
        }
        command << QStringLiteral("-F") << configFile_->fileName();
    }
    command << QStringLiteral("-o") << QStringLiteral("BatchMode=yes");
    command << args << target << QStringLiteral("true");

    const QString successMessage = QStringLiteral("连接成功 · OpenSSH");
    const int timeoutMs = qBound(15000, qMax(1, config.ssh.connectTimeout) * 2000 + 5000,
                                 120000);

    process_ = new QProcess(this);
    process_->setProcessChannelMode(QProcess::SeparateChannels);
    process_->setStandardInputFile(QProcess::nullDevice());
    timer_ = new QTimer(this);
    timer_->setSingleShot(true);
    connect(timer_, &QTimer::timeout, this, [this, timeoutMs]() {
        finish(false, false, QStringLiteral("连接超时（%1 秒）").arg(timeoutMs / 1000));
    });
    connect(process_, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, successMessage](int exitCode, QProcess::ExitStatus status) {
                if (!running_ || !process_)
                    return;
                const QString output =
                    QString::fromLocal8Bit(process_->readAllStandardOutput()).trimmed();
                const QString error =
                    QString::fromLocal8Bit(process_->readAllStandardError()).trimmed();
                const QString detail = error.isEmpty() ? output : error;
                if (status == QProcess::NormalExit && exitCode == 0) {
                    finish(true, false, successMessage);
                    return;
                }
                if (isInteractiveOpenSshFailure(detail)) {
                    finish(false, true,
                           QStringLiteral(
                               "SSH 服务可达，但在非交互模式下无法完成认证或主机密钥确认。\n\n"
                               "请在终端中连接该主机并完成提示。\n\n%1")
                               .arg(limitedDiagnostic(detail)));
                    return;
                }
                finish(false, false,
                       detail.isEmpty()
                           ? QStringLiteral("SSH 连接失败（退出码 %1）").arg(exitCode)
                           : detail);
            });
    connect(process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (!running_ || !process_ || error != QProcess::FailedToStart)
            return;
        finish(false, false, process_->errorString());
    });

    timer_->start(timeoutMs);
    process_->start(ssh, command);
}

} // namespace zerminal
