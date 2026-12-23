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

} // namespace zerminal
