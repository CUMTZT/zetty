#include "core/SshTunnelManager.h"

#include "core/ConfigStore.h"
#include "core/SessionLauncher.h"
#include "core/SshCommandBuilder.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryFile>
#include <QTimer>

namespace zerminal {

namespace {

bool hasControlOrSpace(const QString &value)
{
    for (const QChar ch : value) {
        if (ch.isSpace() || ch.unicode() < 0x20 || ch.unicode() == 0x7f)
            return true;
    }
    return false;
}

bool validBindAddress(const QString &value)
{
    if (value.isEmpty())
        return true;
    return !value.startsWith(QLatin1Char('-')) && !value.contains(QLatin1Char('@'))
        && !hasControlOrSpace(value);
}

bool validTargetHost(const QString &value)
{
    return !value.isEmpty() && !value.startsWith(QLatin1Char('-'))
        && !value.contains(QLatin1Char('@')) && !hasControlOrSpace(value);
}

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
    const QString type = tunnel.type.trimmed().toLower();
    if (!validBindAddress(tunnel.listenAddress.trimmed())) {
        if (error)
            *error = QStringLiteral("监听地址无效：不能包含空格或 @，且不能以 - 开头");
        return false;
    }
    if (tunnel.listenPort < 1 || tunnel.listenPort > 65535) {
        if (error)
            *error = QStringLiteral("监听端口必须在 1-65535 之间");
        return false;
    }
    if (type == QLatin1String("dynamic")) {
        if (option)
            *option = QStringLiteral("-D");
        if (argument)
            *argument = listenSpec(tunnel);
        return true;
    }
    if (type != QLatin1String("local") && type != QLatin1String("remote")) {
        if (error)
            *error = QStringLiteral("未知的隧道类型：%1").arg(tunnel.type);
        return false;
    }
    if (!validTargetHost(tunnel.targetHost.trimmed())) {
        if (error)
            *error = QStringLiteral("目标主机无效：不能为空、包含空格或 @，且不能以 - 开头");
        return false;
    }
    if (tunnel.targetPort < 1 || tunnel.targetPort > 65535) {
        if (error)
            *error = QStringLiteral("目标端口必须在 1-65535 之间");
        return false;
    }
    if (option)
        *option = type == QLatin1String("remote") ? QStringLiteral("-R") : QStringLiteral("-L");
    if (argument) {
        *argument = listenSpec(tunnel) + QLatin1Char(':')
            + bracketedHost(tunnel.targetHost.trimmed()) + QLatin1Char(':')
            + QString::number(tunnel.targetPort);
    }
    return true;
}

std::shared_ptr<QFile> materializeConfig(const QString &text, QString *error)
{
    auto file = std::make_shared<QTemporaryFile>(
        QDir(QDir::tempPath()).filePath(QStringLiteral("zerminal-tunnel-XXXXXX")));
    file->setAutoRemove(true);
    if (!file->open()) {
        if (error)
            *error = QStringLiteral("无法创建隧道临时配置：%1").arg(file->errorString());
        return nullptr;
    }
    const QByteArray bytes = text.toUtf8();
    if (file->write(bytes) != bytes.size() || !file->flush()) {
        if (error)
            *error = QStringLiteral("无法写入隧道临时配置：%1").arg(file->errorString());
        return nullptr;
    }
    file->setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    file->close();
    return file;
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
    stopAll();
}

bool SshTunnelManager::startTunnel(const SshTunnel &tunnel, const SshProfile &profile,
                                   const QVector<JumpHost> &jumps,
                                   const SshSettings &sshSettings, QString *error)
{
    const QString id = tunnel.id.trimmed();
    if (id.isEmpty()) {
        if (error)
            *error = QStringLiteral("隧道缺少 ID");
        return false;
    }
    const auto existing = runtimes_.find(id);
    if (existing != runtimes_.end()
        && (existing->state == State::Starting || existing->state == State::Running)) {
        if (error)
            *error = QStringLiteral("隧道正在运行");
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
    runtime.tunnel = tunnel;
    runtime.tunnel.type = runtime.tunnel.type.trimmed().toLower();
    runtime.configFile.reset();
    runtime.output.clear();
    runtime.error.clear();
    runtime.state = State::Stopped;
    runtime.reusedControlMaster = false;

    auto fail = [&](const QString &message) {
        runtime.state = State::Failed;
        runtime.error = message;
        runtime.configFile.reset();
        emit tunnelStateChanged(id);
        if (error)
            *error = message;
        return false;
    };

    if (ConfigStore::normalizedSshBackend(profile.backend) != QLatin1String("openssh"))
        return fail(QStringLiteral("SSH 隧道目前只支持 OpenSSH 后端主机"));

    QString forwardFlag;
    QString forwardArgument;
    QString validationError;
    if (!forwardOption(tunnel, &forwardFlag, &forwardArgument, &validationError))
        return fail(validationError);

    const QString ssh = SessionLauncher::findSshProgram();
    if (ssh.isEmpty())
        return fail(QStringLiteral("未找到 ssh 命令，请先安装 OpenSSH 客户端"));

    SshBuildOptions options;
    options.inheritOpenSshConfig = true;
    options.systemConfigPath = QStringLiteral("/etc/ssh/ssh_config");
    const QString userConfig = QDir(QDir::homePath()).filePath(QStringLiteral(".ssh/config"));
    if (QFileInfo::exists(userConfig) && QFileInfo(userConfig).isFile())
        options.userConfigPath = userConfig;
    const QByteArray knownHostsOverride = qgetenv("ZERMINAL_KNOWN_HOSTS");
    if (!knownHostsOverride.isEmpty())
        options.knownHostsPath = QString::fromLocal8Bit(knownHostsOverride);

    const QString controlPath = controlPathLookup_
        ? controlPathLookup_(profile, jumps)
        : QString();
    if (!controlPath.isEmpty()) {
        options.controlPath = controlPath;
        options.reuseControlMaster = true;
        runtime.reusedControlMaster = true;
    }

    const SshBuildResult build =
        SshCommandBuilder::build(profile, jumps, sshSettings, ssh, options);
    if (!build.ok)
        return fail(build.error);
    QStringList args = build.args;
    if (args.isEmpty())
        return fail(QStringLiteral("生成 ssh 命令失败"));
    const QString target = args.takeLast();

    if (build.usesConfigFile) {
        QString configError;
        runtime.configFile = materializeConfig(build.configText, &configError);
        if (!runtime.configFile)
            return fail(configError);
    }

    QStringList command;
    if (runtime.configFile)
        command << QStringLiteral("-F") << runtime.configFile->fileName();
    command << QStringLiteral("-N")
            << QStringLiteral("-o") << QStringLiteral("ExitOnForwardFailure=yes")
            << QStringLiteral("-o") << QStringLiteral("BatchMode=yes");
    command << args;
    command << forwardFlag << forwardArgument << target;

    QProcess *process = new QProcess(this);
    process->setProcessChannelMode(QProcess::MergedChannels);
    process->setStandardInputFile(QProcess::nullDevice());
    runtime.process = process;
    runtime.state = State::Starting;
    const quint64 generation = ++runtime.generation;

    connect(process, &QProcess::readyReadStandardOutput, this, [this, id, process]() {
        auto it = runtimes_.find(id);
        if (it == runtimes_.end() || it->process != process)
            return;
        it->output.append(process->readAllStandardOutput());
        if (it->output.size() > 128 * 1024)
            it->output = it->output.right(128 * 1024);
    });
    connect(process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, id, process](int exitCode, QProcess::ExitStatus status) {
                finishTunnel(id, process, exitCode, status);
            });

    process->start(ssh, command);
    if (!process->waitForStarted(1500)) {
        const QString message =
            QStringLiteral("无法启动隧道进程：%1").arg(process->errorString());
        process->disconnect(this);
        process->deleteLater();
        runtime.process = nullptr;
        return fail(message);
    }
    emit tunnelStateChanged(id);
    QTimer::singleShot(350, this, [this, id, generation]() {
        auto it = runtimes_.find(id);
        if (it == runtimes_.end() || it->generation != generation
            || it->state != State::Starting || !it->process
            || it->process->state() != QProcess::Running) {
            return;
        }
        it->state = State::Running;
        emit tunnelStateChanged(id);
    });
    if (error)
        error->clear();
    return true;
}

void SshTunnelManager::stopTunnel(const QString &tunnelId)
{
    auto it = runtimes_.find(tunnelId);
    if (it == runtimes_.end())
        return;
    Runtime &runtime = *it;
    if (runtime.process) {
        runtime.process->disconnect(this);
        runtime.process->kill();
        runtime.process->waitForFinished(1000);
        runtime.process->deleteLater();
        runtime.process = nullptr;
    }
    runtime.configFile.reset();
    runtime.state = State::Stopped;
    runtime.error.clear();
    emit tunnelStateChanged(tunnelId);
}

void SshTunnelManager::stopAll()
{
    const QStringList ids = runtimes_.keys();
    for (const QString &id : ids)
        stopTunnel(id);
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

void SshTunnelManager::finishTunnel(const QString &tunnelId, QProcess *process, int exitCode,
                                    QProcess::ExitStatus status)
{
    auto it = runtimes_.find(tunnelId);
    if (it == runtimes_.end() || it->process != process)
        return;
    Runtime &runtime = *it;
    runtime.output.append(process->readAllStandardOutput());
    process->disconnect(this);
    process->deleteLater();
    runtime.process = nullptr;
    runtime.configFile.reset();
    runtime.state = State::Failed;
    runtime.error = friendlyError(runtime, exitCode, status);
    emit tunnelStateChanged(tunnelId);
}

QString SshTunnelManager::friendlyError(const Runtime &runtime, int exitCode,
                                        QProcess::ExitStatus status) const
{
    const QString output = QString::fromLocal8Bit(runtime.output).trimmed();
    const QString lower = output.toLower();
    if (lower.contains(QStringLiteral("remote port forwarding failed"))
        || lower.contains(QStringLiteral("administratively prohibited"))) {
        return QStringLiteral("远端端口 %1 可能已被占用或不被允许转发")
            .arg(runtime.tunnel.listenPort);
    }
    if (lower.contains(QStringLiteral("permission denied"))
        && (lower.contains(QStringLiteral("bind")) || lower.contains(QStringLiteral("listen"))
            || lower.contains(QStringLiteral("forwarding")))) {
        return QStringLiteral("端口 %1 无权限监听").arg(runtime.tunnel.listenPort);
    }
    if (lower.contains(QStringLiteral("address already in use"))
        || lower.contains(QStringLiteral("cannot listen to port"))
        || lower.contains(QStringLiteral("could not request local forwarding"))) {
        return QStringLiteral("%1端口 %2 已被占用")
            .arg(runtime.tunnel.type == QLatin1String("remote")
                     ? QStringLiteral("远端") : QStringLiteral("本地"))
            .arg(runtime.tunnel.listenPort);
    }
    if (lower.contains(QStringLiteral("permission denied"))
        || lower.contains(QStringLiteral("authentication failed"))
        || lower.contains(QStringLiteral("no supported authentication methods"))
        || lower.contains(QStringLiteral("host key verification failed"))
        || lower.contains(QStringLiteral("enter passphrase"))) {
        QString message = QStringLiteral("SSH 认证失败，请检查密钥、用户名、known_hosts 或认证方式");
        if (!runtime.reusedControlMaster)
            message += QStringLiteral("；交互认证时可先打开该主机的终端，再启动隧道");
        return message;
    }
    if (lower.contains(QStringLiteral("control socket")) && runtime.reusedControlMaster)
        return QStringLiteral("无法使用终端连接共享，请重新打开该终端后再启动隧道");
    if (!output.isEmpty())
        return limitedText(output);
    if (status == QProcess::NormalExit && exitCode == 0)
        return QStringLiteral("隧道连接已断开");
    return QStringLiteral("隧道进程已退出（退出码 %1）").arg(exitCode);
}

} // namespace zerminal
