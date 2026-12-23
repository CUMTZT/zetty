#include "core/SftpEntryFormat.h"

#include <QDateTime>

#include <sys/stat.h>

namespace zerminal {

QString sftpFormatSize(quint64 size)
{
    if (size < 1024)
        return QString::number(size) + QStringLiteral(" B");
    const char *units[] = {"KB", "MB", "GB", "TB"};
    double value = static_cast<double>(size);
    int unit = -1;
    while (value >= 1024.0 && unit < 3) {
        value /= 1024.0;
        ++unit;
    }
    return QString::number(value, 'f', value >= 10.0 ? 0 : 1) + QLatin1Char(' ')
        + QString::fromLatin1(units[unit]);
}

QString sftpFormatDate(quint32 mtime)
{
    if (mtime == 0)
        return QStringLiteral("--");
    return QDateTime::fromSecsSinceEpoch(static_cast<qint64>(mtime)).toString(
        QStringLiteral("yyyy-MM-dd HH:mm"));
}

QString sftpModeString(quint32 mode)
{
    QString result = QStringLiteral("----------");
    if (S_ISDIR(mode))
        result[0] = QLatin1Char('d');
    else if (S_ISLNK(mode))
        result[0] = QLatin1Char('l');

    const struct {
        mode_t bit;
        int index;
        char value;
    } flags[] = {
        {S_IRUSR, 1, 'r'}, {S_IWUSR, 2, 'w'},
        {S_IRGRP, 4, 'r'}, {S_IWGRP, 5, 'w'},
        {S_IROTH, 7, 'r'}, {S_IWOTH, 8, 'w'},
    };
    for (const auto &flag : flags) {
        if (mode & flag.bit)
            result[flag.index] = QLatin1Char(flag.value);
    }

    const bool setuid = (mode & S_ISUID) != 0;
    const bool setgid = (mode & S_ISGID) != 0;
    const bool sticky = (mode & S_ISVTX) != 0;
    if (mode & S_IXUSR)
        result[3] = QLatin1Char(setuid ? 's' : 'x');
    else if (setuid)
        result[3] = QLatin1Char('S');
    if (mode & S_IXGRP)
        result[6] = QLatin1Char(setgid ? 's' : 'x');
    else if (setgid)
        result[6] = QLatin1Char('S');
    if (mode & S_IXOTH)
        result[9] = QLatin1Char(sticky ? 't' : 'x');
    else if (sticky)
        result[9] = QLatin1Char('T');
    return result;
}

} // namespace zerminal
