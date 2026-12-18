#include "core/SshQuickConnect.h"

#include "core/SshCommandBuilder.h"

#include <QUrl>

namespace zerminal {

namespace {

bool hasSpaceOrControl(const QString &value)
{
    for (const QChar ch : value) {
        if (ch.isSpace() || ch.unicode() < 0x20 || ch.unicode() == 0x7f)
            return true;
    }
    return false;
}

bool isValidHost(const QString &value)
{
    return !value.isEmpty() && !value.startsWith(QLatin1Char('-'))
        && !value.contains(QLatin1Char('@')) && !hasSpaceOrControl(value);
}

bool isValidUser(const QString &value)
{
    if (value.isEmpty())
        return true;
    return !value.startsWith(QLatin1Char('-')) && !value.contains(QLatin1Char('@'))
        && !hasSpaceOrControl(value);
}

QString quotedArgument(const QString &value)
{
    bool needsQuotes = value.isEmpty();
    for (const QChar ch : value) {
        if (ch.isSpace() || ch == QLatin1Char('"') || ch == QLatin1Char('\\')
            || ch == QLatin1Char('\'') || ch == QLatin1Char('#')) {
            needsQuotes = true;
            break;
        }
    }
    if (!needsQuotes)
        return value;
    QString quoted;
    quoted.reserve(value.size() + 2);
    quoted.append(QLatin1Char('"'));
    for (const QChar ch : value) {
        if (ch == QLatin1Char('\\') || ch == QLatin1Char('"'))
            quoted.append(QLatin1Char('\\'));
        quoted.append(ch);
    }
    quoted.append(QLatin1Char('"'));
    return quoted;
}

QString quickProfileName(const QString &host, const QString &user, int port)
{
    QString name = user.isEmpty() ? host : user + QLatin1Char('@') + host;
    if (port != 22)
        name += QLatin1Char(':') + QString::number(port);
    return name;
}

bool isForbiddenShortOption(QChar option)
{
    // These options do not start an interactive terminal session.
    return option == QLatin1Char('N') || option == QLatin1Char('f')
        || option == QLatin1Char('G') || option == QLatin1Char('V')
        || option == QLatin1Char('W') || option == QLatin1Char('O')
        || option == QLatin1Char('Q') || option == QLatin1Char('s');
}

} // namespace

SshQuickConnectResult parseSshQuickConnect(const QString &input)
{
    SshQuickConnectResult result;
    const QString text = input.trimmed();
    if (text.isEmpty()) {
        result.error = QStringLiteral("请输入 SSH 目标，例如 ssh user@host 或 ssh://user@host:22");
        return result;
    }

    QString host;
    QString user;
    QString identityFile;
    int port = 22;
    bool portSpecified = false;
    QStringList preservedOptions;
    QString remoteCommand;

    if (text.startsWith(QStringLiteral("ssh://"), Qt::CaseInsensitive)) {
        const QUrl url(text);
        if (!url.isValid() || url.scheme().compare(QStringLiteral("ssh"), Qt::CaseInsensitive) != 0) {
            result.error = QStringLiteral("无法解析 ssh:// 地址");
            return result;
        }
        if (url.host().isEmpty()) {
            result.error = QStringLiteral("ssh:// 地址缺少主机名");
            return result;
        }
        if (!url.password().isEmpty()) {
            result.error = QStringLiteral("快速连接不支持在 ssh:// 地址中携带密码");
            return result;
        }
        if (url.hasQuery() || url.hasFragment()) {
            result.error = QStringLiteral("ssh:// 快速连接不支持查询参数或片段");
            return result;
        }
        if (!url.path().isEmpty() && url.path() != QLatin1String("/")) {
            result.error = QStringLiteral("ssh:// 快速连接不支持路径");
            return result;
        }
        host = url.host();
        user = url.userName();
        if (url.port(-1) >= 0) {
            port = url.port();
            portSpecified = true;
        }
    } else {
        bool ok = false;
        QString splitError;
        QStringList tokens =
            SshCommandBuilder::splitArguments(text, &ok, &splitError);
        if (!ok) {
            result.error = splitError;
            return result;
        }
        if (tokens.isEmpty()) {
            result.error = QStringLiteral("请输入 SSH 目标");
            return result;
        }
        if (tokens.first().compare(QStringLiteral("ssh"), Qt::CaseInsensitive) == 0
            || tokens.first().endsWith(QStringLiteral("/ssh"))) {
            tokens.removeFirst();
        }
        if (tokens.isEmpty()) {
            result.error = QStringLiteral("请输入 SSH 目标");
            return result;
        }

        const QString argOptions = QStringLiteral("BbcDEeFIiJLlmOoPpQRSWw");
        const QString noArgOptions = QStringLiteral("46AaCfGgKkMNnqsTtVvXxYyZ");
        int index = 0;
        for (; index < tokens.size(); ++index) {
            const QString &token = tokens.at(index);
            if (token == QLatin1String("--")) {
                ++index;
                break;
            }
            if (!token.startsWith(QLatin1Char('-')) || token.size() == 1)
                break;

            preservedOptions.append(token);
            for (int pos = 1; pos < token.size(); ++pos) {
                const QChar option = token.at(pos);
                if (isForbiddenShortOption(option)) {
                    result.error = QStringLiteral("快速连接不支持参数 -%1").arg(option);
                    return result;
                }
                if (argOptions.contains(option)) {
                    QString value;
                    if (pos + 1 < token.size()) {
                        value = token.mid(pos + 1);
                    } else {
                        if (index + 1 >= tokens.size()) {
                            result.error = QStringLiteral("ssh 参数 -%1 缺少参数值").arg(option);
                            return result;
                        }
                        value = tokens.at(++index);
                        preservedOptions.append(value);
                    }
                    if (option == QLatin1Char('p')) {
                        bool portOk = false;
                        const int parsedPort = value.toInt(&portOk);
                        if (!portOk || parsedPort < 1 || parsedPort > 65535) {
                            result.error = QStringLiteral("SSH 端口无效：%1").arg(value);
                            return result;
                        }
                        if (!portSpecified) {
                            port = parsedPort;
                            portSpecified = true;
                        }
                    } else if (option == QLatin1Char('l')) {
                        if (value.trimmed().isEmpty()) {
                            result.error = QStringLiteral("ssh 参数 -l 的用户名不能为空");
                            return result;
                        }
                        if (user.isEmpty())
                            user = value;
                    } else if (option == QLatin1Char('i')) {
                        if (value.trimmed().isEmpty()) {
                            result.error = QStringLiteral("ssh 参数 -i 的私钥路径不能为空");
                            return result;
                        }
                        if (identityFile.isEmpty())
                            identityFile = value;
                    }
                    break;
                }
                if (!noArgOptions.contains(option)) {
                    result.error = QStringLiteral("不支持的 ssh 参数：-%1").arg(option);
                    return result;
                }
            }
        }

        if (index >= tokens.size()) {
            result.error = QStringLiteral("缺少 SSH 目标主机");
            return result;
        }
        const QString destination = tokens.at(index);
        if (index + 1 < tokens.size())
            remoteCommand = tokens.mid(index + 1).join(QLatin1Char(' '));
        const int separator = destination.lastIndexOf(QLatin1Char('@'));
        if (separator >= 0) {
            if (user.isEmpty())
                user = destination.left(separator);
            host = destination.mid(separator + 1);
        } else {
            host = destination;
        }
    }

    if (!isValidHost(host)) {
        result.error = QStringLiteral("SSH 主机地址无效：不能为空、包含空格或 @，且不能以 - 开头");
        return result;
    }
    if (!isValidUser(user)) {
        result.error = QStringLiteral("SSH 用户名无效：不能包含空格或 @，且不能以 - 开头");
        return result;
    }
    if (port < 1 || port > 65535) {
        result.error = QStringLiteral("SSH 端口必须在 1-65535 之间");
        return result;
    }

    QStringList quotedOptions;
    quotedOptions.reserve(preservedOptions.size());
    for (const QString &token : preservedOptions)
        quotedOptions.append(quotedArgument(token));
    result.profile = SshProfile();
    result.profile.name = quickProfileName(host, user, port);
    result.profile.host = host;
    result.profile.user = user;
    result.profile.port = port;
    result.profile.identityFile = identityFile;
    result.profile.extraArgs = quotedOptions.join(QLatin1Char(' '));
    result.profile.remoteCommand = remoteCommand;
    result.profile.backend = QStringLiteral("openssh");
    result.profile.authMethod = QStringLiteral("auto");
    result.ok = true;
    return result;
}

} // namespace zerminal
