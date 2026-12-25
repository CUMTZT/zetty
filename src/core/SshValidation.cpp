#include "core/SshValidation.h"

namespace zerminal {

bool sshTextHasControlOrSpace(const QString &value)
{
    for (const QChar ch : value) {
        if (ch.isSpace() || ch.unicode() < 0x20 || ch.unicode() == 0x7f)
            return true;
    }
    return false;
}

bool isValidSshHost(const QString &host)
{
    if (host.isEmpty() || host.startsWith(QLatin1Char('-'))
        || host.contains(QLatin1Char('@'))) {
        return false;
    }
    return !sshTextHasControlOrSpace(host);
}

bool isValidSshUser(const QString &user)
{
    if (user.isEmpty())
        return true;
    if (user.startsWith(QLatin1Char('-')) || user.contains(QLatin1Char('@')))
        return false;
    return !sshTextHasControlOrSpace(user);
}

bool isValidSshPath(const QString &path)
{
    return !path.contains(QLatin1Char('\n')) && !path.contains(QLatin1Char('\r'))
        && !path.contains(QChar(0));
}

bool isValidSshBindAddress(const QString &address)
{
    if (address.isEmpty())
        return true;
    return !address.startsWith(QLatin1Char('-'))
        && !address.contains(QLatin1Char('@'))
        && !sshTextHasControlOrSpace(address);
}

bool isValidSshPort(int port)
{
    return port >= 1 && port <= 65535;
}

QString normalizeProxyHost(const QString &host)
{
    QString trimmed = host.trimmed();
    if (trimmed.size() >= 2 && trimmed.startsWith(QLatin1Char('['))
        && trimmed.endsWith(QLatin1Char(']'))) {
        trimmed = trimmed.mid(1, trimmed.size() - 2).trimmed();
    }
    return trimmed;
}

bool isValidProxyHost(const QString &host)
{
    const QString clean = normalizeProxyHost(host);
    if (clean.isEmpty() || clean.startsWith(QLatin1Char('-'))
        || clean.contains(QLatin1Char('@'))
        || clean.contains(QLatin1Char('['))
        || clean.contains(QLatin1Char(']'))) {
        return false;
    }
    return !sshTextHasControlOrSpace(clean);
}

bool isValidProxyUsername(const QString &username, ProxyType type)
{
    if (username.isEmpty())
        return false;
    if (username.contains(QLatin1Char('\r'))
        || username.contains(QLatin1Char('\n'))
        || username.contains(QChar(0))) {
        return false;
    }
    const QByteArray utf8 = username.toUtf8();
    if (type == ProxyType::Socks5)
        return !utf8.isEmpty() && utf8.size() <= 255;
    if (type == ProxyType::Http)
        return !utf8.isEmpty() && !utf8.contains(':');
    return false;
}

} // namespace zerminal
