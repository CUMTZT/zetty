#include "core/SessionLauncher.h"

#include "core/ConfigStore.h"
#include "core/SshCommandBuilder.h"

#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QUuid>

#include <pwd.h>
#include <unistd.h>

namespace zerminal {

namespace {

QString loginShell()
{
    if (const passwd *pw = ::getpwuid(::getuid())) {
        if (pw->pw_shell && *pw->pw_shell)
            return QString::fromLocal8Bit(pw->pw_shell);
    }
    return QString();
}

QString resolveExecutable(const QString &program)
{
    if (program.isEmpty())
        return QString();
    const QString expanded = ConfigStore::expandHome(program.trimmed());
    if (expanded.contains(QLatin1Char('/'))) {
        const QFileInfo info(expanded);
        if (info.exists() && info.isFile() && info.isExecutable())
            return info.absoluteFilePath();
        return QString();
    }
    return QStandardPaths::findExecutable(expanded);
}

bool tokenHasSpaceOrControl(const QString &value)
{
    for (const QChar ch : value) {
        if (ch.isSpace() || ch.unicode() < 0x20 || ch.unicode() == 0x7f)
            return true;
    }
    return false;
}

QString shellSingleQuoted(const QString &value)
{
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QStringLiteral("'") + escaped + QStringLiteral("'");
}

QString builtinSshValidationError(const QString &label, const QString &host,
                                  const QString &user, int port,
                                  const QString &authMethod,
                                  const QString &identityFile)
{
    if (host.trimmed().isEmpty())
        return QStringLiteral("%1的主机地址为空").arg(label);
    if (host.startsWith(QLatin1Char('-')) || host.contains(QLatin1Char('@'))
        || tokenHasSpaceOrControl(host)) {
        return QStringLiteral("%1的主机地址无效：不能包含空白或 @，且不能以 - 开头").arg(label);
    }
    if (user.trimmed().isEmpty())
        return QStringLiteral("%1的用户名为空").arg(label);
    if (user.startsWith(QLatin1Char('-')) || user.contains(QLatin1Char('@'))
        || tokenHasSpaceOrControl(user)) {
        return QStringLiteral("%1的用户名无效：不能包含空白或 @，且不能以 - 开头").arg(label);
    }
    if (port < 1 || port > 65535)
        return QStringLiteral("%1的端口必须在 1-65535 之间").arg(label);
    if (identityFile.contains(QLatin1Char('\n')) || identityFile.contains(QLatin1Char('\r')))
        return QStringLiteral("%1的私钥路径无效").arg(label);
    if (authMethod == QLatin1String("publickey") && identityFile.trimmed().isEmpty())
        return QStringLiteral("%1使用公钥认证时必须填写私钥文件").arg(label);
    return QString();
}

QString builtinSshDetail(const BuiltinSshHop &target, const QVector<BuiltinSshHop> &jumps)
{
    QString text = target.user.isEmpty()
        ? target.host + QLatin1Char(':') + QString::number(target.port)
        : target.user + QLatin1Char('@') + target.host + QLatin1Char(':')
            + QString::number(target.port);
    if (!jumps.isEmpty()) {
        QStringList names;
        for (const BuiltinSshHop &jump : jumps)
            names.append(jump.name);
        text += QStringLiteral("  ·  经 %1").arg(names.join(QStringLiteral(" → ")));
    }
    return text;
}

QMap<QString, QString> baseEnvironment(const QString &version)
{
    QMap<QString, QString> env;
    env.insert(QStringLiteral("TERM"), QStringLiteral("xterm-256color"));
    env.insert(QStringLiteral("COLORTERM"), QStringLiteral("truecolor"));
    env.insert(QStringLiteral("TERM_PROGRAM"), QStringLiteral("zerminal"));
    env.insert(QStringLiteral("TERM_PROGRAM_VERSION"), version);
    env.insert(QStringLiteral("ZERMINAL"), QStringLiteral("1"));
    return env;
}

QString resolveWorkingDirectory(const QString &raw, QString *error)
{
    const QString home = QDir::homePath();
    QString path = raw.trimmed();
    if (path.isEmpty())
        return home;
    path = ConfigStore::expandHome(path);
    if (QDir::isRelativePath(path))
        path = QDir(home).filePath(path);
    const QFileInfo info(path);
    if (!info.exists() || !info.isDir()) {
        if (error)
            *error = QStringLiteral("启动目录不存在或不是目录：%1").arg(raw);
        return QString();
    }
    return info.absoluteFilePath();
}

std::shared_ptr<QFile> writeSshConfig(const QString &text, QString *error)
{
    auto file = std::make_shared<QTemporaryFile>(
        QDir(QDir::tempPath()).filePath(QStringLiteral("zerminal-ssh-XXXXXX")));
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

bool SessionLauncher::buildBuiltinPlan(const SshProfile &profile, const AppConfigData &config,
                                       BuiltinSshPlan *plan, QString *error)
{
    if (error)
        error->clear();
    if (!plan)
        return false;
    *plan = BuiltinSshPlan();
    plan->connectTimeout = qMax(1, config.ssh.connectTimeout);
    plan->keepAlive = config.ssh.keepAlive;
    const QByteArray knownHostsOverride = qgetenv("ZERMINAL_KNOWN_HOSTS");
    if (!knownHostsOverride.isEmpty())
        plan->knownHostsPath = QString::fromLocal8Bit(knownHostsOverride);
    else
        plan->knownHostsPath = QDir(QDir::homePath()).filePath(QStringLiteral(".ssh/known_hosts"));

    plan->target.id = profile.id;
    plan->target.name = profile.name;
    plan->target.host = profile.host;
    plan->target.user = profile.user;
    plan->target.port = profile.port;
    plan->target.identityFile = profile.identityFile;
    plan->target.authMethod = ConfigStore::normalizedAuthMethod(profile.authMethod);

    QString validation = builtinSshValidationError(
        QStringLiteral("SSH 主机“%1”").arg(profile.name), plan->target.host,
        plan->target.user, plan->target.port, plan->target.authMethod,
        plan->target.identityFile);
    if (!validation.isEmpty()) {
        if (error)
            *error = validation;
        return false;
    }

    for (const QString &jumpId : profile.jumpHostIds) {
        const JumpHost *found = nullptr;
        for (const JumpHost &jump : config.jumpHosts) {
            if (jump.id == jumpId) {
                found = &jump;
                break;
            }
        }
        if (!found) {
            if (error)
                *error = QStringLiteral("SSH 主机“%1”引用的跳板机已不存在").arg(profile.name);
            return false;
        }
        BuiltinSshHop hop;
        hop.id = found->id;
        hop.name = found->name;
        hop.host = found->host;
        hop.user = found->user;
        hop.port = found->port;
        hop.identityFile = found->identityFile;
        hop.authMethod = ConfigStore::normalizedAuthMethod(found->authMethod);
        validation = builtinSshValidationError(
            QStringLiteral("跳板机“%1”").arg(hop.name), hop.host, hop.user,
            hop.port, hop.authMethod, hop.identityFile);
        if (!validation.isEmpty()) {
            if (error)
                *error = validation;
            return false;
        }
        plan->jumps.append(hop);
    }
    return true;
}

QString SessionLauncher::resolveShell(const AppConfigData &config, QString *error)
{
    if (error)
        error->clear();

    const QString configured = config.terminal.shell.trimmed();
    if (!configured.isEmpty()) {
        const QString path = resolveExecutable(configured);
        if (path.isEmpty()) {
            if (error)
                *error = QStringLiteral("配置的 Shell 不存在或不可执行：%1").arg(configured);
            return QString();
        }
        return path;
    }

    const QStringList candidates = {
        QString::fromLocal8Bit(qgetenv("SHELL")),
        loginShell(),
        QStringLiteral("/bin/bash"),
        QStringLiteral("/bin/sh"),
    };
    for (const QString &candidate : candidates) {
        if (candidate.trimmed().isEmpty())
            continue;
        const QString path = resolveExecutable(candidate);
        if (!path.isEmpty())
            return path;
    }

    if (error)
        *error = QStringLiteral("未找到可用的默认 Shell（已尝试 $SHELL、登录 Shell、/bin/bash、/bin/sh）");
    return QString();
}

QString SessionLauncher::shellDisplayName(const QString &shellPath)
{
    return QFileInfo(shellPath).fileName();
}

QString SessionLauncher::findSshProgram()
{
    return QStandardPaths::findExecutable(QStringLiteral("ssh"));
}

LaunchResult SessionLauncher::create(const SessionRequest &request,
                                     const AppConfigData &config,
                                     const QString &version)
{
    LaunchResult result;
    LaunchSpec spec;
    spec.request = request;
    spec.environment = baseEnvironment(version);
    spec.isLocal = request.isLocal;

    if (request.isLocal) {
        QString error;
        const QString shell = resolveShell(config, &error);
        if (shell.isEmpty()) {
            result.error = error;
            return result;
        }
        const QString workDir = resolveWorkingDirectory(config.terminal.workingDirectory, &error);
        if (workDir.isEmpty()) {
            result.error = error;
            return result;
        }

        spec.program = shell;
        spec.workingDirectory = workDir;
        spec.displayName = QStringLiteral("本地终端");
        spec.detail = QStringLiteral("%1  ·  %2")
                          .arg(shellDisplayName(shell), QDir(workDir).dirName());
        spec.isLocal = true;
        result.spec = spec;
        result.ok = true;
        return result;
    }

    const SshProfile *profile = nullptr;
    for (const SshProfile &p : config.profiles) {
        if (p.id == request.profileId) {
            profile = &p;
            break;
        }
    }
    if (!profile) {
        result.error = QStringLiteral("找不到对应的 SSH 主机配置（可能已被删除）");
        return result;
    }
    if (!request.remoteDirectory.isEmpty()
        && !isValidSessionRemoteDirectory(request.remoteDirectory)) {
        result.error = QStringLiteral("远端启动目录无效");
        return result;
    }

    QVector<JumpHost> jumps;
    QStringList jumpNames;
    for (const QString &jumpId : profile->jumpHostIds) {
        const JumpHost *found = nullptr;
        for (const JumpHost &j : config.jumpHosts) {
            if (j.id == jumpId) {
                found = &j;
                break;
            }
        }
        if (!found) {
            result.error = QStringLiteral("SSH 主机“%1”引用的跳板机已不存在").arg(profile->name);
            return result;
        }
        jumps.append(*found);
        jumpNames.append(found->name);
    }

    SshProfile effectiveProfile = *profile;
    if (!request.remoteDirectory.isEmpty()) {
        effectiveProfile.remoteCommand.clear();
        QString normalizedDirectory = request.remoteDirectory.trimmed();
        while (normalizedDirectory.size() > 1
               && normalizedDirectory.endsWith(QLatin1Char('/'))) {
            normalizedDirectory.chop(1);
        }
        const bool isDefaultHome =
            (effectiveProfile.user == QLatin1String("root")
             && normalizedDirectory == QLatin1String("/root"))
            || (!effectiveProfile.user.isEmpty()
                && normalizedDirectory
                    == QStringLiteral("/home/") + effectiveProfile.user);
        // The interactive login shell already starts in the account's home
        // directory.  Do not inject a visible `cd` command in that case;
        // restored tabs opened from the SFTP home directory should look like
        // a normal SSH session.
        if (!isDefaultHome) {
            spec.initialInput = QStringLiteral("cd %1\n")
                                    .arg(shellSingleQuoted(request.remoteDirectory));
        }
    }
    spec.hasSshSnapshot = true;
    spec.sshProfile = effectiveProfile;
    spec.sshJumpHosts = jumps;
    spec.sshSettings = config.ssh;

    if (ConfigStore::normalizedSshBackend(effectiveProfile.backend) == QLatin1String("builtin")) {
        BuiltinSshPlan plan;
        plan.connectTimeout = qMax(1, config.ssh.connectTimeout);
        plan.keepAlive = config.ssh.keepAlive;
        const QByteArray knownHostsOverride = qgetenv("ZERMINAL_KNOWN_HOSTS");
        if (!knownHostsOverride.isEmpty()) {
            plan.knownHostsPath = QString::fromLocal8Bit(knownHostsOverride);
        } else {
            plan.knownHostsPath = QDir(QDir::homePath()).filePath(QStringLiteral(".ssh/known_hosts"));
        }
        plan.target.id = effectiveProfile.id;
        plan.target.name = effectiveProfile.name;
        plan.target.host = effectiveProfile.host;
        plan.target.user = effectiveProfile.user;
        plan.target.port = effectiveProfile.port;
        plan.target.identityFile = effectiveProfile.identityFile;
        plan.target.authMethod = ConfigStore::normalizedAuthMethod(effectiveProfile.authMethod);

        QString validation = builtinSshValidationError(
            QStringLiteral("SSH 主机“%1”").arg(effectiveProfile.name), plan.target.host,
            plan.target.user, plan.target.port, plan.target.authMethod,
            plan.target.identityFile);
        if (!validation.isEmpty()) {
            result.error = validation;
            return result;
        }
        for (const JumpHost &jump : jumps) {
            BuiltinSshHop hop;
            hop.id = jump.id;
            hop.name = jump.name;
            hop.host = jump.host;
            hop.user = jump.user;
            hop.port = jump.port;
            hop.identityFile = jump.identityFile;
            hop.authMethod = ConfigStore::normalizedAuthMethod(jump.authMethod);
            validation = builtinSshValidationError(
                QStringLiteral("跳板机“%1”").arg(hop.name), hop.host, hop.user,
                hop.port, hop.authMethod, hop.identityFile);
            if (!validation.isEmpty()) {
                result.error = validation;
                return result;
            }
            plan.jumps.append(hop);
        }

        spec.backend = LaunchBackend::BuiltinSsh;
        spec.builtinSsh = plan;
        spec.displayName = effectiveProfile.name;
        spec.detail = builtinSshDetail(plan.target, plan.jumps);
        spec.isLocal = false;
        spec.jumpHostNames = jumpNames;
        result.spec = spec;
        result.ok = true;
        return result;
    }

    const QString ssh = findSshProgram();
    if (ssh.isEmpty()) {
        result.error = QStringLiteral("未找到 ssh 命令，请先安装 OpenSSH 客户端");
        return result;
    }

    SshBuildOptions options;
    options.inheritOpenSshConfig = true;
    options.controlPath = SshCommandBuilder::sharedControlPath(
        effectiveProfile, jumps, QUuid::createUuid().toString(QUuid::WithoutBraces));
    options.systemConfigPath = QStringLiteral("/etc/ssh/ssh_config");
    const QString userConfig = QDir(QDir::homePath()).filePath(QStringLiteral(".ssh/config"));
    if (QFileInfo::exists(userConfig) && QFileInfo(userConfig).isFile())
        options.userConfigPath = userConfig;

    SshBuildResult build =
        SshCommandBuilder::build(effectiveProfile, jumps, config.ssh, ssh, options);
    if (!build.ok) {
        result.error = build.error;
        return result;
    }

    spec.program = ssh;
    spec.args = build.args;
    spec.workingDirectory = QDir::homePath();
    spec.displayName = effectiveProfile.name;
    spec.detail = build.target;
    spec.isLocal = false;
    spec.jumpHostNames = jumpNames;
    spec.sshControlPath = options.controlPath;

    if (build.usesConfigFile) {
        QString error;
        std::shared_ptr<QFile> configFile = writeSshConfig(build.configText, &error);
        if (!configFile) {
            result.error = error;
            return result;
        }
        const QString path = configFile->fileName();
        spec.args.prepend(path);
        spec.args.prepend(QStringLiteral("-F"));
        spec.keepAliveFiles.push_back(std::move(configFile));
    }

    result.spec = spec;
    result.ok = true;
    return result;
}

} // namespace zerminal
