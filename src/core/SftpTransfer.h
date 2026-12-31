#pragma once

#include "core/PosixError.h"
#include <QCoreApplication>

#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QString>
#include <QUuid>

#include <cerrno>
#include <cstdio>
#include <cstring>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#include <unistd.h>
#elif defined(Q_OS_WIN)
#include <windows.h>
#include <system_error>
#endif

namespace zetty {

/// Number of automatic retries after a failed upload/download.  Retries keep
/// the staging files so a partially transferred file can resume from its
/// current offset instead of starting over.
constexpr int kSftpTransferMaxRetries = 2;

// A remote name is a single path component, even on Windows where backslash
// is a separator and a colon may select a drive or an alternate data stream.
inline bool validLocalFileName(const QString &name)
{
    if (name.isEmpty() || name == QLatin1String(".") || name == QLatin1String("..")
        || name.contains(QLatin1Char('/')) || name.contains(QChar(0)))
        return false;
#ifdef Q_OS_WIN
    static const QRegularExpression invalid(
        QStringLiteral(R"([\\:*?\x22<>|\x00-\x1f]|[ .]$|^(?:con|prn|aux|nul|com[1-9]|lpt[1-9]) *(?:\.|$))"),
        QRegularExpression::CaseInsensitiveOption);
    return !invalid.match(name).hasMatch();
#else
    return true;
#endif
}

/// A hidden staging name in the same directory as the transfer target.  Both
/// remote and local transfer paths use this helper so staged files are always
/// on the same filesystem as the final destination.
inline QString transferTempPath(const QString &targetPath)
{
    const int slash = targetPath.lastIndexOf(QLatin1Char('/'));
    const QString directory = slash >= 0 ? targetPath.left(slash + 1) : QString();
    const QString token =
        QUuid::createUuid().toString(QUuid::WithoutBraces).remove(QLatin1Char('-')).left(16);
    return directory + QStringLiteral(".zetty-part-") + token;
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
                *error = QCoreApplication::translate("zetty", "目标文件已存在");
            return false;
        }
        if (error)
            *error = QCoreApplication::translate("zetty", "无法保证不覆盖目标文件：%1")
                         .arg(posixErrorString(errno));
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
                    *error = QCoreApplication::translate("zetty", "目标路径不是普通文件，拒绝覆盖：%1")
                                 .arg(targetPath);
                }
                return false;
            }
            targetExists = true;
            if (::chmod(from.constData(), targetStat.st_mode & 07777) != 0) {
                if (error)
                    *error = posixErrorString(errno);
                return false;
            }
        } else if (errno != ENOENT) {
            if (error)
                *error = posixErrorString(errno);
            return false;
        }
    }
    if (!targetExists)
        return linkWithoutOverwrite();
    if (::rename(from.constData(), to.constData()) == 0)
        return true;
    if (error)
        *error = posixErrorString(errno);
    return false;
#elif defined(Q_OS_WIN)
    const std::wstring from = QDir::toNativeSeparators(tempPath).toStdWString();
    const std::wstring to = QDir::toNativeSeparators(targetPath).toStdWString();
    const DWORD attrs = GetFileAttributesW(to.c_str());
    if (allowOverwrite && attrs != INVALID_FILE_ATTRIBUTES) {
        if (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) {
            if (error)
                *error = QCoreApplication::translate("zetty", "目标路径不是普通文件，拒绝覆盖：%1").arg(targetPath);
            return false;
        }
        // Preserve the destination ACL. Never delete the original first.
        if (ReplaceFileW(to.c_str(), from.c_str(), nullptr, 0, nullptr, nullptr))
            return true;
    } else if (MoveFileExW(from.c_str(), to.c_str(), 0)) {
        return true; // No MOVEFILE_REPLACE_EXISTING, including for a raced target.
    }
    const DWORD code = GetLastError();
    if (error) {
        *error = code == ERROR_ALREADY_EXISTS || code == ERROR_FILE_EXISTS
            ? QCoreApplication::translate("zetty", "目标文件已存在")
            : QString::fromLocal8Bit(std::system_category().message(code).c_str());
    }
    return false;
#else
    if (!allowOverwrite) {
        if (error)
            *error = QCoreApplication::translate("zetty", "当前平台无法保证不覆盖提交");
        return false;
    }
    if (QFile::exists(targetPath) && !QFile::remove(targetPath)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法替换目标文件");
        return false;
    }
    if (QFile::rename(tempPath, targetPath))
        return true;
    if (error)
        *error = QCoreApplication::translate("zetty", "无法将临时文件移动到目标位置");
    return false;
#endif
}

} // namespace zetty
