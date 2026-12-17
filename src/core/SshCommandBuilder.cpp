#include "core/SshCommandBuilder.h"

#include "core/ConfigStore.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QUuid>

#include <sys/un.h>
#include <unistd.h>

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

bool isValidHost(const QString &host)
{
    if (host.isEmpty() || host.startsWith(QLatin1Char('-')) || host.contains(QLatin1Char('@')))
        return false;
    return !hasControlOrSpace(host);
}

bool isValidUser(const QString &user)
{
    if (user.isEmpty())
        return true;
    if (user.startsWith(QLatin1Char('-')) || user.contains(QLatin1Char('@')))
        return false;
    return !hasControlOrSpace(user);
}

bool isValidPath(const QString &path)
{
    return !path.contains(QLatin1Char('\n')) && !path.contains(QLatin1Char('\r'))
        && !path.contains(QChar(0));
}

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

bool includeFileExists(const QString &path)
{
    return !path.isEmpty() && isValidPath(path) && QFileInfo::exists(path)
        && QFileInfo(path).isFile();
}

void appendConfigOption(QString *config, const QString &key, const QString &value)
{
    config->append(QStringLiteral("    %1 %2\n").arg(key, value));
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
        return fail(QStringLiteral("附加 SSH 参数末尾存在未完成的转义符"));
    if (quote != Quote::None)
        return fail(QStringLiteral("附加 SSH 参数中的引号没有闭合"));
    if (tokenStarted)
        result.append(current);

    for (const QString &arg : result) {
        if (arg.contains(QLatin1Char('\n')) || arg.contains(QLatin1Char('\r'))
            || arg.contains(QChar(0))) {
            return fail(QStringLiteral("附加 SSH 参数不能包含换行符或空字符"));
        }
    }
    return result;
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
        return fail(QStringLiteral("SSH 主机地址不能为空"));
    if (!isValidHost(profile.host))
        return fail(QStringLiteral("SSH 主机地址无效：不能包含空白或 @，且不能以 - 开头"));
    if (!isValidUser(profile.user))
        return fail(QStringLiteral("SSH 用户名无效：不能包含空白或 @，且不能以 - 开头"));
    if (profile.port < 1 || profile.port > 65535)
        return fail(QStringLiteral("SSH 端口必须在 1-65535 之间"));
    if (!isValidPath(profile.identityFile))
        return fail(QStringLiteral("SSH 私钥路径无效"));
    if (!isValidPath(options.controlPath) || !isValidPath(options.knownHostsPath))
        return fail(QStringLiteral("SSH 连接共享或主机密钥文件路径无效"));
    if (profile.jumpHostIds.size() != jumpHosts.size())
        return fail(QStringLiteral("跳板机配置不完整，无法生成连接链"));

    bool extraOk = true;
    QString extraError;
    const QStringList extraArgs = splitArguments(profile.extraArgs, &extraOk, &extraError);
    if (!extraOk)
        return fail(extraError);

    for (const JumpHost &jump : jumpHosts) {
        if (jump.host.trimmed().isEmpty())
            return fail(QStringLiteral("跳板机“%1”的主机地址为空").arg(jump.name));
        if (!isValidHost(jump.host))
            return fail(QStringLiteral("跳板机“%1”的主机地址无效").arg(jump.name));
        if (!isValidUser(jump.user))
            return fail(QStringLiteral("跳板机“%1”的用户名无效").arg(jump.name));
        if (jump.port < 1 || jump.port > 65535)
            return fail(QStringLiteral("跳板机“%1”的端口必须在 1-65535 之间").arg(jump.name));
        if (!isValidPath(jump.identityFile))
            return fail(QStringLiteral("跳板机“%1”的私钥路径无效").arg(jump.name));
    }

    const bool hasJumps = !jumpHosts.isEmpty();
    result.hasJumpHosts = hasJumps;
    const QString target = profile.user.isEmpty()
        ? profile.host
        : profile.user + QLatin1Char('@') + profile.host;
    result.target = target + QLatin1Char(':') + QString::number(profile.port);

    // Options that apply to the final ssh invocation.
    auto appendCommonOptions = [&](QStringList *args) {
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
                                         .arg(quoteConfigValue(options.knownHostsPath))});
        if (options.controlPath.isEmpty())
            return;
        args->append(QStringList{QStringLiteral("-o"),
                                 options.reuseControlMaster
                                     ? QStringLiteral("ControlMaster=no")
                                     : QStringLiteral("ControlMaster=auto"),
                                 QStringLiteral("-o"),
                                 QStringLiteral("ControlPath=%1")
                                     .arg(quoteConfigValue(options.controlPath))});
        if (!options.reuseControlMaster) {
            // Keep the authenticated master briefly after the terminal is
            // replaced so background cleanup of abandoned SFTP staging files
            // can still reuse the same authenticated connection.
            args->append(QStringList{QStringLiteral("-o"),
                                     QStringLiteral("ControlPersist=15")});
        }
    };

    if (!hasJumps) {
        appendCommonOptions(&result.args);
        result.args.append(extraArgs);
        appendPathOptions(&result.args);
        result.args.append(target);
        result.ok = true;
        return result;
    }

    QStringList aliases;
    QString config = QStringLiteral(
        "# Generated by zerminal. This file is ephemeral and contains no passwords.\n"
        "# Each jump host is a dedicated Host block so it can use its own key.\n");

    for (int i = 0; i < jumpHosts.size(); ++i) {
        const JumpHost &jump = jumpHosts.at(i);
        const QString alias = QStringLiteral("zerminal-jump-%1").arg(i + 1);
        aliases.append(alias);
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
        // The hop itself must be reached directly, not through a host-wide
        // ProxyJump/ProxyCommand inherited from the user's ssh_config.
        appendConfigOption(&config, QStringLiteral("ProxyJump"), QStringLiteral("none"));
        appendConfigOption(&config, QStringLiteral("ProxyCommand"), QStringLiteral("none"));
        if (sshSettings.connectTimeout > 0)
            appendConfigOption(&config, QStringLiteral("ConnectTimeout"),
                               QString::number(sshSettings.connectTimeout));
        if (sshSettings.keepAlive) {
            appendConfigOption(&config, QStringLiteral("ServerAliveInterval"), QStringLiteral("30"));
            appendConfigOption(&config, QStringLiteral("ServerAliveCountMax"), QStringLiteral("3"));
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
                config.append(QStringLiteral("Include %1\n").arg(quoteConfigValue(path)));
        }
    }

    result.usesConfigFile = true;
    result.configText = config;
    result.args.append(QStringList{QStringLiteral("-J"), aliases.join(QLatin1Char(','))});
    appendCommonOptions(&result.args);
    result.args.append(extraArgs);
    appendPathOptions(&result.args);
    result.args.append(target);
    result.ok = true;
    return result;
}

QString SshCommandBuilder::sharedControlPath(const SshProfile &profile,
                                             const QVector<JumpHost> &jumpHosts,
                                             const QString &sessionToken)
{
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
    add(profile.backend);
    for (const JumpHost &jump : jumpHosts) {
        add(jump.id);
        add(jump.host);
        add(jump.user);
        add(QString::number(jump.port));
        add(jump.identityFile);
        add(jump.authMethod);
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
    const QString suffix = QStringLiteral("zerminal-ssh-%1").arg(static_cast<qulonglong>(::getuid()));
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
}

} // namespace zerminal
