#include "core/SessionLauncher.h"
#include <QCoreApplication>
#ifdef Q_OS_WIN
#include "core/Wsl.h"
#endif
#include "core/PrivateFile.h"

#include "core/ConfigStore.h"
#include "core/SshCommandBuilder.h"
#include "core/SshValidation.h"
#include "core/TempConfigFile.h"

#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QUuid>

#ifndef Q_OS_WIN
#include <pwd.h>
#include <unistd.h>
#endif

namespace zetty {

namespace {

#ifndef Q_OS_WIN
QString loginShell()
{
    if (const passwd *pw = ::getpwuid(::getuid())) {
        if (pw->pw_shell && *pw->pw_shell)
            return QString::fromLocal8Bit(pw->pw_shell);
    }
    return QString();
}
#endif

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

QString builtinSshValidationError(const QString &label, const QString &host,
                                  const QString &user, int port,
                                  SshAuthMethod authMethod,
                                  const QString &identityFile)
{
    if (host.trimmed().isEmpty())
        return QCoreApplication::translate("zetty", "%1的主机地址为空").arg(label);
    if (!isValidSshHost(host))
        return QCoreApplication::translate("zetty", "%1的主机地址无效：不能包含空白或 @，且不能以 - 开头").arg(label);
    if (user.trimmed().isEmpty())
        return QCoreApplication::translate("zetty", "%1的用户名为空").arg(label);
    if (!isValidSshUser(user))
        return QCoreApplication::translate("zetty", "%1的用户名无效：不能包含空白或 @，且不能以 - 开头").arg(label);
    if (!isValidSshPort(port))
        return QCoreApplication::translate("zetty", "%1的端口必须在 1-65535 之间").arg(label);
    if (!isValidSshPath(identityFile))
        return QCoreApplication::translate("zetty", "%1的私钥路径无效").arg(label);
    if (authMethod == SshAuthMethod::PublicKey && identityFile.trimmed().isEmpty())
        return QCoreApplication::translate("zetty", "%1使用公钥认证时必须填写私钥文件").arg(label);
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
        text += QCoreApplication::translate("zetty", "  ·  经 %1").arg(names.join(QStringLiteral(" → ")));
    }
    return text;
}

QMap<QString, QString> baseEnvironment(const QString &version)
{
    QMap<QString, QString> env;
    env.insert(QStringLiteral("TERM"), QStringLiteral("xterm-256color"));
    env.insert(QStringLiteral("COLORTERM"), QStringLiteral("truecolor"));
    env.insert(QStringLiteral("TERM_PROGRAM"), QStringLiteral("zetty"));
    env.insert(QStringLiteral("TERM_PROGRAM_VERSION"), version);
    env.insert(QStringLiteral("ZETTY"), QStringLiteral("1"));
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
            *error = QCoreApplication::translate("zetty", "启动目录不存在或不是目录：%1").arg(raw);
        return QString();
    }
    return info.absoluteFilePath();
}

} // namespace

bool SessionLauncher::buildBuiltinPlan(const SshProfile &profile,
                                       const IProfileResolver &resolver,
                                       BuiltinSshPlan *plan, QString *error)
{
    if (error)
        error->clear();
    if (!plan)
        return false;
    *plan = BuiltinSshPlan();
    const SshSettings &sshSettings = resolver.sshSettings();
    plan->connectTimeout = qBound(1, sshSettings.connectTimeout, 120);
    plan->keepAlive = sshSettings.keepAlive;
    plan->knownHostsPath = TempConfigFile::knownHostsPath(
        QDir(ConfigStore::sshDirectory()).filePath(QStringLiteral("known_hosts")));

    plan->target.id = profile.id;
    plan->target.name = profile.name;
    plan->target.host = profile.host;
    plan->target.user = profile.user;
    plan->target.port = profile.port;
    plan->target.identityFile = profile.identityFile;
    plan->target.authMethod = profile.authMethod;
    plan->target.credentialIdentityId = profile.credentialIdentityId;
    plan->proxy = profile.proxy;
    plan->proxy.host = normalizeProxyHost(plan->proxy.host);
    plan->proxy.username = plan->proxy.username.trimmed();
    if (plan->proxy.isEnabled()) {
        if (!isValidProxyHost(plan->proxy.host) || !isValidSshPort(plan->proxy.port)) {
            if (error) {
                *error = QCoreApplication::translate("zetty", "SSH 主机“%1”的代理地址或端口无效")
                             .arg(profile.name);
            }
            return false;
        }
        if (plan->proxy.authEnabled
            && !isValidProxyUsername(plan->proxy.username, plan->proxy.type)) {
            if (error) {
                *error = QCoreApplication::translate("zetty", "SSH 主机“%1”的代理用户名无效")
                             .arg(profile.name);
            }
            return false;
        }
        if (!plan->proxy.authEnabled)
            plan->proxy.username.clear();
    } else {
        plan->proxy = ProxyConfig{};
    }

    QString validation = builtinSshValidationError(
        QCoreApplication::translate("zetty", "SSH 主机“%1”").arg(profile.name), plan->target.host,
        plan->target.user, plan->target.port, plan->target.authMethod,
        plan->target.identityFile);
    if (!validation.isEmpty()) {
        if (error)
            *error = validation;
        return false;
    }

    for (const QString &jumpId : profile.jumpHostIds) {
        const JumpHost *found = resolver.findJumpHost(jumpId);
        if (!found) {
            if (error)
                *error = QCoreApplication::translate("zetty", "SSH 主机“%1”引用的跳板机已不存在").arg(profile.name);
            return false;
        }
        BuiltinSshHop hop;
        hop.id = found->id;
        hop.name = found->name;
        hop.host = found->host;
        hop.user = found->user;
        hop.port = found->port;
        hop.identityFile = found->identityFile;
        hop.authMethod = found->authMethod;
        hop.credentialIdentityId = found->credentialIdentityId;
        validation = builtinSshValidationError(
            QCoreApplication::translate("zetty", "跳板机“%1”").arg(hop.name), hop.host, hop.user,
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

bool SessionLauncher::buildBuiltinPlan(const SshProfile &profile, const AppConfigData &config,
                                       BuiltinSshPlan *plan, QString *error)
{
    ConfigDataProfileResolver resolver(config);
    return buildBuiltinPlan(profile, resolver, plan, error);
}

QString SessionLauncher::resolveShell(const IProfileResolver &resolver, QString *error)
{
    if (error)
        error->clear();

    const QString configured = resolver.terminalSettings().shell.trimmed();
    if (!configured.isEmpty()) {
        const QString path = resolveExecutable(configured);
        if (path.isEmpty()) {
            if (error)
                *error = QCoreApplication::translate("zetty", "配置的 Shell 不存在或不可执行：%1").arg(configured);
            return QString();
        }
        return path;
    }

    const QStringList candidates = {
#ifdef Q_OS_WIN
        QStringLiteral("pwsh.exe"),
        QStringLiteral("powershell.exe"),
        qEnvironmentVariable("ComSpec"),
        QStringLiteral("cmd.exe"),
#else
        QString::fromLocal8Bit(qgetenv("SHELL")),
        loginShell(),
        QStringLiteral("/bin/bash"),
        QStringLiteral("/bin/sh"),
#endif
    };
    for (const QString &candidate : candidates) {
        if (candidate.trimmed().isEmpty())
            continue;
        const QString path = resolveExecutable(candidate);
        if (!path.isEmpty())
            return path;
    }

    if (error)
#ifdef Q_OS_WIN
        *error = QCoreApplication::translate("zetty", "未找到可用的默认 Shell（已尝试 PowerShell、ComSpec 和 cmd.exe）");
#else
        *error = QCoreApplication::translate("zetty", "未找到可用的默认 Shell（已尝试 $SHELL、登录 Shell、/bin/bash、/bin/sh）");
#endif
    return QString();
}

QString SessionLauncher::resolveShell(const AppConfigData &config, QString *error)
{
    ConfigDataProfileResolver resolver(config);
    return resolveShell(resolver, error);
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
    ConfigDataProfileResolver resolver(config);
    return create(request, resolver, version);
}

LaunchResult SessionLauncher::create(const SessionRequest &request,
                                     const IProfileResolver &resolver,
                                     const QString &version,
                                     const QString &proxyAuthFile,
                                     const std::shared_ptr<QFile> &proxyAuthKeepAlive,
                                     const QString &localWorkingDirectory)
{
    LaunchResult result;
    LaunchSpec spec;
    spec.request = request;
    spec.environment = baseEnvironment(version);
    spec.isLocal = request.isLocal;
    const SshSettings &sshSettings = resolver.sshSettings();

    if (request.isLocal) {
        QString error;
        const TerminalSettings &term = resolver.terminalSettings();
        bool useProxy = false;
        ProxyType proxyType = ProxyType::None;
        QString proxyHost;
        int proxyPort = 0;
        if (request.hasProxyOverride) {
            useProxy = request.proxyOverride.isEnabled();
            proxyType = request.proxyOverride.type;
            proxyHost = request.proxyOverride.host;
            proxyPort = request.proxyOverride.port;
        } else if (term.localProxyEnabled) {
            useProxy = term.localProxyType != ProxyType::None;
            proxyType = term.localProxyType;
            proxyHost = term.localProxyHost;
            proxyPort = term.localProxyPort;
        }
        if (useProxy && proxyType != ProxyType::None
            && isValidProxyHost(proxyHost) && isValidSshPort(proxyPort)) {
            const QString host = normalizeProxyHost(proxyHost);
            const QString authority = host.contains(QLatin1Char(':'))
                ? QStringLiteral("[%1]:%2").arg(host, QString::number(proxyPort))
                : QStringLiteral("%1:%2").arg(host, QString::number(proxyPort));
            const QString scheme = proxyType == ProxyType::Socks5
                ? QStringLiteral("socks5h")
                : QStringLiteral("http");
            const QString proxyUrl = QStringLiteral("%1://%2").arg(scheme, authority);
            spec.environment.insert(QStringLiteral("http_proxy"), proxyUrl);
            spec.environment.insert(QStringLiteral("https_proxy"), proxyUrl);
            spec.environment.insert(QStringLiteral("all_proxy"), proxyUrl);
            spec.environment.insert(QStringLiteral("HTTP_PROXY"), proxyUrl);
            spec.environment.insert(QStringLiteral("HTTPS_PROXY"), proxyUrl);
            spec.environment.insert(QStringLiteral("ALL_PROXY"), proxyUrl);
            const QString noProxy = term.localProxyNoProxy.trimmed();
            if (!noProxy.isEmpty()
                && !noProxy.contains(QLatin1Char('\r'))
                && !noProxy.contains(QLatin1Char('\n'))
                && !noProxy.contains(QChar(0))) {
                spec.environment.insert(QStringLiteral("no_proxy"), noProxy);
                spec.environment.insert(QStringLiteral("NO_PROXY"), noProxy);
            }
        }

        if (!request.wslDistribution.isEmpty()) {
#ifdef Q_OS_WIN
            if (!Wsl::prepareLaunch(spec, term.wslWorkingDirectory, &result.error))
                return result;
#else
            result.error = QCoreApplication::translate("zetty", "WSL 会话只能在 Windows 上启动");
            return result;
#endif
        } else {
            const QString shell = resolveShell(resolver, &error);
            if (shell.isEmpty()) {
                result.error = error;
                return result;
            }
            QString workDir;
            if (!localWorkingDirectory.trimmed().isEmpty()) {
                workDir = resolveWorkingDirectory(localWorkingDirectory, &error);
                if (workDir.isEmpty()) {
                    // The original cwd may have disappeared while a proxy dialog
                    // was open; fall back to home instead of failing to reopen.
                    error.clear();
                    workDir = resolveWorkingDirectory(QDir::homePath(), &error);
                }
            } else {
                workDir = resolveWorkingDirectory(
                    resolver.terminalSettings().workingDirectory, &error);
            }
            if (workDir.isEmpty()) {
                result.error = error;
                return result;
            }

            spec.program = shell;
            spec.workingDirectory = workDir;
            spec.displayName = QCoreApplication::translate("zetty", "本地终端");
            spec.detail = QStringLiteral("%1  ·  %2")
                              .arg(shellDisplayName(shell), QDir(workDir).dirName());
        }
        spec.isLocal = true;
        result.spec = spec;
        result.ok = true;
        return result;
    }

    const SshProfile *profile = resolver.findProfile(request.profileId);
    if (!profile) {
        result.error = QCoreApplication::translate("zetty", "找不到对应的 SSH 主机配置（可能已被删除）");
        return result;
    }
    if (!request.remoteDirectory.isEmpty()
        && !isValidSessionRemoteDirectory(request.remoteDirectory)) {
        result.error = QCoreApplication::translate("zetty", "远端启动目录无效");
        return result;
    }

    QVector<JumpHost> jumps;
    QStringList jumpNames;
    for (const QString &jumpId : profile->jumpHostIds) {
        const JumpHost *found = resolver.findJumpHost(jumpId);
        if (!found) {
            result.error = QCoreApplication::translate("zetty", "SSH 主机“%1”引用的跳板机已不存在").arg(profile->name);
            return result;
        }
        jumps.append(*found);
        jumpNames.append(found->name);
    }

    SshProfile effectiveProfile = *profile;
    if (request.hasProxyOverride)
        effectiveProfile.proxy = request.proxyOverride;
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
            spec.initialInput = remoteCdCommand(request.remoteDirectory);
        }
    }
    spec.hasSshSnapshot = true;
    spec.sshProfile = effectiveProfile;
    spec.sshJumpHosts = jumps;
    spec.sshSettings = sshSettings;

    if (effectiveProfile.backend == SshBackend::Builtin) {
        BuiltinSshPlan plan;
        QString planError;
        if (!buildBuiltinPlan(effectiveProfile, resolver, &plan, &planError)) {
            result.error = planError;
            return result;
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
        result.error = QCoreApplication::translate("zetty", "未找到 ssh 命令，请先安装 OpenSSH 客户端");
        return result;
    }

    SshBuildOptions options;
    options.inheritOpenSshConfig = true;
    options.controlPath = SshCommandBuilder::sharedControlPath(
        effectiveProfile, jumps, QUuid::createUuid().toString(QUuid::WithoutBraces));
    const QString userConfig = QDir(ConfigStore::sshDirectory()).filePath(QStringLiteral("config"));
    if (QFileInfo::exists(userConfig) && QFileInfo(userConfig).isFile())
        options.userConfigPath = userConfig;
    options.proxyAuthFile = proxyAuthFile;

    SshBuildResult build =
        SshCommandBuilder::build(effectiveProfile, jumps, sshSettings, ssh, options);
    if (!build.ok) {
        result.error = build.error;
        return result;
    }
    if (proxyAuthKeepAlive)
        spec.keepAliveFiles.push_back(proxyAuthKeepAlive);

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
        std::shared_ptr<QFile> configFile = TempConfigFile::materialize(
            QStringLiteral("zetty-ssh-XXXXXX"), QStringLiteral("SSH"),
            build.configText, &error);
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

} // namespace zetty
