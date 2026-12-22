#pragma once

#include "core/QtCompat.h"

#include <QFileInfo>
#include <QString>
#include <QStringList>

#include <limits>

namespace zerminal {

inline qint64 clampRemoteSizeToQint64(quint64 value)
{
    return value > static_cast<quint64>(std::numeric_limits<qint64>::max())
        ? std::numeric_limits<qint64>::max()
        : static_cast<qint64>(value);
}

inline bool isValidRemoteChildName(const QString &name)
{
    return !name.isEmpty() && name != QLatin1String(".")
        && name != QLatin1String("..") && !name.contains(QLatin1Char('/'))
        && !name.contains(QLatin1Char('\\'));
}

inline QString joinRemotePath(const QString &directory, const QString &name)
{
    if (name.isEmpty())
        return directory;
    if (name.startsWith(QLatin1Char('/')))
        return name;
    if (directory.isEmpty() || directory == QLatin1String("/"))
        return QLatin1Char('/') + name;
    if (directory.endsWith(QLatin1Char('/')))
        return directory + name;
    return directory + QLatin1Char('/') + name;
}

inline QString joinRemoteChildPath(const QString &directory, const QString &name)
{
    if (!isValidRemoteChildName(name))
        return QString();
    if (directory.isEmpty() || directory == QLatin1String("/"))
        return QLatin1Char('/') + name;
    if (directory.endsWith(QLatin1Char('/')))
        return directory + name;
    return directory + QLatin1Char('/') + name;
}

inline QString parentRemotePath(const QString &path)
{
    if (path.isEmpty() || path == QLatin1String("/"))
        return QStringLiteral("/");
    const int slash = path.lastIndexOf(QLatin1Char('/'));
    if (slash <= 0)
        return QStringLiteral("/");
    return path.left(slash);
}

inline QString normalizedRemotePath(const QString &path)
{
    QString p = path.trimmed();
    if (p.isEmpty())
        return QStringLiteral("/");
    p.replace(QLatin1String("\\"), QLatin1String("/"));
    while (p.contains(QLatin1String("//")))
        p.replace(QLatin1String("//"), QLatin1String("/"));
    if (p.size() > 1 && p.endsWith(QLatin1Char('/')))
        p.chop(1);
    if (!p.startsWith(QLatin1Char('/')))
        p.prepend(QLatin1Char('/'));
    return p;
}

inline QString relativeRemotePath(const QString &root, const QString &path)
{
    if (path == root)
        return QString();
    if (root == QLatin1String("/"))
        return path.startsWith(QLatin1Char('/')) ? path.mid(1) : path;
    if (path.startsWith(root + QLatin1Char('/')))
        return path.mid(root.size() + 1);
    return QFileInfo(path).fileName();
}

inline QString resolveSftpStartPath(const QString &reported, const QString &home)
{
    const QString path = reported.trimmed();
    if (path.isEmpty() || path == QLatin1String("~"))
        return home;
    if (path.startsWith(QLatin1String("~/")))
        return home + path.mid(1);
    if (path.startsWith(QLatin1Char('/')))
        return normalizedRemotePath(path);
    return home;
}

inline QString resolveEnteredRemotePath(const QString &input, const QString &basePath,
                                        const QString &homePath)
{
    QString path = input.trimmed();
    if (path.isEmpty())
        return normalizedRemotePath(homePath.isEmpty() ? QStringLiteral("/") : homePath);
    path.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (path == QLatin1String("~"))
        path = homePath;
    else if (path.startsWith(QLatin1String("~/")))
        path = homePath + path.mid(1);
    else if (!path.startsWith(QLatin1Char('/')))
        path = joinRemotePath(basePath, path);
    path = normalizedRemotePath(path);

    const QStringList parts = path.split(QLatin1Char('/'), ZERMINAL_SKIP_EMPTY_PARTS);
    QStringList resolved;
    for (const QString &part : parts) {
        if (part == QLatin1String("."))
            continue;
        if (part == QLatin1String("..")) {
            if (!resolved.isEmpty())
                resolved.removeLast();
            continue;
        }
        resolved.append(part);
    }
    return resolved.isEmpty() ? QStringLiteral("/") : QLatin1Char('/') + resolved.join(QLatin1Char('/'));
}

} // namespace zerminal
