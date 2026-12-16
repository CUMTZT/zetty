#pragma once

#include <QFile>
#include <QString>
#include <QUuid>

#include <cerrno>
#include <cstdio>
#include <cstring>

namespace zerminal {

/// A hidden staging name in the same directory as the transfer target.  Both
/// remote and local transfer paths use this helper so staged files are always
/// on the same filesystem as the final destination.
inline QString transferTempPath(const QString &targetPath)
{
    const int slash = targetPath.lastIndexOf(QLatin1Char('/'));
    const QString directory = slash >= 0 ? targetPath.left(slash + 1) : QString();
    const QString token =
        QUuid::createUuid().toString(QUuid::WithoutBraces).remove(QLatin1Char('-')).left(16);
    return directory + QStringLiteral(".zerminal-part-") + token;
}

/// Replaces targetPath with tempPath only after a complete download.  On Unix
/// rename(2) is atomic and replaces an existing (already-confirmed) target,
/// leaving the original untouched if the download failed before this point.
inline bool commitLocalTransferFile(const QString &tempPath, const QString &targetPath,
                                    QString *error = nullptr)
{
#ifdef Q_OS_UNIX
    const QByteArray from = QFile::encodeName(tempPath);
    const QByteArray to = QFile::encodeName(targetPath);
    if (::rename(from.constData(), to.constData()) == 0)
        return true;
    if (error)
        *error = QString::fromLocal8Bit(std::strerror(errno));
    return false;
#else
    if (QFile::exists(targetPath) && !QFile::remove(targetPath)) {
        if (error)
            *error = QStringLiteral("无法替换目标文件");
        return false;
    }
    if (QFile::rename(tempPath, targetPath))
        return true;
    if (error)
        *error = QStringLiteral("无法将临时文件移动到目标位置");
    return false;
#endif
}

} // namespace zerminal
