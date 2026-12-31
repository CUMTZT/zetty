#include "core/SshTunnelManager.h"
#include "core/PrivateFile.h"

#include "core/ConfigStore.h"
#include "core/CredentialVaultKey.h"
#include "core/Logging.h"
#include "core/ProcessRunner.h"
#include "core/ProxyBridge.h"
#include "core/SecretBuffer.h"
#include "core/SecureMemory.h"
#include "core/SessionLauncher.h"
#include "core/SshCommandBuilder.h"
#include "core/SshValidation.h"
#include "core/TempConfigFile.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
#include <QProcess>
#include <QTimer>
#include <QCoreApplication>

namespace zetty {

namespace {

QString bracketedHost(const QString &host)
{
    if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('[')))
        return QStringLiteral("[%1]").arg(host);
    return host;
}

QString listenSpec(const SshTunnel &tunnel)
{
    QString value;
    if (!tunnel.listenAddress.trimmed().isEmpty())
        value = bracketedHost(tunnel.listenAddress.trimmed()) + QLatin1Char(':');
    value += QString::number(tunnel.listenPort);
    return value;
}

bool forwardOption(const SshTunnel &tunnel, QString *option, QString *argument, QString *error)
{
    const TunnelType type = tunnel.type;
    if (!isValidSshBindAddress(tunnel.listenAddress.trimmed())) {
        if (error)
            *error = QCoreApplication::translate("zetty", "监听地址无效：不能包含空格或 @，且不能以 - 开头");
        return false;
    }
    if (!isValidSshPort(tunnel.listenPort)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "监听端口必须在 1-65535 之间");
        return false;
    }
    if (type == TunnelType::Dynamic) {
        if (option)
            *option = QStringLiteral("-D");
        if (argument)
            *argument = listenSpec(tunnel);
        return true;
    }
    if (type != TunnelType::Local && type != TunnelType::Remote) {
        if (error) {
            const QString typeText = tunnelTypeToString(type);
            *error = QCoreApplication::translate("zetty", "未知的隧道类型：%1")
                         .arg(typeText.isEmpty() ? QStringLiteral("unknown")
                                                 : typeText);
        }
        return false;
    }
    if (!isValidSshHost(tunnel.targetHost.trimmed())) {
        if (error)
            *error = QCoreApplication::translate("zetty", "目标主机无效：不能为空、包含空格或 @，且不能以 - 开头");
        return false;
    }
    if (!isValidSshPort(tunnel.targetPort)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "目标端口必须在 1-65535 之间");
        return false;
    }
    if (option)
        *option = type == TunnelType::Remote ? QStringLiteral("-R") : QStringLiteral("-L");
    if (argument) {
        *argument = listenSpec(tunnel) + QLatin1Char(':')
            + bracketedHost(tunnel.targetHost.trimmed()) + QLatin1Char(':')
            + QString::number(tunnel.targetPort);
    }
    return true;
}

QString limitedText(const QString &text)
{
    const QString trimmed = text.trimmed();
    if (trimmed.size() <= 800)
        return trimmed;
    return trimmed.left(800) + QStringLiteral("…");
}

} // namespace

SshTunnelManager::SshTunnelManager(QObject *parent)
    : QObject(parent)
{
}

SshTunnelManager::~SshTunnelManager()
{
    stopAll(false);
}

bool SshTunnelManager::startTunnel(const SshTunnel &tunnel, const AppConfigData &config,
                                   QString *error)
{
    const SshProfile *profile = nullptr;
    for (const SshProfile &candidate : config.profiles) {
        if (candidate.id == tunnel.profileId) {
            profile = &candidate;
            break;
        }
    }
    if (!profile) {
        if (error)
            *error = QCoreApplication::translate("zetty", "该隧道引用的 SSH 主机已不存在");
        return false;
    }
    QVector<JumpHost> jumps;
    for (const QString &jumpId : profile->jumpHostIds) {
        const JumpHost *found = nullptr;
        for (const JumpHost &jump : config.jumpHosts) {
            if (jump.id == jumpId) {
                found = &jump;
                break;
            }
        }
        if (!found) {
            if (error)
                *error = QCoreApplication::translate("zetty", "该主机引用的跳板机配置不完整");
            return false;
        }
        jumps.append(*found);
    }
    return startTunnelInternal(tunnel, *profile, jumps, config.ssh, &config, error);
}

bool SshTunnelManager::startTunnel(const SshTunnel &tunnel, const SshProfile &profile,
                                   const QVector<JumpHost> &jumps,
                                   const SshSettings &sshSettings, QString *error)
{
    // The built-in backend builds its plan from the complete configuration
    // snapshot.  Synthesize one from the supplied primitives so this overload
    // honors the same contract as the AppConfigData overload.
    AppConfigData tunnelConfig;
    tunnelConfig.profiles.append(profile);
    tunnelConfig.jumpHosts = jumps;
    tunnelConfig.ssh = sshSettings;
    return startTunnelInternal(tunnel, profile, jumps, sshSettings, &tunnelConfig, error);
}

bool SshTunnelManager::startTunnelInternal(const SshTunnel &tunnel,
                                           const SshProfile &profile,
                                           const QVector<JumpHost> &jumps,
                                           const SshSettings &sshSettings,
                                           const AppConfigData *config, QString *error)
{
    const QString id = tunnel.id.trimmed();
    if (id.isEmpty()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "隧道缺少 ID");
        return false;
    }
    const auto existing = runtimes_.find(id);
    if (existing != runtimes_.end()
        && (existing->state == State::Starting || existing->state == State::Running)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "隧道正在运行");
        return false;
    }

    Runtime &runtime = runtimes_[id];
    if (runtime.process) {
        runtime.process->disconnect(this);
        runtime.process->kill();
        runtime.process->waitForFinished(1000);
        runtime.process->deleteLater();
        runtime.process = nullptr;
    }
    if (runtime.builtinBackend) {
        BuiltinSshBackend *backend = runtime.builtinBackend;
        runtime.builtinBackend = nullptr;
        backend->setPromptHandler({});
        backend->disconnect(this);
        backend->stop();
        backend->deleteLater();
    }
    runtime.tunnel = tunnel;
    runtime.tunnel.socksUsername = runtime.tunnel.socksUsername.trimmed();
    if (runtime.tunnel.type != TunnelType::Dynamic)
        runtime.tunnel.socksUsername.clear();
    runtime.configFile.reset();
    runtime.proxyAuthKeepAlive.reset();
    QByteArray().swap(runtime.output);
    runtime.error.clear();
    runtime.state = State::Stopped;
    runtime.reusedControlMaster = false;
    runtime.needsInteractiveAuth = false;
    const quint64 generation = ++runtime.generation;

    auto fail = [&](const QString &message) {
        runtime.state = State::Failed;
        runtime.error = message;
        runtime.needsInteractiveAuth = false;
        runtime.configFile.reset();
        runtime.proxyAuthKeepAlive.reset();
        qCWarning(lcTunnel) << "Tunnel start failed:" << id << message;
        emit tunnelStateChanged(id);
        if (error)
            *error = message;
        return false;
    };

    QString forwardFlag;
    QString forwardArgument;
    QString validationError;
    if (!forwardOption(tunnel, &forwardFlag, &forwardArgument, &validationError))
        return fail(validationError);

    const SshBackend backend = profile.backend;
    if (!runtime.tunnel.socksUsername.isEmpty()) {
        if (backend != SshBackend::Builtin) {
            return fail(QCoreApplication::translate("zetty", "SOCKS5 用户名/密码认证仅支持内置 SSH 隧道"));
        }
        if (runtime.tunnel.socksUsername.toUtf8().size() > 255)
            return fail(QCoreApplication::translate("zetty", "SOCKS5 用户名不能超过 255 字节"));
    }
    if (backend == SshBackend::Builtin) {
        if (!config)
            return fail(QCoreApplication::translate("zetty", "内置 SSH 隧道需要完整的主机配置"));
        BuiltinSshPlan plan;
        QString planError;
        if (!SessionLauncher::buildBuiltinPlan(profile, *config, &plan, &planError))
            return fail(planError.isEmpty() ? QCoreApplication::translate("zetty", "无法构建内置 SSH 连接")
                                            : planError);

        BuiltinSshBackend *builtin = new BuiltinSshBackend(this);
        builtin->setPromptHandler(promptHandler_);
        runtime.builtinBackend = builtin;
        runtime.state = State::Starting;
        const QString tunnelId = id;
        connect(builtin, &BuiltinSshBackend::connected, this,
                [this, tunnelId, builtin]() {
                    auto it = runtimes_.find(tunnelId);
                    if (it == runtimes_.end() || it->builtinBackend != builtin
                        || it->state == State::Stopped) {
                        return;
                    }
                    it->state = State::Running;
                    it->error.clear();
                    it->needsInteractiveAuth = false;
                    emit tunnelStateChanged(tunnelId);
                });
        connect(builtin, &BuiltinSshBackend::finished, this,
                [this, tunnelId, builtin](int, bool, const QString &message) {
                    finishBuiltinTunnel(tunnelId, builtin, message);
                });
        QString startError;
        if (!builtin->startTunnel(plan, runtime.tunnel, &startError)) {
            builtin->setPromptHandler({});
            builtin->disconnect(this);
            builtin->stop();
            builtin->deleteLater();
            runtime.builtinBackend = nullptr;
            return fail(startError.isEmpty() ? QCoreApplication::translate("zetty", "无法启动内置 SSH 隧道")
                                             : startError);
        }
        qCInfo(lcTunnel) << "Builtin tunnel started:" << id
                         << tunnelTypeToString(runtime.tunnel.type);
        emit tunnelStateChanged(id);
        if (error)
            error->clear();
        return true;
    }
    if (backend != SshBackend::OpenSsh)
        return fail(QCoreApplication::translate("zetty", "SSH 隧道只支持 OpenSSH 或内置 SSH 后端主机"));

    const QString ssh = SessionLauncher::findSshProgram();
    if (ssh.isEmpty())
        return fail(QCoreApplication::translate("zetty", "未找到 ssh 命令，请先安装 OpenSSH 客户端"));

    SshBuildOptions options;
    options.inheritOpenSshConfig = true;
    options.batchMode = true;
    options.noSession = true;
    const QString userConfig = QDir(ConfigStore::sshDirectory()).filePath(QStringLiteral("config"));
    if (QFileInfo::exists(userConfig) && QFileInfo(userConfig).isFile())
        options.userConfigPath = userConfig;
    const QString knownHostsOverride = TempConfigFile::knownHostsOverride();
    if (!knownHostsOverride.isEmpty())
        options.knownHostsPath = knownHostsOverride;

    const QString controlPath = controlPathLookup_
        ? controlPathLookup_(profile, jumps)
        : QString();
    if (!controlPath.isEmpty()) {
        options.controlPath = controlPath;
        options.reuseControlMaster = true;
        runtime.reusedControlMaster = true;
    }

    if (controlPath.isEmpty() && profile.proxy.isEnabled() && profile.proxy.authEnabled) {
        if (!promptHandler_) {
            return fail(QCoreApplication::translate("zetty",
                "OpenSSH 隧道通过带认证代理启动时需要可用的代理密码提示"));
        }
        runtime.state = State::Starting;
        runtime.error.clear();
        runtime.needsInteractiveAuth = false;
        QPointer<SshTunnelManager> self(this);
        emit tunnelStateChanged(id);
        if (!self)
            return false;
        {
            auto current = runtimes_.find(id);
            if (current == runtimes_.end() || current->generation != generation
                || current->state != State::Starting) {
                if (error) {
                    if (current != runtimes_.end()
                        && current->generation == generation
                        && current->state == State::Failed) {
                        *error = current->error;
                    } else {
                        *error = QCoreApplication::translate("zetty", "隧道启动已取消");
                    }
                }
                return false;
            }
        }

        SshPromptRequest prompt;
        prompt.type = SshPromptRequest::Type::ProxyPassword;
        prompt.vaultKey = CredentialVaultKey::profile(
            profile.id, CredentialVaultKey::Kind::ProxyPassword);
        prompt.hopTitle = QCoreApplication::translate("zetty", "代理服务器");
        prompt.host = profile.proxy.host;
        prompt.port = profile.proxy.port;
        prompt.user = profile.proxy.username;
        const SshProfile profileCopy = profile;
        const QVector<JumpHost> jumpsCopy = jumps;
        const SshSettings sshSettingsCopy = sshSettings;
        const SshBuildOptions optionsCopy = options;
        const QString sshCopy = ssh;
        promptHandler_(
            prompt,
            [self, id, generation, profileCopy, jumpsCopy, sshSettingsCopy,
             optionsCopy, sshCopy](SshPromptResponse response) mutable {
                if (!self) {
                    cleanseString(&response.secret);
                    return;
                }
                auto it = self->runtimes_.find(id);
                if (it == self->runtimes_.end() || it->generation != generation
                    || it->state != State::Starting || it->process
                    || it->builtinBackend) {
                    cleanseString(&response.secret);
                    return;
                }
                if (!response.accepted) {
                    cleanseString(&response.secret);
                    it->state = State::Failed;
                    it->error = QCoreApplication::translate("zetty", "已取消输入代理密码");
                    it->needsInteractiveAuth = false;
                    it->configFile.reset();
                    it->proxyAuthKeepAlive.reset();
                    qCWarning(lcTunnel) << "Tunnel start failed:" << id
                                        << it->error;
                    emit self->tunnelStateChanged(id);
                    return;
                }
                QString secret = std::move(response.secret);
                StringCleanser secretCleanser(&secret);
                QByteArray utf8 = secret.toUtf8();
                ByteArrayCleanser utf8Cleanser(&utf8);
                SecretBuffer buffer;
                buffer.assign(utf8.constData(), utf8.size());
                QString authPath;
                QString authError;
                std::shared_ptr<QFile> authFile =
                    materializeProxyAuthFile(buffer, &authPath, &authError);
                if (!authFile) {
                    auto failed = self->runtimes_.find(id);
                    if (failed != self->runtimes_.end()
                        && failed->generation == generation
                        && failed->state == State::Starting) {
                        failed->state = State::Failed;
                        failed->error = authError.isEmpty()
                            ? QCoreApplication::translate("zetty", "无法准备代理凭据") : authError;
                        failed->needsInteractiveAuth = false;
                        failed->configFile.reset();
                        failed->proxyAuthKeepAlive.reset();
                        qCWarning(lcTunnel) << "Tunnel start failed:" << id
                                            << failed->error;
                        emit self->tunnelStateChanged(id);
                    }
                    return;
                }
                auto ready = self->runtimes_.find(id);
                if (ready == self->runtimes_.end() || ready->generation != generation
                    || ready->state != State::Starting || ready->process
                    || ready->builtinBackend) {
                    return;
                }
                ready->proxyAuthKeepAlive = authFile;
                SshBuildOptions buildOptions = optionsCopy;
                buildOptions.proxyAuthFile = authPath;
                QString launchError;
                if (!self->launchOpenSshTunnel(id, profileCopy, jumpsCopy,
                                               sshSettingsCopy, buildOptions, sshCopy,
                                               generation, false, &launchError)) {
                    qCWarning(lcTunnel) << "Tunnel start failed after proxy auth:"
                                        << id << launchError;
                }
            },
            [self, id, generation]() {
                if (!self)
                    return true;
                const auto it = self->runtimes_.constFind(id);
                return it == self->runtimes_.constEnd()
                    || it->generation != generation
                    || it->state != State::Starting || it->process
                    || it->builtinBackend;
            });
        if (!self)
            return false;
        const auto current = runtimes_.find(id);
        if (current != runtimes_.end() && current->generation == generation
            && current->state == State::Failed) {
            if (error)
                *error = current->error;
            return false;
        }
        if (current == runtimes_.end() || current->generation != generation
            || current->state == State::Stopped) {
            if (error)
                *error = QCoreApplication::translate("zetty", "隧道启动已取消");
            return false;
        }
        if (error)
            error->clear();
        return true;
    }

    runtime.state = State::Starting;
    if (!launchOpenSshTunnel(id, profile, jumps, sshSettings, options, ssh,
                             generation, true, error)) {
        return false;
    }
    return true;
}

bool SshTunnelManager::launchOpenSshTunnel(
    const QString &id, const SshProfile &profile, const QVector<JumpHost> &jumps,
    const SshSettings &sshSettings, const SshBuildOptions &options,
    const QString &ssh, quint64 generation, bool emitStartingSignal,
    QString *error)
{
    const auto fail = [&](const QString &message) {
        auto it = runtimes_.find(id);
        if (it != runtimes_.end() && it->generation == generation) {
            it->state = State::Failed;
            it->error = message;
            it->needsInteractiveAuth = false;
            it->configFile.reset();
            it->proxyAuthKeepAlive.reset();
            qCWarning(lcTunnel) << "Tunnel start failed:" << id << message;
            emit tunnelStateChanged(id);
        }
        if (error)
            *error = message;
        return false;
    };

    auto it = runtimes_.find(id);
    if (it == runtimes_.end() || it->generation != generation
        || it->state == State::Stopped) {
        const QString message = QCoreApplication::translate("zetty", "隧道启动已取消");
        if (error)
            *error = message;
        return false;
    }
    Runtime &runtime = *it;

    QString forwardFlag;
    QString forwardArgument;
    QString validationError;
    if (!forwardOption(runtime.tunnel, &forwardFlag, &forwardArgument,
                       &validationError)) {
        return fail(validationError);
    }

    SshProfile tunnelProfile = profile;
    tunnelProfile.remoteCommand.clear();
    const SshBuildResult build =
        SshCommandBuilder::build(tunnelProfile, jumps, sshSettings, ssh, options);
    if (!build.ok)
        return fail(build.error);
    QStringList args = build.args;
    if (args.isEmpty())
        return fail(QCoreApplication::translate("zetty", "生成 ssh 命令失败"));
    const QString target = args.takeLast();
    QString separator;
    if (!args.isEmpty() && args.last() == QLatin1String("--"))
        separator = args.takeLast();

    if (build.usesConfigFile) {
        QString configError;
        runtime.configFile = TempConfigFile::materialize(
            QStringLiteral("zetty-tunnel-XXXXXX"), QCoreApplication::translate("zetty", "隧道"),
            build.configText, &configError);
        if (!runtime.configFile)
            return fail(configError);
    }

    QStringList command;
    if (runtime.configFile)
        command << QStringLiteral("-F") << runtime.configFile->fileName();
    command << QStringLiteral("-o") << QStringLiteral("ExitOnForwardFailure=yes");
    command << args;
    command << forwardFlag << forwardArgument;
    if (!separator.isEmpty())
        command << separator;
    command << target;

    QProcess *process = new QProcess(this);
    process->setProcessChannelMode(QProcess::MergedChannels);
    process->setStandardInputFile(QProcess::nullDevice());
    runtime.process = process;
    runtime.state = State::Starting;

    connect(process, &QProcess::readyReadStandardOutput, this, [this, id, process]() {
        auto current = runtimes_.find(id);
        if (current == runtimes_.end() || current->process != process)
            return;
        ProcessRunner::drainCurrentChannel(process, &current->output, 128 * 1024,
                                           ProcessRunner::BufferPolicy::KeepTail);
    });
    connect(process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, id, process](int exitCode, QProcess::ExitStatus status) {
                finishTunnel(id, process, exitCode, status);
            });

    process->start(ssh, command);
    if (!process->waitForStarted(1500)) {
        const QString message =
            QCoreApplication::translate("zetty", "无法启动隧道进程：%1").arg(process->errorString());
        process->disconnect(this);
        process->deleteLater();
        runtime.process = nullptr;
        return fail(message);
    }
    qCInfo(lcTunnel) << "OpenSSH tunnel started:" << id
                     << tunnelTypeToString(runtime.tunnel.type);
    if (emitStartingSignal)
        emit tunnelStateChanged(id);
    QTimer::singleShot(350, this, [this, id, generation]() {
        auto current = runtimes_.find(id);
        if (current == runtimes_.end() || current->generation != generation
            || current->state != State::Starting || !current->process
            || current->process->state() != QProcess::Running) {
            return;
        }
        current->state = State::Running;
        emit tunnelStateChanged(id);
    });
    if (error)
        error->clear();
    return true;
}

void SshTunnelManager::stopTunnel(const QString &tunnelId)
{
    stopTunnelInternal(tunnelId, true);
}

void SshTunnelManager::stopTunnelInternal(const QString &tunnelId, bool emitSignal)
{
    auto it = runtimes_.find(tunnelId);
    if (it == runtimes_.end())
        return;
    Runtime &runtime = *it;
    if (!runtime.process && !runtime.builtinBackend && !runtime.configFile
        && !runtime.proxyAuthKeepAlive
        && runtime.state == State::Stopped && runtime.error.isEmpty()
        && !runtime.needsInteractiveAuth) {
        return;
    }
    ++runtime.generation;
    if (runtime.process) {
        runtime.process->disconnect(this);
        runtime.process->kill();
        runtime.process->waitForFinished(1000);
        runtime.process->deleteLater();
        runtime.process = nullptr;
    }
    if (runtime.builtinBackend) {
        BuiltinSshBackend *backend = runtime.builtinBackend;
        runtime.builtinBackend = nullptr;
        backend->setPromptHandler({});
        backend->disconnect(this);
        backend->stop();
        backend->deleteLater();
    }
    runtime.configFile.reset();
    runtime.proxyAuthKeepAlive.reset();
    runtime.state = State::Stopped;
    runtime.error.clear();
    runtime.needsInteractiveAuth = false;
    QByteArray().swap(runtime.output);
    qCDebug(lcTunnel) << "Tunnel stopped:" << tunnelId;
    if (emitSignal)
        emit tunnelStateChanged(tunnelId);
}

void SshTunnelManager::stopAll()
{
    stopAll(true);
}

void SshTunnelManager::stopAll(bool emitSignals)
{
    const QStringList ids = runtimes_.keys();
    for (const QString &id : ids)
        stopTunnelInternal(id, emitSignals);
}

bool SshTunnelManager::isActive(const QString &tunnelId) const
{
    const auto it = runtimes_.constFind(tunnelId);
    return it != runtimes_.constEnd()
        && (it->state == State::Starting || it->state == State::Running);
}

QStringList SshTunnelManager::activeTunnelIds() const
{
    QStringList ids;
    for (auto it = runtimes_.constBegin(); it != runtimes_.constEnd(); ++it) {
        if (it->state == State::Starting || it->state == State::Running)
            ids.append(it.key());
    }
    return ids;
}

SshTunnelManager::State SshTunnelManager::state(const QString &tunnelId) const
{
    const auto it = runtimes_.constFind(tunnelId);
    return it == runtimes_.constEnd() ? State::Stopped : it->state;
}

QString SshTunnelManager::lastError(const QString &tunnelId) const
{
    const auto it = runtimes_.constFind(tunnelId);
    return it == runtimes_.constEnd() ? QString() : it->error;
}

bool SshTunnelManager::needsInteractiveAuthentication(const QString &tunnelId) const
{
    const auto it = runtimes_.constFind(tunnelId);
    return it != runtimes_.constEnd() && it->needsInteractiveAuth;
}

void SshTunnelManager::finishTunnel(const QString &tunnelId, QProcess *process, int exitCode,
                                    QProcess::ExitStatus status)
{
    auto it = runtimes_.find(tunnelId);
    if (it == runtimes_.end() || it->process != process)
        return;
    Runtime &runtime = *it;
    ProcessRunner::drainCurrentChannel(process, &runtime.output, 128 * 1024,
                                       ProcessRunner::BufferPolicy::KeepTail);
    process->disconnect(this);
    process->deleteLater();
    runtime.process = nullptr;
    runtime.configFile.reset();
    runtime.proxyAuthKeepAlive.reset();
    runtime.state = State::Failed;
    runtime.error = friendlyError(runtime, exitCode, status);
    runtime.needsInteractiveAuth = requiresInteractiveTerminal(runtime);
    qCWarning(lcTunnel) << "OpenSSH tunnel ended:" << tunnelId
                        << "exitCode=" << exitCode << runtime.error;
    QByteArray().swap(runtime.output);
    emit tunnelStateChanged(tunnelId);
}

void SshTunnelManager::finishBuiltinTunnel(const QString &tunnelId,
                                           BuiltinSshBackend *backend,
                                           const QString &message)
{
    auto it = runtimes_.find(tunnelId);
    if (it == runtimes_.end() || it->builtinBackend != backend)
        return;
    Runtime &runtime = *it;
    runtime.builtinBackend = nullptr;
    backend->disconnect(this);
    backend->deleteLater();
    runtime.proxyAuthKeepAlive.reset();
    if (runtime.state == State::Stopped)
        return;
    runtime.state = State::Failed;
    runtime.error = message.trimmed().isEmpty()
        ? QCoreApplication::translate("zetty", "内置 SSH 隧道连接已断开") : limitedText(message);
    runtime.needsInteractiveAuth = false;
    qCWarning(lcTunnel) << "Builtin tunnel ended:" << tunnelId << runtime.error;
    emit tunnelStateChanged(tunnelId);
}

bool SshTunnelManager::requiresInteractiveTerminal(const Runtime &runtime) const
{
    const QString lower = QString::fromLocal8Bit(runtime.output).trimmed().toLower();
    if (lower.contains(QStringLiteral("remote port forwarding failed"))
        || lower.contains(QStringLiteral("administratively prohibited"))
        || lower.contains(QStringLiteral("address already in use"))
        || lower.contains(QStringLiteral("cannot listen to port"))
        || lower.contains(QStringLiteral("could not request local forwarding"))) {
        return false;
    }
    if (lower.contains(QStringLiteral("permission denied"))
        && (lower.contains(QStringLiteral("bind")) || lower.contains(QStringLiteral("listen"))
            || lower.contains(QStringLiteral("forwarding")))) {
        return false;
    }
    return lower.contains(QStringLiteral("permission denied"))
        || lower.contains(QStringLiteral("authentication failed"))
        || lower.contains(QStringLiteral("no supported authentication methods"))
        || lower.contains(QStringLiteral("host key verification failed"))
        || lower.contains(QStringLiteral("enter passphrase"))
        || lower.contains(QStringLiteral("keyboard-interactive"))
        || lower.contains(QStringLiteral("too many authentication failures"));
}

QString SshTunnelManager::friendlyError(const Runtime &runtime, int exitCode,
                                        QProcess::ExitStatus status) const
{
    const QString output = QString::fromLocal8Bit(runtime.output).trimmed();
    const QString lower = output.toLower();
    if (lower.contains(QStringLiteral("remote port forwarding failed"))
        || lower.contains(QStringLiteral("administratively prohibited"))) {
        return QCoreApplication::translate("zetty", "远端端口 %1 可能已被占用或不被允许转发")
            .arg(runtime.tunnel.listenPort);
    }
    if (lower.contains(QStringLiteral("permission denied"))
        && (lower.contains(QStringLiteral("bind")) || lower.contains(QStringLiteral("listen"))
            || lower.contains(QStringLiteral("forwarding")))) {
        return QCoreApplication::translate("zetty", "端口 %1 无权限监听").arg(runtime.tunnel.listenPort);
    }
    if (lower.contains(QStringLiteral("address already in use"))
        || lower.contains(QStringLiteral("cannot listen to port"))
        || lower.contains(QStringLiteral("could not request local forwarding"))) {
        return QCoreApplication::translate("zetty", "%1端口 %2 已被占用")
            .arg(runtime.tunnel.type == TunnelType::Remote
                     ? QCoreApplication::translate("zetty", "远端") : QCoreApplication::translate("zetty", "本地"))
            .arg(runtime.tunnel.listenPort);
    }
    if (lower.contains(QStringLiteral("permission denied"))
        || lower.contains(QStringLiteral("authentication failed"))
        || lower.contains(QStringLiteral("no supported authentication methods"))
        || lower.contains(QStringLiteral("host key verification failed"))
        || lower.contains(QStringLiteral("enter passphrase"))) {
        QString message = QCoreApplication::translate("zetty", "SSH 认证失败，请检查密钥、用户名、known_hosts 或认证方式");
        if (!runtime.reusedControlMaster)
            message += QCoreApplication::translate("zetty", "；交互认证时请在主机终端中完成认证后重试");
        return message;
    }
    if (lower.contains(QStringLiteral("control socket")) && runtime.reusedControlMaster)
        return QCoreApplication::translate("zetty", "无法使用终端连接共享，请重新打开该终端后再启动隧道");
    if (!output.isEmpty())
        return limitedText(output);
    if (status == QProcess::NormalExit && exitCode == 0)
        return QCoreApplication::translate("zetty", "隧道连接已断开");
    return QCoreApplication::translate("zetty", "隧道进程已退出（退出码 %1）").arg(exitCode);
}

} // namespace zetty
