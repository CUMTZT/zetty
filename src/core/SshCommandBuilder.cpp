#include "core/SshCommandBuilder.h"

#include "core/ConfigStore.h"
#include "core/SshValidation.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QUuid>

#ifndef Q_OS_WIN
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace zetty {

namespace {

QString quoteConfigValue(const QString &value)
{
    QString escaped;
    escaped.reserve(value.size() + 2);
    for (const QChar ch : value) {
        if (ch == QLatin1Char('\\') || ch == QLatin1Char('"'))
            escaped.append(QLatin1Char('\\'));
        escaped.append(ch);
    }
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QString unquoteConfigValue(QString value)
{
    value = value.trimmed();
    if (value.size() >= 2 && value.startsWith(QLatin1Char('"'))
        && value.endsWith(QLatin1Char('"'))) {
        QString unquoted;
        unquoted.reserve(value.size() - 2);
        for (int i = 1; i < value.size() - 1; ++i) {
            const QChar ch = value.at(i);
            if (ch == QLatin1Char('\\') && i + 1 < value.size() - 1) {
                unquoted.append(value.at(++i));
            } else {
                unquoted.append(ch);
            }
        }
        return unquoted;
    }
    return value;
}

bool includeFileExists(const QString &path)
{
    if (path.isEmpty() || !isValidSshPath(path) || !QFileInfo::exists(path)
        || !QFileInfo(path).isFile()) {
        return false;
    }
#ifdef Q_OS_WIN
    // OpenSSH for Windows checks ACLs when it loads the included file.
    return QFileInfo(path).isReadable();
#else
    struct stat info;
    if (::stat(QFile::encodeName(path).constData(), &info) != 0)
        return false;
    // Do not include a config that OpenSSH would itself reject for ownership
    // or group/world-writable permissions; that would make every generated
    // jump-chain config fail to parse.
    if (info.st_uid != 0 && info.st_uid != ::geteuid())
        return false;
    return (info.st_mode & (S_IWGRP | S_IWOTH)) == 0;
#endif
}

void appendConfigOption(QString *config, const QString &key, const QString &value)
{
    config->append(QStringLiteral("    %1 %2\n").arg(key, value));
}

void appendInvocationFlags(QStringList *args, const SshBuildOptions &options)
{
    if (options.noSession && !options.sftp)
        args->append(QStringLiteral("-N"));
    if (options.batchMode)
        args->append(QStringList{QStringLiteral("-o"), QStringLiteral("BatchMode=yes")});
}

QString proxyArgument(const QString &value)
{
#ifdef Q_OS_WIN
    // Windows OpenSSH starts ProxyCommand with CreateProcess. Quote each
    // argument using the Windows argv convention, including trailing slashes.
    QString out(QLatin1Char('"'));
    int backslashes = 0;
    for (const QChar ch : value) {
        if (ch == QLatin1Char('\\')) {
            ++backslashes;
            continue;
        }
        const int count = ch == QLatin1Char('"') ? 2 * backslashes + 1 : backslashes;
        out.append(QString(count, QLatin1Char('\\')));
        backslashes = 0;
        out.append(ch);
    }
    out.append(QString(2 * backslashes, QLatin1Char('\\')));
    out.append(QLatin1Char('"'));
    return out;
#else
    QString out;
    out.reserve(value.size() + 2);
    out.append(QLatin1Char('\''));
    for (const QChar ch : value) {
        if (ch == QLatin1Char('\''))
            out.append(QStringLiteral("'\\''"));
        else
            out.append(ch);
    }
    out.append(QLatin1Char('\''));
    return out;
#endif
}

QString buildProxyCommand(const ProxyConfig &proxy,
                          const SshSettings &sshSettings,
                          const SshBuildOptions &options,
                          QString *error)
{
    if (!proxy.isEnabled())
        return QString();
    const QString host = normalizeProxyHost(proxy.host);
    if (!isValidProxyHost(host) || !isValidSshPort(proxy.port)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "代理地址或端口配置无效");
        return QString();
    }
    if (proxy.authEnabled && !isValidProxyUsername(proxy.username, proxy.type)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "代理用户名配置无效");
        return QString();
    }
    if (!isValidSshPath(options.proxyAuthFile)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "代理凭据文件路径无效");
        return QString();
    }

    QString bridgeProgram = options.proxyBridgeProgram.trimmed();
    if (bridgeProgram.isEmpty())
        bridgeProgram = QCoreApplication::applicationFilePath().trimmed();
    if (bridgeProgram.isEmpty() || !isValidSshPath(bridgeProgram)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法定位代理桥接程序路径");
        return QString();
    }

    QStringList parts;
    parts << proxyArgument(bridgeProgram)
          << QStringLiteral("--proxy-bridge")
          << QStringLiteral("--type") << proxyTypeToString(proxy.type)
          << QStringLiteral("--proxy-host") << proxyArgument(host)
          << QStringLiteral("--proxy-port") << QString::number(proxy.port)
          << QStringLiteral("--target-host") << QStringLiteral("%h")
          << QStringLiteral("--target-port") << QStringLiteral("%p")
          << QStringLiteral("--timeout")
          << QString::number(qBound(1, sshSettings.connectTimeout, 120));
    if (proxy.authEnabled) {
        parts << QStringLiteral("--proxy-user") << proxyArgument(proxy.username);
        if (!options.proxyAuthFile.trimmed().isEmpty())
            parts << QStringLiteral("--auth-file")
                  << proxyArgument(options.proxyAuthFile.trimmed());
    }
    return parts.join(QLatin1Char(' '));
}

QString buildJumpConfigText(const QVector<JumpHost> &jumpHosts,
                            const SshSettings &sshSettings,
                            const SshBuildOptions &options,
                            const QString &proxyCommand,
                            QStringList *aliases)
{
    QStringList aliasList;
    QString config = QStringLiteral(
        "# Generated by zetty. This file is ephemeral and contains no passwords.\n"
        "# Each jump host is a dedicated Host block so it can use its own key.\n");

    for (int i = 0; i < jumpHosts.size(); ++i) {
        const JumpHost &jump = jumpHosts.at(i);
        const QString alias = QStringLiteral("zetty-jump-%1").arg(i + 1);
        aliasList.append(alias);
        config.append(QLatin1Char('\n'));
        config.append(QStringLiteral("Host %1\n").arg(alias));
        appendConfigOption(&config, QStringLiteral("HostName"), quoteConfigValue(jump.host));
        appendConfigOption(&config, QStringLiteral("Port"), QString::number(jump.port));
        if (!jump.user.isEmpty())
            appendConfigOption(&config, QStringLiteral("User"), quoteConfigValue(jump.user));
        if (!jump.identityFile.isEmpty()) {
            appendConfigOption(&config, QStringLiteral("IdentityFile"),
                               quoteConfigValue(ConfigStore::expandHome(jump.identityFile)));
            appendConfigOption(&config, QStringLiteral("IdentitiesOnly"), QStringLiteral("yes"));
        }
        // The hop itself must be reached directly, except hop 0 which carries
        // the profile's native proxy command when configured.
        appendConfigOption(&config, QStringLiteral("ProxyJump"), QStringLiteral("none"));
        if (i == 0 && !proxyCommand.isEmpty())
            appendConfigOption(&config, QStringLiteral("ProxyCommand"), proxyCommand);
        else
            appendConfigOption(&config, QStringLiteral("ProxyCommand"), QStringLiteral("none"));
        if (sshSettings.connectTimeout > 0)
            appendConfigOption(&config, QStringLiteral("ConnectTimeout"),
                               QString::number(sshSettings.connectTimeout));
        if (sshSettings.keepAlive) {
            appendConfigOption(&config, QStringLiteral("ServerAliveInterval"), QStringLiteral("30"));
            appendConfigOption(&config, QStringLiteral("ServerAliveCountMax"), QStringLiteral("3"));
        }
        if (options.batchMode)
            appendConfigOption(&config, QStringLiteral("BatchMode"), QStringLiteral("yes"));
        if (!options.knownHostsPath.isEmpty()) {
            appendConfigOption(&config, QStringLiteral("UserKnownHostsFile"),
                               quoteConfigValue(QDir::fromNativeSeparators(options.knownHostsPath)));
        }
    }

    if (options.inheritOpenSshConfig) {
        QStringList includes;
        if (includeFileExists(options.systemConfigPath))
            includes.append(options.systemConfigPath);
        if (includeFileExists(options.userConfigPath))
            includes.append(options.userConfigPath);
        if (!includes.isEmpty()) {
            config.append(QLatin1String(
                "\n# Keep OpenSSH defaults (known_hosts policy, agent, Host aliases, ...).\n"
                "# Options set in the jump blocks above take precedence.\n"));
            for (const QString &path : includes)
                config.append(QStringLiteral("Include %1\n")
                                  .arg(quoteConfigValue(QDir::fromNativeSeparators(path))));
        }
    }

    if (aliases)
        *aliases = aliasList;
    return config;
}

} // namespace

QStringList SshCommandBuilder::splitArguments(const QString &text, bool *ok, QString *error)
{
    if (ok)
        *ok = true;
    if (error)
        error->clear();

    QStringList result;
    QString current;
    bool tokenStarted = false;
    enum class Quote { None, Single, Double };
    Quote quote = Quote::None;
    bool escaped = false;

    auto fail = [&](const QString &message) {
        if (ok)
            *ok = false;
        if (error)
            *error = message;
        return QStringList();
    };

    for (const QChar ch : text) {
        if (escaped) {
#ifdef Q_OS_WIN
            // Preserve native drive paths in quick connect, -i and Include.
            // Quoted spaces and escaped quotes still follow the CLI syntax.
            if (!ch.isSpace() && ch != QLatin1Char('"') && ch != QLatin1Char('\'')
                && ch != QLatin1Char('\\'))
                current.append(QLatin1Char('\\'));
#endif
            current.append(ch);
            tokenStarted = true;
            escaped = false;
            continue;
        }
        if (quote == Quote::Single) {
            if (ch == QLatin1Char('\''))
                quote = Quote::None;
            else
                current.append(ch);
            tokenStarted = true;
            continue;
        }
        if (quote == Quote::Double) {
            if (ch == QLatin1Char('"')) {
                quote = Quote::None;
            } else if (ch == QLatin1Char('\\')) {
                escaped = true;
            } else {
                current.append(ch);
            }
            tokenStarted = true;
            continue;
        }

        if (ch == QLatin1Char('\\')) {
            escaped = true;
            tokenStarted = true;
        } else if (ch == QLatin1Char('\'')) {
            quote = Quote::Single;
            tokenStarted = true;
        } else if (ch == QLatin1Char('"')) {
            quote = Quote::Double;
            tokenStarted = true;
        } else if (ch.isSpace()) {
            if (tokenStarted) {
                result.append(current);
                current.clear();
                tokenStarted = false;
            }
        } else {
            current.append(ch);
            tokenStarted = true;
        }
    }

    if (escaped)
        return fail(QCoreApplication::translate("zetty", "附加 SSH 参数末尾存在未完成的转义符"));
    if (quote != Quote::None)
        return fail(QCoreApplication::translate("zetty", "附加 SSH 参数中的引号没有闭合"));
    if (tokenStarted)
        result.append(current);

    for (const QString &arg : result) {
        if (arg.contains(QLatin1Char('\n')) || arg.contains(QLatin1Char('\r'))
            || arg.contains(QChar(0))) {
            return fail(QCoreApplication::translate("zetty", "附加 SSH 参数不能包含换行符或空字符"));
        }
    }
    return result;
}

bool SshCommandBuilder::extraArgsConflictWithProxy(const QStringList &extraArgs)
{
    const QString optionsWithValue = QStringLiteral("BbcDEeFIiJLlmOoPpQRSWw");
    const auto conflictsWithOption = [](const QString &optionValue) {
        const QString trimmed = optionValue.trimmed();
        int split = trimmed.indexOf(QLatin1Char('='));
        if (split < 0) {
            for (int pos = 0; pos < trimmed.size(); ++pos) {
                if (trimmed.at(pos).isSpace()) {
                    split = pos;
                    break;
                }
            }
        }
        const QString key = (split < 0 ? trimmed : trimmed.left(split)).trimmed();
        return key.compare(QStringLiteral("ProxyCommand"), Qt::CaseInsensitive) == 0
            || key.compare(QStringLiteral("ProxyJump"), Qt::CaseInsensitive) == 0;
    };

    for (int i = 0; i < extraArgs.size(); ++i) {
        const QString &token = extraArgs.at(i);
        if (token == QLatin1String("--"))
            break;
        if (token.size() < 2 || token.at(0) != QLatin1Char('-')
            || token.startsWith(QStringLiteral("--"))) {
            continue;
        }
        for (int pos = 1; pos < token.size(); ++pos) {
            const QChar option = token.at(pos);
            if (option == QLatin1Char('J'))
                return true;
            if (!optionsWithValue.contains(option))
                continue;
            const bool attachedValue = pos + 1 < token.size();
            if (option == QLatin1Char('o')) {
                const QString optionValue = attachedValue
                    ? token.mid(pos + 1)
                    : (i + 1 < extraArgs.size() ? extraArgs.at(++i) : QString());
                if (conflictsWithOption(optionValue))
                    return true;
            } else if (!attachedValue && i + 1 < extraArgs.size()) {
                ++i;
            }
            break;
        }
    }
    return false;
}

SshBuildResult SshCommandBuilder::build(const SshProfile &profile,
                                        const QVector<JumpHost> &jumpHosts,
                                        const SshSettings &sshSettings,
                                        const QString &sshProgram,
                                        const SshBuildOptions &options)
{
    SshBuildResult result;
    result.program = sshProgram;

    const auto fail = [&result](const QString &message) {
        result.ok = false;
        result.error = message;
        return result;
    };

    if (profile.host.trimmed().isEmpty())
        return fail(QCoreApplication::translate("zetty", "SSH 主机地址不能为空"));
    if (!isValidSshHost(profile.host))
        return fail(QCoreApplication::translate("zetty", "SSH 主机地址无效：不能包含空白或 @，且不能以 - 开头"));
    if (!isValidSshUser(profile.user))
        return fail(QCoreApplication::translate("zetty", "SSH 用户名无效：不能包含空白或 @，且不能以 - 开头"));
    if (!isValidSshPort(profile.port))
        return fail(QCoreApplication::translate("zetty", "SSH 端口必须在 1-65535 之间"));
    if (!isValidSshPath(profile.identityFile))
        return fail(QCoreApplication::translate("zetty", "SSH 私钥路径无效"));
    if (!isValidSshPath(options.controlPath) || !isValidSshPath(options.knownHostsPath))
        return fail(QCoreApplication::translate("zetty", "SSH 连接共享或主机密钥文件路径无效"));
    if (sshTextHasControlOrSpace(options.controlPersist.trimmed()))
        return fail(QCoreApplication::translate("zetty", "SSH ControlPersist 参数无效"));
    if (options.sftp && options.noSession)
        return fail(QCoreApplication::translate("zetty", "SFTP 不支持 -N 参数"));
    if (profile.remoteCommand.contains(QLatin1Char('\n'))
        || profile.remoteCommand.contains(QLatin1Char('\r'))
        || profile.remoteCommand.contains(QChar(0))) {
        return fail(QCoreApplication::translate("zetty", "SSH 远端命令不能包含换行符或空字符"));
    }
    if (profile.jumpHostIds.size() != jumpHosts.size())
        return fail(QCoreApplication::translate("zetty", "跳板机配置不完整，无法生成连接链"));

    bool extraOk = true;
    QString extraError;
    const QStringList extraArgs = splitArguments(profile.extraArgs, &extraOk, &extraError);
    if (!extraOk)
        return fail(extraError);
    int extraSeparator = -1;
    const QString optionsWithValue = options.sftp
        ? QStringLiteral("BbcDFiJloPRSsX")
        : QStringLiteral("BbcDEeFIiJLlmOoPpQRSWw");
    for (int i = 0; i < extraArgs.size(); ++i) {
        const QString &token = extraArgs.at(i);
        if (token == QLatin1String("--")) {
            extraSeparator = i;
            break;
        }
        if (!token.startsWith(QLatin1Char('-')) || token.size() == 1)
            continue;
        const QString cluster = token.mid(1);
        bool consumesNext = false;
        for (int pos = 0; pos < cluster.size(); ++pos) {
            const QChar option = cluster.at(pos);
            if (optionsWithValue.contains(option)) {
                consumesNext = pos == cluster.size() - 1;
                break;
            }
        }
        if (consumesNext && i + 1 < extraArgs.size())
            ++i;
    }
    if (extraSeparator >= 0 && extraSeparator != extraArgs.size() - 1) {
        return fail(QCoreApplication::translate("zetty", "SSH 额外参数不能在 -- 之后继续携带参数"));
    }
    const bool extraEndsOptions = extraSeparator >= 0
        && extraSeparator == extraArgs.size() - 1;

    QString proxyCommand;
    if (profile.proxy.isEnabled()) {
        if (extraArgsConflictWithProxy(extraArgs)) {
            return fail(QCoreApplication::translate("zetty",
                "已启用原生代理，请移除附加 SSH 参数中的 ProxyCommand / ProxyJump / -J"));
        }
        QString proxyError;
        proxyCommand = buildProxyCommand(profile.proxy, sshSettings, options, &proxyError);
        if (proxyCommand.isEmpty())
            return fail(proxyError);
    }

    for (const JumpHost &jump : jumpHosts) {
        if (jump.host.trimmed().isEmpty())
            return fail(QCoreApplication::translate("zetty", "跳板机“%1”的主机地址为空").arg(jump.name));
        if (!isValidSshHost(jump.host))
            return fail(QCoreApplication::translate("zetty", "跳板机“%1”的主机地址无效").arg(jump.name));
        if (!isValidSshUser(jump.user))
            return fail(QCoreApplication::translate("zetty", "跳板机“%1”的用户名无效").arg(jump.name));
        if (!isValidSshPort(jump.port))
            return fail(QCoreApplication::translate("zetty", "跳板机“%1”的端口必须在 1-65535 之间").arg(jump.name));
        if (!isValidSshPath(jump.identityFile))
            return fail(QCoreApplication::translate("zetty", "跳板机“%1”的私钥路径无效").arg(jump.name));
    }

    const bool hasJumps = !jumpHosts.isEmpty();
    const bool hasRemoteCommand = !options.sftp && !profile.remoteCommand.isEmpty();
    result.hasJumpHosts = hasJumps;
    const QString target = profile.user.isEmpty()
        ? profile.host
        : profile.user + QLatin1Char('@') + profile.host;
    result.target = target + QLatin1Char(':') + QString::number(profile.port);

    // Options that apply to the final ssh invocation.
    auto appendCommonOptions = [&](QStringList *args) {
        appendInvocationFlags(args, options);
        if (profile.port != 22)
            args->append(QStringList{options.sftp ? QStringLiteral("-P") : QStringLiteral("-p"),
                                     QString::number(profile.port)});
        if (!profile.identityFile.isEmpty()) {
            args->append(QStringList{QStringLiteral("-i"),
                                     ConfigStore::expandHome(profile.identityFile),
                                     QStringLiteral("-o"), QStringLiteral("IdentitiesOnly=yes")});
        }
        if (sshSettings.connectTimeout > 0) {
            args->append(QStringList{QStringLiteral("-o"),
                                     QStringLiteral("ConnectTimeout=%1").arg(sshSettings.connectTimeout)});
        }
        if (sshSettings.keepAlive) {
            args->append(QStringList{QStringLiteral("-o"), QStringLiteral("ServerAliveInterval=30"),
                                     QStringLiteral("-o"), QStringLiteral("ServerAliveCountMax=3")});
        }
    };

    auto appendPathOptions = [&](QStringList *args) {
        // OpenSSH parses -o values as config lines even with separate argv
        // entries. RuntimeLocation on macOS can contain "Application Support".
        if (!options.knownHostsPath.isEmpty())
            args->append(QStringList{QStringLiteral("-o"),
                                     QStringLiteral("UserKnownHostsFile=%1")
                                         .arg(quoteConfigValue(QDir::fromNativeSeparators(options.knownHostsPath)))});
        if (options.controlPath.isEmpty())
            return;
        args->append(QStringList{QStringLiteral("-o"),
                                 options.reuseControlMaster
                                     ? QStringLiteral("ControlMaster=no")
                                     : QStringLiteral("ControlMaster=auto"),
                                 QStringLiteral("-o"),
                                 QStringLiteral("ControlPath=%1")
                                     .arg(quoteConfigValue(options.controlPath))});
        if (!options.reuseControlMaster && !options.controlPersist.trimmed().isEmpty()) {
            // Keep the authenticated master briefly after the terminal is
            // replaced so background cleanup of abandoned SFTP staging files
            // can still reuse the same authenticated connection.
            args->append(QStringList{QStringLiteral("-o"),
                                     QStringLiteral("ControlPersist=%1")
                                         .arg(options.controlPersist.trimmed())});
        }
    };

    auto appendOptionsAndTarget = [&](QStringList *args) {
        if (extraEndsOptions) {
            args->append(extraArgs.mid(0, extraArgs.size() - 1));
            appendPathOptions(args);
            args->append(QStringLiteral("--"));
        } else {
            args->append(extraArgs);
            appendPathOptions(args);
        }
        args->append(target);
        if (hasRemoteCommand)
            args->append(profile.remoteCommand);
    };

    if (!hasJumps) {
        if (!proxyCommand.isEmpty()) {
            result.args.append(QStringList{
                QStringLiteral("-o"),
                QStringLiteral("ProxyCommand=%1").arg(proxyCommand)});
        }
        appendCommonOptions(&result.args);
        appendOptionsAndTarget(&result.args);
        result.ok = true;
        return result;
    }

    QStringList aliases;
    const QString config =
        buildJumpConfigText(jumpHosts, sshSettings, options, proxyCommand, &aliases);

    result.usesConfigFile = true;
    result.configText = config;
    result.args.append(QStringList{QStringLiteral("-J"), aliases.join(QLatin1Char(','))});
    appendCommonOptions(&result.args);
    appendOptionsAndTarget(&result.args);
    result.ok = true;
    return result;
}

SshBuildResult SshCommandBuilder::buildJumpAliasProbe(const SshProfile &profile,
                                                      const QVector<JumpHost> &jumpHosts,
                                                      int jumpIndex,
                                                      const SshSettings &sshSettings,
                                                      const QString &sshProgram,
                                                      const SshBuildOptions &options)
{
    SshBuildResult result;
    result.program = sshProgram;
    const auto fail = [&result](const QString &message) {
        result.ok = false;
        result.error = message;
        return result;
    };

    if (profile.host.trimmed().isEmpty())
        return fail(QCoreApplication::translate("zetty", "SSH 主机地址不能为空"));
    if (!isValidSshHost(profile.host))
        return fail(QCoreApplication::translate("zetty", "SSH 主机地址无效：不能包含空白或 @，且不能以 - 开头"));
    if (!isValidSshUser(profile.user))
        return fail(QCoreApplication::translate("zetty", "SSH 用户名无效：不能包含空白或 @，且不能以 - 开头"));
    if (!isValidSshPort(profile.port))
        return fail(QCoreApplication::translate("zetty", "SSH 端口必须在 1-65535 之间"));
    if (!isValidSshPath(profile.identityFile))
        return fail(QCoreApplication::translate("zetty", "SSH 私钥路径无效"));
    if (!isValidSshPath(options.controlPath) || !isValidSshPath(options.knownHostsPath))
        return fail(QCoreApplication::translate("zetty", "SSH 连接共享或主机密钥文件路径无效"));
    if (profile.jumpHostIds.size() != jumpHosts.size())
        return fail(QCoreApplication::translate("zetty", "跳板机配置不完整，无法生成连接链"));
    if (jumpIndex < 0 || jumpIndex >= jumpHosts.size())
        return fail(QCoreApplication::translate("zetty", "跳板机探测序号无效"));

    for (const JumpHost &jump : jumpHosts) {
        if (jump.host.trimmed().isEmpty())
            return fail(QCoreApplication::translate("zetty", "跳板机“%1”的主机地址为空").arg(jump.name));
        if (!isValidSshHost(jump.host))
            return fail(QCoreApplication::translate("zetty", "跳板机“%1”的主机地址无效").arg(jump.name));
        if (!isValidSshUser(jump.user))
            return fail(QCoreApplication::translate("zetty", "跳板机“%1”的用户名无效").arg(jump.name));
        if (!isValidSshPort(jump.port))
            return fail(QCoreApplication::translate("zetty", "跳板机“%1”的端口必须在 1-65535 之间").arg(jump.name));
        if (!isValidSshPath(jump.identityFile))
            return fail(QCoreApplication::translate("zetty", "跳板机“%1”的私钥路径无效").arg(jump.name));
    }

    QString proxyCommand;
    if (profile.proxy.isEnabled()) {
        QString proxyError;
        proxyCommand = buildProxyCommand(profile.proxy, sshSettings, options, &proxyError);
        if (proxyCommand.isEmpty())
            return fail(proxyError);
    }

    QStringList aliases;
    const QString config =
        buildJumpConfigText(jumpHosts, sshSettings, options, proxyCommand, &aliases);
    result.usesConfigFile = true;
    result.configText = config;
    result.hasJumpHosts = true;
    result.target = aliases.at(jumpIndex);
    if (jumpIndex > 0) {
        result.args.append(QStringList{
            QStringLiteral("-J"),
            aliases.mid(0, jumpIndex).join(QLatin1Char(','))});
    }
    appendInvocationFlags(&result.args, options);
    if (!options.knownHostsPath.isEmpty()) {
        result.args.append(QStringList{
            QStringLiteral("-o"),
            QStringLiteral("UserKnownHostsFile=%1")
                .arg(quoteConfigValue(QDir::fromNativeSeparators(options.knownHostsPath)))});
    }
    result.args.append(aliases.at(jumpIndex));
    result.ok = true;
    return result;
}

SshControlSharingInfo SshCommandBuilder::effectiveControlSharing(const QStringList &sshArgs)
{
    SshControlSharingInfo result;
    QString controlMaster;
    QString controlPath;
    bool sawMaster = false;
    bool sawPath = false;
    bool sawM = false;
    bool sawS = false;
    bool ambiguousS = false;

    auto assignOption = [&](const QString &optionText) {
        const QString option = optionText.trimmed();
        int split = option.indexOf(QLatin1Char('='));
        if (split < 0) {
            for (int i = 0; i < option.size(); ++i) {
                if (option.at(i).isSpace()) {
                    split = i;
                    break;
                }
            }
        }
        const QString key = (split < 0 ? option : option.left(split)).trimmed();
        const QString value = split < 0 ? QString() : unquoteConfigValue(option.mid(split + 1));
        if (key.compare(QStringLiteral("ControlMaster"), Qt::CaseInsensitive) == 0) {
            if (!sawMaster) {
                controlMaster = value;
                sawMaster = true;
            }
        } else if (key.compare(QStringLiteral("ControlPath"), Qt::CaseInsensitive) == 0) {
            if (!sawPath) {
                controlPath = value;
                sawPath = true;
            }
        }
    };

    auto clusterContainsMaster = [](const QString &arg) {
        if (!arg.startsWith(QLatin1Char('-')) || arg.startsWith(QStringLiteral("--")))
            return false;
        const QString cluster = arg.mid(1);
        static const QString optionsWithArguments = QStringLiteral("BbcDEeFIiJLlmOoPpQRSWw");
        for (const QChar ch : cluster) {
            if (ch == QLatin1Char('M'))
                return true;
            if (optionsWithArguments.contains(ch))
                return false;
        }
        return false;
    };

    for (int i = 0; i < sshArgs.size(); ++i) {
        const QString &arg = sshArgs.at(i);
        if (arg == QLatin1String("--"))
            break;
        if (arg == QStringLiteral("-M") || clusterContainsMaster(arg)) {
            sawM = true;
            continue;
        }
        if (arg == QStringLiteral("-o")
            || (arg.startsWith(QStringLiteral("-o")) && arg.size() > 2)) {
            QString option;
            if (arg == QStringLiteral("-o")) {
                if (++i >= sshArgs.size())
                    break;
                option = sshArgs.at(i);
            } else {
                option = arg.mid(2);
            }
            assignOption(option);
            continue;
        }
        if (arg == QStringLiteral("-S")
            || (arg.startsWith(QStringLiteral("-S")) && arg.size() > 2)) {
            QString path;
            if (arg == QStringLiteral("-S")) {
                if (++i >= sshArgs.size())
                    break;
                path = sshArgs.at(i).trimmed();
            } else {
                path = arg.mid(2).trimmed();
            }
            if (sawS && controlPath != path)
                ambiguousS = true;
            controlPath = path;
            sawS = true;
            sawPath = true;
        }
    }

    if (ambiguousS)
        return result;
    if (sawM) {
        // OpenSSH's -M forces mastering on even when -o ControlMaster=no was
        // parsed earlier.
        controlMaster = QStringLiteral("yes");
    }
    if (controlMaster.isEmpty())
        return result;

    const QString master = controlMaster.trimmed().toLower();
    if (master == QLatin1String("no") || master == QLatin1String("false")) {
        result.state = SshControlSharing::Disabled;
        return result;
    }
    if (master != QLatin1String("yes") && master != QLatin1String("auto")
        && master != QLatin1String("true")) {
        return result;
    }
    if (controlPath.trimmed().isEmpty()
        || controlPath.trimmed().compare(QStringLiteral("none"), Qt::CaseInsensitive) == 0) {
        return result;
    }
    QString path = ConfigStore::expandHome(controlPath.trimmed());
    if (path.contains(QLatin1Char('%')) || !QDir::isAbsolutePath(path))
        return result;
    result.state = SshControlSharing::Expected;
    result.controlPath = path;
    return result;
}

QString SshCommandBuilder::sharedControlPath(const SshProfile &profile,
                                             const QVector<JumpHost> &jumpHosts,
                                             const QString &sessionToken)
{
#ifdef Q_OS_WIN
    // Windows OpenSSH cannot share a ControlMaster Unix-domain socket.
    Q_UNUSED(profile)
    Q_UNUSED(jumpHosts)
    Q_UNUSED(sessionToken)
    return {};
#else
    QCryptographicHash hash(QCryptographicHash::Sha1);
    auto add = [&hash](const QString &value) {
        hash.addData(value.toUtf8());
        hash.addData(QByteArray(1, '\0'));
    };
    add(profile.id);
    add(profile.host);
    add(profile.user);
    add(QString::number(profile.port));
    add(profile.identityFile);
    add(profile.extraArgs);
    add(sshBackendToString(profile.backend));
    for (const JumpHost &jump : jumpHosts) {
        add(jump.id);
        add(jump.host);
        add(jump.user);
        add(QString::number(jump.port));
        add(jump.identityFile);
        add(sshAuthMethodToString(jump.authMethod));
    }
    static const QString processToken =
        QStringLiteral("%1-%2")
            .arg(static_cast<qulonglong>(::getpid()))
            .arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
    add(sessionToken.isEmpty() ? processToken : sessionToken);

    // OpenSSH's ControlPath is a Unix-domain socket and has a short length
    // limit (104 bytes on macOS).  Prefer the per-user runtime directory, but
    // fall back to /tmp when that path would be too long for a well-known
    // OpenSSH socket path.  The fallback directory remains user-private.
    QStringList bases;
    const QString runtimeBase = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (!runtimeBase.isEmpty())
        bases.append(runtimeBase);
    bases.append(QDir::tempPath());
#ifdef Q_OS_MACOS
    bases.append(QStringLiteral("/tmp"));
#endif
    const QString key = QString::fromLatin1(hash.result().toHex().left(20));
    const QString suffix = QStringLiteral("zetty-ssh-%1").arg(static_cast<qulonglong>(::getuid()));
    for (const QString &base : bases) {
        if (base.isEmpty())
            continue;
        const QString dir = QDir(base).filePath(suffix);
        const QString path = QDir(dir).filePath(key + QStringLiteral(".sock"));
        // The master first binds a temporary name with a dot and 16 random
        // bytes. sun_path also needs a terminating NUL. Count bytes, not QChars.
        constexpr int maxPathBytes = int(sizeof(sockaddr_un::sun_path)) - 18;
        if (QFile::encodeName(path).size() > maxPathBytes)
            continue;
        if (!QDir().mkpath(dir))
            continue;
        if (!QFile::setPermissions(dir, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                       | QFileDevice::ExeOwner))
            continue;
        return path;
    }
    return QString();
#endif
}

} // namespace zetty
