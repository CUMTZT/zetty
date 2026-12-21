#pragma once

#include <QFile>
#include <QString>
#include <QUuid>

#include <cerrno>
#include <cstdio>
#include <cstring>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace zerminal {

/// Number of automatic retries after a failed upload/download.  Retries keep
/// the staging files so a partially transferred file can resume from its
/// current offset instead of starting over.
constexpr int kSftpTransferMaxRetries = 2;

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
/// Without explicit overwrite authorization the target is created only if it
/// does not already exist.  On Unix this requires a hard-link commit; if the
/// filesystem cannot provide it the operation fails and leaves the target
/// untouched instead of falling back to an overwriting rename.  When replacing
/// an existing target, its permission bits are copied to the staged file
/// before the rename so the replacement cannot silently loosen permissions.
/// If the target is absent at commit time, even an overwrite-authorized
/// transfer uses the hard-link commit so an object created concurrently is not
/// overwritten.  The type check and rename are not atomic with respect to a
/// concurrent path replacement.
inline bool commitLocalTransferFile(const QString &tempPath, const QString &targetPath,
                                    bool allowOverwrite = false,
                                    QString *error = nullptr)
{
#ifdef Q_OS_UNIX
    const QByteArray from = QFile::encodeName(tempPath);
    const QByteArray to = QFile::encodeName(targetPath);
    auto linkWithoutOverwrite = [&]() -> bool {
        if (::link(from.constData(), to.constData()) == 0) {
            ::unlink(from.constData());
            return true;
        }
        if (errno == EEXIST) {
            if (error)
                *error = QStringLiteral("目标文件已存在");
            return false;
        }
        if (error)
            *error = QStringLiteral("无法保证不覆盖目标文件：%1")
                         .arg(QString::fromLocal8Bit(std::strerror(errno)));
        return false;
    };
    if (!allowOverwrite)
        return linkWithoutOverwrite();
    bool targetExists = false;
    if (allowOverwrite) {
        struct stat targetStat;
        if (::lstat(to.constData(), &targetStat) == 0) {
            if (!S_ISREG(targetStat.st_mode)) {
                if (error) {
                    *error = QStringLiteral("目标路径不是普通文件，拒绝覆盖：%1")
                                 .arg(targetPath);
                }
                return false;
            }
            targetExists = true;
            if (::chmod(from.constData(), targetStat.st_mode & 07777) != 0) {
                if (error)
                    *error = QString::fromLocal8Bit(std::strerror(errno));
                return false;
            }
        } else if (errno != ENOENT) {
            if (error)
                *error = QString::fromLocal8Bit(std::strerror(errno));
            return false;
        }
    }
    if (!targetExists)
        return linkWithoutOverwrite();
    if (::rename(from.constData(), to.constData()) == 0)
        return true;
    if (error)
        *error = QString::fromLocal8Bit(std::strerror(errno));
    return false;
#else
    if (!allowOverwrite) {
        if (error)
            *error = QStringLiteral("当前平台无法保证不覆盖提交");
        return false;
    }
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
