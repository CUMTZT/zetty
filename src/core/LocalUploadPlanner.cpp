#include "core/LocalUploadPlanner.h"
#include <QCoreApplication>

#include "core/SftpPathUtils.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPair>
#include <QSet>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

namespace zetty {

bool LocalUploadPlanner::collectDirectory(const QString &localDirectory,
                                          const QString &remoteDirectory,
                                          Plan *plan, QString *error,
                                          const std::atomic<bool> *cancel)
{
    if (!plan)
        return false;
    const auto isCancelled = [cancel]() {
        return cancel && cancel->load(std::memory_order_relaxed);
    };
    const auto cancelError = [error]() {
        if (error)
            *error = QCoreApplication::translate("zetty", "本地目录扫描已取消");
        return false;
    };
    if (isCancelled())
        return cancelError();

    const QFileInfo rootInfo(localDirectory);
    if (rootInfo.isSymLink()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "不能上传符号链接目录：%1").arg(localDirectory);
        return false;
    }
    if (!rootInfo.isDir()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "本地路径不是目录：%1").arg(localDirectory);
        return false;
    }

    struct DirFrame {
        QString localPath;
        QString remotePath;
        int depth = 0;
    };
    QSet<QPair<quint64, quint64>> visitedDirs;
    QVector<DirFrame> stack;
    stack.append(DirFrame{localDirectory, remoteDirectory, 0});

    while (!stack.isEmpty()) {
        if (isCancelled())
            return cancelError();
        const DirFrame frame = stack.takeLast();
        if (frame.depth > kMaxDepth) {
            if (error) {
                *error = QCoreApplication::translate("zetty", "本地目录嵌套过深（超过 %1 层）")
                             .arg(kMaxDepth);
            }
            return false;
        }
#ifdef Q_OS_UNIX
        struct stat st {};
        const QByteArray native = QFile::encodeName(frame.localPath);
        if (::lstat(native.constData(), &st) != 0) {
            if (error)
                *error = QCoreApplication::translate("zetty", "无法读取本地目录：%1").arg(frame.localPath);
            return false;
        }
        if (S_ISLNK(st.st_mode)) {
            if (frame.depth == 0) {
                if (error) {
                    *error = QCoreApplication::translate("zetty", "不能上传符号链接目录：%1")
                                 .arg(frame.localPath);
                }
                return false;
            }
            ++plan->skipped;
            continue;
        }
        if (!S_ISDIR(st.st_mode)) {
            if (frame.depth == 0) {
                if (error) {
                    *error = QCoreApplication::translate("zetty", "本地路径不是目录：%1")
                                 .arg(frame.localPath);
                }
                return false;
            }
            ++plan->skipped;
            continue;
        }
        const auto key = qMakePair(static_cast<quint64>(st.st_dev),
                                   static_cast<quint64>(st.st_ino));
        if (visitedDirs.contains(key)) {
            // A bind mount or FUSE directory loop resolves to an inode that
            // was already visited; skipping it prevents an infinite walk.
            ++plan->skipped;
            continue;
        }
        visitedDirs.insert(key);
#endif
        const QFileInfo directoryInfo(frame.localPath);
        if (!directoryInfo.isReadable() || !directoryInfo.isExecutable()) {
            if (error)
                *error = QCoreApplication::translate("zetty", "无法读取本地目录：%1").arg(frame.localPath);
            return false;
        }
        if (plan->remoteDirectories.size() >= kMaxDirectories) {
            if (error) {
                *error = QCoreApplication::translate("zetty", "本地子目录数量超过上限（%1）")
                             .arg(kMaxDirectories);
            }
            return false;
        }
        plan->remoteDirectories.append(frame.remotePath);
        const QFileInfoList entries =
            QDir(frame.localPath).entryInfoList(
                QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                QDir::DirsFirst | QDir::Name | QDir::IgnoreCase);
        QVector<DirFrame> childDirs;
        for (const QFileInfo &entry : entries) {
            if (isCancelled())
                return cancelError();
            if (entry.isSymLink()) {
                ++plan->skipped;
                continue;
            }
            const QString remoteChild =
                joinRemotePath(frame.remotePath, entry.fileName());
            if (entry.isDir()) {
                if (plan->remoteDirectories.size() + stack.size() + childDirs.size()
                    >= kMaxDirectories) {
                    if (error) {
                        *error = QCoreApplication::translate("zetty", "本地子目录数量超过上限（%1）")
                                     .arg(kMaxDirectories);
                    }
                    return false;
                }
                childDirs.append(DirFrame{entry.absoluteFilePath(), remoteChild,
                                          frame.depth + 1});
            } else if (entry.isFile()) {
                if (plan->files.size() >= kMaxFiles) {
                    if (error) {
                        *error = QCoreApplication::translate("zetty", "本地文件数量超过上限（%1）")
                                     .arg(kMaxFiles);
                    }
                    return false;
                }
                FileItem file;
                file.localPath = entry.absoluteFilePath();
                file.remotePath = remoteChild;
                plan->files.append(file);
            } else {
                ++plan->skipped;
            }
        }
        for (int i = childDirs.size() - 1; i >= 0; --i)
            stack.append(childDirs.at(i));
    }
    return true;
}

void LocalUploadPlanner::start(Plan plan)
{
    clear();
    active_ = true;
    hasDirectories_ = !plan.remoteDirectories.isEmpty();
    pendingDirs_.assign(plan.remoteDirectories);
    files_ = std::move(plan.files);
    skipped_ = plan.skipped;
}

void LocalUploadPlanner::clear()
{
    active_ = false;
    cancelRequested_ = false;
    hasDirectories_ = false;
    pendingDirs_.clear();
    files_.clear();
    skipped_ = 0;
}

QString LocalUploadPlanner::takeNextDirectory()
{
    if (!active_ || pendingDirs_.isEmpty())
        return QString();
    return pendingDirs_.takeNext();
}

} // namespace zetty
