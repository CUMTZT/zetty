#include "core/QtCompat.h"
#include "core/SftpCopyJob.h"
#include "core/SftpPathUtils.h"
#include "ui/SftpPanel.h"
#include "ui/SftpPanelInternal.h"

#include "ui/IconButton.h"
#include "ui/IconPainter.h"
#include "ui/LocalFileDrop.h"
#include "ui/SftpEntryViewProxy.h"
#include "ui/SftpEditManager.h"
#include "ui/SftpTransferQueueDialog.h"
#include "ui/Theme.h"
#include "ui/ZDialog.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <QShortcut>
#include <QSignalBlocker>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QTimer>
#include <QTreeView>
#include <QVBoxLayout>
#include <QVariant>

#include <algorithm>
#include <memory>
#include <utility>

namespace zetty {

using namespace sftp_panel;

void SftpPanel::copyEntries(const QList<EntrySelection> &entries)
{
    if (entries.isEmpty())
        return;
    clipboardEntries_ = entries;
    const QString pasteShortcut =
        QKeySequence(QKeySequence::Paste).toString(QKeySequence::NativeText);
    setStatus(QCoreApplication::translate("zetty", "已复制 %1 项，%2 粘贴")
                  .arg(entries.size())
                  .arg(pasteShortcut));
}

void SftpPanel::copyRemotePaths(const QStringList &paths)
{
    if (paths.isEmpty())
        return;
    QClipboard *clipboard = QApplication::clipboard();
    if (!clipboard)
        return;
    clipboard->setText(paths.join(QLatin1Char('\n')));
    setStatus(paths.size() > 1
                  ? QCoreApplication::translate("zetty", "已复制 %1 个路径").arg(paths.size())
                  : QCoreApplication::translate("zetty", "已复制路径"));
}

void SftpPanel::copySelectedEntries()
{
    if (!canOperate())
        return;
    copyEntries(selectedEntries());
}

void SftpPanel::pasteClipboard()
{
    if (!canOperate() || clipboardEntries_.isEmpty())
        return;
    if (searchEngine_.isActive()) {
        ZDialog::information(
            this, QCoreApplication::translate("zetty", "复制"),
            QCoreApplication::translate("zetty", "当前显示为搜索结果，请先返回目录后再粘贴。"));
        return;
    }

    QSet<QString> usedNames;
    if (currentEntries_) {
        for (const SftpEntry &entry : *currentEntries_)
            usedNames.insert(entry.name);
    }

    QVector<SftpCopyJob::Source> sources;
    int skipped = 0;
    for (const EntrySelection &entry : clipboardEntries_) {
        if (entry.isSymlink || entry.remotePath.isEmpty() || entry.name.isEmpty()) {
            ++skipped;
            continue;
        }
        if (entry.directory) {
            const QString prefix = entry.remotePath.endsWith(QLatin1Char('/'))
                ? entry.remotePath
                : entry.remotePath + QLatin1Char('/');
            if (currentPath_ == entry.remotePath || currentPath_.startsWith(prefix)) {
                showError(QCoreApplication::translate("zetty", "复制"),
                          QCoreApplication::translate("zetty", "不能把目录复制到自身或子目录：\n%1")
                              .arg(entry.remotePath));
                return;
            }
        }
        SftpCopyJob::Source source;
        source.remotePath = entry.remotePath;
        source.targetPath = joinRemotePath(
            currentPath_,
            SftpCopyJob::availableCopyName(entry.name, entry.directory, &usedNames));
        source.directory = entry.directory;
        source.size = clampRemoteSize(entry.size);
        sources.append(source);
    }
    if (sources.isEmpty()) {
        ZDialog::information(
            this, QCoreApplication::translate("zetty", "复制"),
            skipped > 0
                ? QCoreApplication::translate("zetty", "所选项目均为符号链接或特殊文件，暂不支持复制。")
                : QCoreApplication::translate("zetty", "所选项目中没有可复制的普通文件或目录。"));
        return;
    }

    startCopyJob(sources, skipped);
}

void SftpPanel::startCopyJob(const QVector<SftpCopyJob::Source> &sources, int skipped)
{
    if (!client_ || sources.isEmpty() || operation_.hasActiveWork() || !canOperate())
        return;
    auto *job = new SftpCopyJob(client_, sources, skipped, this);
    if (!operation_.beginWork(
            SftpCopyWork{static_cast<int>(sources.size()), job})) {
        job->deleteLater();
        return;
    }
    connect(job, &SftpCopyJob::statusChanged, this,
            [this](const QString &status) { setStatus(status); });
    connect(job, &SftpCopyJob::progress, this,
            [this](const QString &name, qint64 done, qint64 total) {
                if (total > 0) {
                    const qint64 bounded = qBound<qint64>(0, done, total);
                    const int percent = static_cast<int>(100.0 * bounded / total);
                    progressBar_->setRange(0, 100);
                    progressBar_->setValue(percent);
                    QString label = QCoreApplication::translate("zetty", "正在复制");
                    if (!name.isEmpty())
                        label += QLatin1Char(' ') + name;
                    setStatus(QStringLiteral("%1 · %2% · %3 / %4")
                                  .arg(label, QString::number(percent),
                                       formatSize(static_cast<quint64>(qMax<qint64>(0, done))),
                                       formatSize(static_cast<quint64>(total))));
                } else {
                    progressBar_->setRange(0, 0);
                    setStatus(name.isEmpty() ? QCoreApplication::translate("zetty", "正在复制")
                                             : QCoreApplication::translate("zetty", "正在复制 %1").arg(name));
                }
            });
    connect(job, &SftpCopyJob::finished, this,
            [this, job, sources](bool success, const QString &message, int skippedCount) {
                if (SftpCopyWork *copyWork = operation_.workAs<SftpCopyWork>();
                    copyWork && copyWork->job == job) {
                    operation_.finishWork();
                    job->deleteLater();
                }
                progressBar_->hide();
                cancelButton_->hide();
                setBusy(false);
                if (!success) {
                    setStatus(QCoreApplication::translate("zetty", "复制失败"), true);
                    QPointer<SftpPanel> guard(this);
                    if (!message.contains(QCoreApplication::translate("zetty", "未能自动清理"))
                        && canOperate()) {
                        const bool retry = ZDialog::confirm(
                            this, QCoreApplication::translate("zetty", "复制失败"),
                            message + QCoreApplication::translate("zetty", "\n\n是否重试复制？"),
                            QCoreApplication::translate("zetty", "重试"));
                        if (!guard)
                            return;
                        if (retry) {
                            if (guard->canOperate())
                                guard->startCopyJob(sources, skippedCount);
                            else
                                guard->showError(QCoreApplication::translate("zetty", "复制"), message);
                            return;
                        }
                    } else {
                        showError(QCoreApplication::translate("zetty", "复制"), message);
                    }
                    return;
                }
                pendingNavigationStatus_ = message;
                if (!currentPath_.isEmpty())
                    navigate(currentPath_);
                else
                    setStatus(message);
            });
    connect(job, &SftpCopyJob::canceled, this,
            [this, job](const QString &message, int skippedCount) {
                Q_UNUSED(skippedCount);
                if (SftpCopyWork *copyWork = operation_.workAs<SftpCopyWork>();
                    copyWork && copyWork->job == job) {
                    operation_.finishWork();
                    job->deleteLater();
                }
                progressBar_->hide();
                cancelButton_->hide();
                setBusy(false);
                setStatus(QCoreApplication::translate("zetty", "复制已取消"));
                if (message.contains(QCoreApplication::translate("zetty", "未能自动清理")))
                    showError(QCoreApplication::translate("zetty", "取消复制"), message);
            });

    progressBar_->setRange(0, 0);
    progressBar_->show();
    setBusy(true);
    setStatus(QCoreApplication::translate("zetty", "正在复制…"));
    cancelButton_->setEnabled(true);
    cancelButton_->show();
    job->start();
}


void SftpPanel::deleteItems(QList<EntrySelection> entries)
{
    if (!canOperate() || entries.isEmpty())
        return;
    const bool hasDirectory =
        std::any_of(entries.cbegin(), entries.cend(),
                    [](const EntrySelection &entry) {
                        return entry.directory && !entry.isSymlink;
                    });
    if (hasDirectory) {
        startDeleteScan(entries);
        return;
    }
    QPointer<SftpPanel> guard(this);
    if (!confirmDeleteEntries(entries, 0) || !guard || !canOperate())
        return;
    QStringList files;
    files.reserve(entries.size());
    for (const EntrySelection &entry : entries)
        files.append(entry.remotePath);
    beginDeletePlan(files, QStringList(), entries.size(), entries.size() > 1);
}

void SftpPanel::startDeleteScan(const QList<EntrySelection> &entries)
{
    clearDeleteScanState();
    SftpDeleteWork *deleteWork = operation_.beginWork(SftpDeleteWork{});
    if (!deleteWork)
        return;
    deleteWork->phase = SftpDeleteWork::Phase::Scanning;
    deleteRequestedEntries_ = entries;
    QVector<SftpDeleteScan::Seed> seeds;
    seeds.reserve(entries.size());
    for (const EntrySelection &entry : entries) {
        seeds.append(SftpDeleteScan::Seed{
            entry.remotePath, entry.directory, entry.isSymlink});
    }
    deleteScan_.start(seeds);
    setBusy(true);
    progressBar_->setRange(0, 0);
    progressBar_->show();
    setStatus(QCoreApplication::translate("zetty", "正在检查目录…"));
    requestNextDeleteScanDirectory();
}

void SftpPanel::requestNextDeleteScanDirectory()
{
    if (!deleteScan_.isActive())
        return;
    const QString nextDir = deleteScan_.takeNextDirectory();
    if (nextDir.isEmpty()) {
        finishDeleteScan();
        return;
    }
    SftpDeleteWork *deleteWork = operation_.workAs<SftpDeleteWork>();
    if (!deleteWork)
        return;
    setStatus(QCoreApplication::translate("zetty", "正在检查目录…"));
    deleteWork->scanRequestId = client_->listDirectory(nextDir, false);
}

void SftpPanel::handleDeleteDirectoryListing(
    const QString &path, const QVector<SftpEntry> &entries, const QString &error)
{
    if (!deleteScan_.isActive())
        return;
    if (!error.isEmpty()) {
        clearDeleteScanState();
        progressBar_->hide();
        setBusy(false);
        setStatus(QCoreApplication::translate("zetty", "检查目录失败"), true);
        showError(QCoreApplication::translate("zetty", "删除"),
                  QCoreApplication::translate("zetty", "无法读取目录 %1：\n%2").arg(path, error));
        return;
    }
    if (!deleteScan_.processListing(path, entries)) {
        clearDeleteScanState();
        progressBar_->hide();
        setBusy(false);
        setStatus(QCoreApplication::translate("zetty", "检查目录失败"), true);
        showError(QCoreApplication::translate("zetty", "删除"),
                  QCoreApplication::translate("zetty", "待删除项目数量超过上限（%1）。")
                      .arg(SftpDeleteScan::kMaxEntries));
        return;
    }
    requestNextDeleteScanDirectory();
}

void SftpPanel::finishDeleteScan()
{
    if (!deleteScan_.isActive())
        return;
    const QList<EntrySelection> entries = deleteRequestedEntries_;
    const QStringList files = deleteScan_.files();
    const QStringList directories = deleteScan_.directories();
    const int nonEmptyDirectories = deleteScan_.nonEmptyTopLevelDirCount();
    clearDeleteScanState();
    QPointer<SftpPanel> guard(this);
    const bool confirmed = confirmDeleteEntries(entries, nonEmptyDirectories);
    if (!guard)
        return;
    if (!confirmed || !guard->operation_.isConnected() || guard->closedByUser_ || guard->shutdownRequested_) {
        if (guard->progressBar_)
            guard->progressBar_->hide();
        if (guard->operation_.isConnected() && !guard->closedByUser_ && !guard->shutdownRequested_) {
            guard->setBusy(false);
            guard->setStatus(QCoreApplication::translate("zetty", "已取消"));
        }
        return;
    }
    guard->setStatus(QCoreApplication::translate("zetty", "正在删除…"));
    guard->beginDeletePlan(files, directories, entries.size(), true);
}

void SftpPanel::clearDeleteScanState()
{
    deleteScan_.clear();
    if (SftpDeleteWork *deleteWork = operation_.workAs<SftpDeleteWork>();
        deleteWork && deleteWork->phase == SftpDeleteWork::Phase::Scanning) {
        operation_.finishWork();
    }
    deleteRequestedEntries_.clear();
}

bool SftpPanel::confirmDeleteEntries(const QList<EntrySelection> &entries,
                                     int nonEmptyDirectories)
{
    if (entries.isEmpty())
        return false;
    QString question;
    if (entries.size() == 1) {
        const EntrySelection &entry = entries.first();
        if (entry.isSymlink) {
            question = QCoreApplication::translate("zetty", "删除链接 %1？（不会删除链接目标）")
                           .arg(entry.remotePath);
        } else if (entry.directory) {
            question = QCoreApplication::translate("zetty", "删除目录 %1？").arg(entry.remotePath);
            if (nonEmptyDirectories > 0) {
                question += QCoreApplication::translate("zetty", "\n\n目录非空，将递归删除其中全部内容，且无法恢复。");
            }
        } else {
            question = QCoreApplication::translate("zetty", "删除文件 %1？").arg(entry.remotePath);
        }
    } else {
        QStringList paths;
        for (const EntrySelection &entry : entries)
            paths.append(entry.remotePath);
        question = QCoreApplication::translate("zetty", "删除所选的 %1 个项目？\n\n%2")
                       .arg(entries.size())
                       .arg(limitedNameList(paths));
        if (nonEmptyDirectories > 0) {
            question += QCoreApplication::translate("zetty", "\n\n其中 %1 个目录非空，将递归删除其全部内容，且无法恢复。")
                            .arg(nonEmptyDirectories);
        }
    }
    return ZDialog::confirm(this, QCoreApplication::translate("zetty", "删除"), question,
                            QCoreApplication::translate("zetty", "删除"));
}

void SftpPanel::beginDeletePlan(const QStringList &files, QStringList directories,
                                int selectedCount, bool showProgress)
{
    QPointer<SftpPanel> guard(this);
    SftpDeleteWork *deleteWork = operation_.beginWork(SftpDeleteWork{});
    if (!deleteWork) {
        if (progressBar_)
            progressBar_->hide();
        setBusy(false);
        return;
    }
    setBusy(true);
    if (showProgress) {
        progressBar_->setRange(0, 0);
        progressBar_->show();
        setStatus(QCoreApplication::translate("zetty", "正在删除…"));
    } else {
        progressBar_->hide();
    }
    deleteWork->phase = SftpDeleteWork::Phase::Batch;
    deleteWork->setupComplete = false;
    deleteWork->remaining = files.size() + directories.size();
    deleteWork->totalCount = selectedCount;
    deleteWork->errors.clear();
    deleteWork->requestIds.clear();
    std::sort(directories.begin(), directories.end(),
              [](const QString &a, const QString &b) {
                  const int depthA = a.count(QLatin1Char('/'));
                  const int depthB = b.count(QLatin1Char('/'));
                  if (depthA != depthB)
                      return depthA > depthB;
                  return a > b;
              });
    for (const QString &file : files) {
        if (!guard || !guard->client_)
            return;
        const SftpRequestId requestId = guard->client_->removeFile(file);
        if (!guard || guard->closedByUser_ || guard->shutdownRequested_
            || guard->operation_.isClosed()) {
            return;
        }
        SftpDeleteWork *activeDelete =
            guard->operation_.workAs<SftpDeleteWork>();
        if (!activeDelete)
            return;
        if (requestId != kInvalidSftpRequestId)
            activeDelete->requestIds.insert(requestId);
    }
    for (const QString &directory : directories) {
        if (!guard || !guard->client_)
            return;
        const SftpRequestId requestId = guard->client_->removeDirectory(directory);
        if (!guard || guard->closedByUser_ || guard->shutdownRequested_
            || guard->operation_.isClosed()) {
            return;
        }
        SftpDeleteWork *activeDelete =
            guard->operation_.workAs<SftpDeleteWork>();
        if (!activeDelete)
            return;
        if (requestId != kInvalidSftpRequestId)
            activeDelete->requestIds.insert(requestId);
    }
    if (!guard)
        return;
    SftpDeleteWork *activeDelete = operation_.workAs<SftpDeleteWork>();
    if (!activeDelete)
        return;
    activeDelete->setupComplete = true;
    if (activeDelete->remaining == 0)
        finishDeleteBatch();
}

void SftpPanel::finishDeleteBatch()
{
    SftpDeleteWork *deleteWork = operation_.workAs<SftpDeleteWork>();
    if (!deleteWork || deleteWork->phase != SftpDeleteWork::Phase::Batch)
        return;
    const int total = deleteWork->totalCount;
    const QStringList errors = deleteWork->errors;
    operation_.finishWork();
    progressBar_->hide();
    setBusy(false);
    if (!errors.isEmpty()) {
        setStatus(QCoreApplication::translate("zetty", "部分删除失败"), true);
    } else if (total > 1) {
        setStatus(QCoreApplication::translate("zetty", "已删除 %1 项").arg(total));
    } else {
        setStatus(QCoreApplication::translate("zetty", "已删除"));
    }
    QPointer<SftpPanel> guard(this);
    if (!errors.isEmpty()) {
        showError(QCoreApplication::translate("zetty", "删除失败"),
                  QCoreApplication::translate("zetty", "以下项目删除失败：\n%1")
                      .arg(limitedNameList(errors, 8)));
    }
    if (guard)
        navigate(currentPath_);
}

void SftpPanel::changePermissions(const QList<EntrySelection> &entries)
{
    if (!canOperate() || searchEngine_.isActive() || renamingIndex_.isValid() || creatingEntry_)
        return;

    QList<EntrySelection> targets;
    int skippedSymlinks = 0;
    for (const EntrySelection &entry : entries) {
        if (entry.remotePath.isEmpty())
            continue;
        if (entry.isSymlink) {
            ++skippedSymlinks;
            continue;
        }
        targets.append(entry);
    }
    if (targets.isEmpty()) {
        if (!entries.isEmpty()) {
            ZDialog::information(
                this, QCoreApplication::translate("zetty", "修改权限"),
                QCoreApplication::translate("zetty", "符号链接不支持修改权限，未修改链接目标。"));
        }
        return;
    }

    const quint32 commonMode = targets.first().permissions & 07777;
    bool sameMode = true;
    for (const EntrySelection &entry : targets) {
        if ((entry.permissions & 07777) != commonMode) {
            sameMode = false;
            break;
        }
    }
    const QString commonModeText =
        QString::number(commonMode, 8).rightJustified(4, QLatin1Char('0'));
    QStringList paths;
    paths.reserve(targets.size());
    for (const EntrySelection &entry : targets)
        paths.append(entry.remotePath);

    ZDialog dialog(QCoreApplication::translate("zetty", "修改权限"));
    dialog.setCenterAnchor(this);
    dialog.setFixedWidth(430);

    auto *pathLabel = new QLabel(&dialog);
    pathLabel->setTextFormat(Qt::PlainText);
    pathLabel->setWordWrap(true);
    pathLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    pathLabel->setProperty("role", "hint");
    if (targets.size() == 1) {
        pathLabel->setText(targets.first().remotePath);
    } else {
        pathLabel->setText(QCoreApplication::translate("zetty", "将修改 %1 个项目：\n%2")
                               .arg(targets.size())
                               .arg(limitedNameList(paths, 8)));
    }

    auto *modeEdit = new QLineEdit(&dialog);
    modeEdit->setObjectName(QStringLiteral("sftpPermissionsEdit"));
    modeEdit->setMaxLength(4);
    modeEdit->setPlaceholderText(QCoreApplication::translate("zetty", "例如 644 或 0755"));
    if (sameMode)
        modeEdit->setText(commonModeText);
    modeEdit->selectAll();

    QString hintText = QCoreApplication::translate("zetty",
        "使用 3–4 位八进制数字，例如 644、0755 或 1777。");
    if (targets.size() == 1) {
        hintText += QCoreApplication::translate("zetty", "当前权限：%1 (%2)")
                        .arg(commonModeText, modeString(targets.first().permissions));
    } else if (sameMode) {
        hintText += QCoreApplication::translate("zetty", "所选项目当前权限相同：%1").arg(commonModeText);
    } else {
        hintText += QCoreApplication::translate("zetty", "所选项目当前权限不同，将统一设置为输入值。");
    }
    if (skippedSymlinks > 0) {
        hintText += QCoreApplication::translate("zetty", "\n已跳过 %1 个符号链接，不会修改链接目标。")
                        .arg(skippedSymlinks);
    }
    auto *hint = new QLabel(hintText, &dialog);
    hint->setProperty("role", "hint");
    hint->setWordWrap(true);

    auto *error = new QLabel(&dialog);
    error->setWordWrap(true);
    error->setStyleSheet(QStringLiteral("color: %1;").arg(theme().danger.name()));
    error->hide();

    dialog.bodyLayout()->addWidget(pathLabel);
    dialog.bodyLayout()->addWidget(modeEdit);
    dialog.bodyLayout()->addWidget(hint);
    dialog.bodyLayout()->addWidget(error);

    auto *cancel = new QPushButton(QCoreApplication::translate("zetty", "取消"), &dialog);
    cancel->setProperty("role", "small");
    cancel->setAutoDefault(false);
    auto *modify = new QPushButton(QCoreApplication::translate("zetty", "修改"), &dialog);
    modify->setProperty("role", "primarySmall");
    modify->setDefault(true);
    dialog.footerLayout()->addStretch(1);
    dialog.footerLayout()->addWidget(cancel);
    dialog.footerLayout()->addWidget(modify);

    quint32 selectedMode = 0;
    bool acceptedMode = false;
    auto submit = [&]() {
        const QString text = modeEdit->text().trimmed();
        static const QRegularExpression octalMode(QStringLiteral("^[0-7]{3,4}$"));
        bool ok = false;
        const uint value = octalMode.match(text).hasMatch() ? text.toUInt(&ok, 8) : 0;
        if (!ok || value > 07777) {
            error->setText(QCoreApplication::translate("zetty", "请输入 3–4 位八进制权限，例如 644 或 0755。"));
            error->show();
            modeEdit->setFocus();
            return;
        }
        selectedMode = static_cast<quint32>(value);
        acceptedMode = true;
        dialog.accept();
    };
    connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);
    connect(modify, &QPushButton::clicked, &dialog, submit);
    connect(modeEdit, &QLineEdit::returnPressed, &dialog, submit);
    connect(modeEdit, &QLineEdit::textChanged, &dialog, [error]() { error->hide(); });

    modeEdit->setFocus();
    QPointer<SftpPanel> guard(this);
    if (dialog.exec() != QDialog::Accepted || !acceptedMode || !guard || !canOperate())
        return;

    SftpPermissionWork *permission = operation_.beginWork(SftpPermissionWork{});
    if (!permission)
        return;
    permission->remaining = targets.size();
    permission->totalCount = targets.size();
    permission->skippedSymlinks = skippedSymlinks;
    permission->failedCount = 0;
    permission->errors.clear();
    permission->requestIds.clear();
    permission->setupComplete = false;
    setBusy(true);
    progressBar_->hide();
    setStatus(targets.size() > 1
                  ? QCoreApplication::translate("zetty", "正在修改 %1 项权限…").arg(targets.size())
                  : QCoreApplication::translate("zetty", "正在修改权限…"));
    for (const EntrySelection &target : targets) {
        if (!guard)
            return;
        const SftpRequestId requestId =
            guard->client_->chmodPath(target.remotePath, selectedMode);
        if (!guard || guard->closedByUser_ || guard->shutdownRequested_
            || guard->operation_.isClosed()) {
            return;
        }
        SftpPermissionWork *activePermission =
            guard->operation_.workAs<SftpPermissionWork>();
        if (!activePermission)
            return;
        if (requestId != kInvalidSftpRequestId)
            activePermission->requestIds.insert(requestId);
    }
    if (SftpPermissionWork *activePermission =
            operation_.workAs<SftpPermissionWork>()) {
        activePermission->setupComplete = true;
        if (activePermission->remaining == 0)
            finishPermissionBatch();
    }
}

void SftpPanel::finishPermissionBatch()
{
    SftpPermissionWork *permission = operation_.workAs<SftpPermissionWork>();
    if (!permission)
        return;
    const int total = permission->totalCount;
    const int skipped = permission->skippedSymlinks;
    const int failedCount = permission->failedCount;
    const QStringList errors = permission->errors;
    const int succeeded = qMax(0, total - failedCount);
    operation_.finishWork();

    const bool failed = failedCount > 0;
    QString status;
    if (failed) {
        status = succeeded > 0 ? QCoreApplication::translate("zetty", "部分权限修改失败")
                               : QCoreApplication::translate("zetty", "修改权限失败");
    } else if (total > 1) {
        status = QCoreApplication::translate("zetty", "已修改 %1 项权限").arg(total);
    } else {
        status = QCoreApplication::translate("zetty", "权限已修改");
    }
    if (skipped > 0)
        status += QCoreApplication::translate("zetty", "（跳过 %1 个符号链接）").arg(skipped);

    setBusy(false);
    setStatus(status, failed);
    QPointer<SftpPanel> guard(this);
    if (failed) {
        QString message;
        if (succeeded > 0) {
            message =
                QCoreApplication::translate("zetty", "已成功修改 %1 项，以下项目修改失败：\n%2")
                    .arg(succeeded)
                    .arg(limitedNameList(errors, 8));
        } else {
            message = QCoreApplication::translate("zetty", "以下项目修改失败：\n%1")
                          .arg(limitedNameList(errors, 8));
        }
        if (skipped > 0) {
            message += QCoreApplication::translate("zetty", "\n\n已跳过 %1 个符号链接，未修改链接目标。")
                           .arg(skipped);
        }
        showError(QCoreApplication::translate("zetty", "修改权限失败"), message);
    }
    if (!guard)
        return;
    guard->pendingNavigationStatus_ = status;
    guard->navigate(guard->currentPath_);
}

void SftpPanel::clearRenameState()
{
    renamingIndex_ = QPersistentModelIndex();
    if (entryProxy_)
        entryProxy_->setEditableSourceRow(-1);
    renamingSourcePath_.clear();
    renamingOriginalName_.clear();
    creatingEntry_ = false;
    creatingFile_ = false;
}

void SftpPanel::renameItem(EntrySelection entry)
{
    if (!canOperate() || searchEngine_.isActive() || !tree_ || !entryModel_)
        return;
    const int sourceRow = entryModel_->rowForRemotePath(entry.remotePath);
    if (sourceRow < 0)
        return;
    clearRenameState();
    renamingIndex_ = entryModel_->index(sourceRow, SftpEntryModel::NameColumn);
    renamingSourcePath_ = entry.remotePath;
    renamingOriginalName_ = entry.name;
    creatingEntry_ = false;
    creatingFile_ = false;
    beginInlineEdit(sourceRow);
}

void SftpPanel::beginInlineEdit(int sourceRow)
{
    if (!tree_ || !entryModel_ || !entryProxy_ || shutdownRequested_ || closedByUser_
        || sourceRow < 0 || sourceRow >= entryModel_->rowCount()) {
        return;
    }
    if (activeInlineEditor_) {
        activeInlineEditor_->disconnect(this);
        activeInlineEditor_.clear();
    }
    const QModelIndex viewIndex = viewIndexForSourceRow(sourceRow, 0);
    if (!viewIndex.isValid())
        return;
    if (QItemSelectionModel *selection = tree_->selectionModel()) {
        selection->select(
            viewIndex,
            QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    }
    tree_->setCurrentIndex(viewIndex);
    tree_->scrollTo(viewIndex);
    tree_->setFocus(Qt::OtherFocusReason);
    entryProxy_->setEditableSourceRow(sourceRow);
    tree_->edit(viewIndex);
    const QPersistentModelIndex expectedIndex = renamingIndex_;
    QPointer<SftpPanel> self(this);
    QTimer::singleShot(0, tree_, [self, expectedIndex]() {
        if (!self || self->shutdownRequested_ || !self->tree_
            || !self->renamingIndex_.isValid()
            || self->renamingIndex_ != expectedIndex) {
            return;
        }
        QLineEdit *editor = nullptr;
        for (QLineEdit *candidate : self->tree_->findChildren<QLineEdit *>()) {
            if (candidate->isVisible()) {
                editor = candidate;
                break;
            }
        }
        if (!editor)
            editor = self->tree_->findChild<QLineEdit *>();
        if (!editor)
            return;
        self->activeInlineEditor_ = editor;
        editor->selectAll();
        QPointer<SftpPanel> guard(self);
        connect(editor, &QObject::destroyed, self, [guard, expectedIndex, editor]() {
            if (!guard || guard->shutdownRequested_ || !guard->tree_)
                return;
            if (guard->activeInlineEditor_.data() == editor)
                guard->activeInlineEditor_.clear();
            if (!guard->renamingIndex_.isValid()
                || guard->renamingIndex_ != expectedIndex) {
                return;
            }
            if (guard->creatingEntry_) {
                guard->removeNewEntryPlaceholder();
                return;
            }
            guard->clearRenameState();
        });
    });
}

void SftpPanel::commitInlineRename(int sourceRow, const QString &editedName)
{
    if (shutdownRequested_ || closedByUser_ || !canOperate() || !tree_ || !entryModel_
        || !renamingIndex_.isValid() || sourceRow != renamingIndex_.row()) {
        return;
    }
    const bool creatingPlaceholder = creatingEntry_;
    const bool creatingFile = creatingFile_;
    const QString sourcePath = renamingSourcePath_;
    const QString originalName = renamingOriginalName_;
    const QString newName = editedName.trimmed();

    auto revertAndFinish = [&]() {
        if (creatingPlaceholder) {
            removeNewEntryPlaceholder();
            return;
        }
        entryModel_->setDisplayName(sourceRow, originalName);
        clearRenameState();
    };

    if (newName.isEmpty() || (!creatingPlaceholder && newName == originalName)) {
        revertAndFinish();
        return;
    }
    QString validationError;
    if (newName.contains(QLatin1Char('/')) || newName == QLatin1String(".")
        || newName == QLatin1String("..")) {
        validationError = QCoreApplication::translate("zetty", "名称不能包含 /，也不能是 . 或 ..");
    } else if (currentDirectoryHasEntry(newName, originalName)) {
        validationError = QCoreApplication::translate("zetty", "目标名称已存在，未覆盖。");
    }
    if (!validationError.isEmpty()) {
        if (creatingPlaceholder)
            removeNewEntryPlaceholder();
        else
            revertAndFinish();
        const QString title = creatingFile
            ? QCoreApplication::translate("zetty", "新建文件")
            : (creatingPlaceholder ? QCoreApplication::translate("zetty", "新建目录")
                                   : QCoreApplication::translate("zetty", "重命名"));
        QTimer::singleShot(0, this, [this, title, validationError]() {
            showError(title, validationError);
        });
        return;
    }
    entryModel_->setDisplayName(sourceRow, newName);
    clearRenameState();
    if (creatingPlaceholder) {
        const QString targetPath = joinRemotePath(currentPath_, newName);
        if (targetPath.isEmpty())
            return;
        if (creatingFile) {
            removeNewEntryPlaceholder();
            startNewFileUpload(targetPath, newName);
            return;
        }
        SftpFileOperationWork *fileOperation = operation_.beginWork(
            SftpFileOperationWork{QStringLiteral("mkdir"), targetPath,
                                  kInvalidSftpRequestId});
        if (!fileOperation)
            return;
        setBusy(true);
        progressBar_->hide();
        fileOperation->requestId = client_->createDirectory(targetPath);
        return;
    }
    const QString targetPath = joinRemotePath(parentRemotePath(sourcePath), newName);
    if (targetPath == sourcePath)
        return;
    SftpFileOperationWork *fileOperation = operation_.beginWork(
        SftpFileOperationWork{QStringLiteral("rename"), sourcePath,
                              kInvalidSftpRequestId});
    if (!fileOperation)
        return;
    setBusy(true);
    progressBar_->hide();
    fileOperation->requestId = client_->renamePath(sourcePath, targetPath);
}

void SftpPanel::removeNewEntryPlaceholder()
{
    if (entryModel_) {
        const int row = entryModel_->findNewEntryRow();
        if (row >= 0)
            entryModel_->removeEntryRow(row);
    }
    clearRenameState();
}

void SftpPanel::createDirectory()
{
    if (!canOperate() || !tree_ || !entryModel_)
        return;
    if (searchEngine_.isActive()) {
        ZDialog::information(
            this, QCoreApplication::translate("zetty", "新建目录"),
            QCoreApplication::translate("zetty", "当前显示为搜索结果，请先点击“返回目录”后再新建目录。"));
        return;
    }
    if (renamingIndex_.isValid())
        return;

    auto nameExists = [this](const QString &name) {
        return currentDirectoryHasEntry(name);
    };
    const QString baseName = QCoreApplication::translate("zetty", "新建目录");
    QString name = baseName;
    int suffix = 2;
    while (nameExists(name))
        name = QStringLiteral("%1 %2").arg(baseName).arg(suffix++);

    int insertIndex = 0;
    if (entryModel_->rowCount() > 0
        && entryModel_->rowAt(0).kind == SftpEntryRow::Kind::Parent) {
        insertIndex = 1;
    }
    entryModel_->insertEntryRow(insertIndex, SftpEntryRow::placeholderRow(name, true));
    renamingIndex_ = entryModel_->index(insertIndex, SftpEntryModel::NameColumn);
    renamingSourcePath_.clear();
    renamingOriginalName_ = name;
    creatingEntry_ = true;
    creatingFile_ = false;
    beginInlineEdit(insertIndex);
}

void SftpPanel::createFile()
{
    if (!canOperate() || !tree_ || !entryModel_)
        return;
    if (searchEngine_.isActive()) {
        ZDialog::information(
            this, QCoreApplication::translate("zetty", "新建文件"),
            QCoreApplication::translate("zetty", "当前显示为搜索结果，请先点击“返回目录”后再新建文件。"));
        return;
    }
    if (renamingIndex_.isValid())
        return;

    auto nameExists = [this](const QString &name) {
        return currentDirectoryHasEntry(name);
    };
    const QString baseName = QCoreApplication::translate("zetty", "新建文件");
    QString name = baseName;
    int suffix = 2;
    while (nameExists(name))
        name = QStringLiteral("%1 %2").arg(baseName).arg(suffix++);

    int insertIndex = 0;
    if (entryModel_->rowCount() > 0
        && entryModel_->rowAt(0).kind == SftpEntryRow::Kind::Parent) {
        insertIndex = 1;
    }
    entryModel_->insertEntryRow(insertIndex, SftpEntryRow::placeholderRow(name, false));
    renamingIndex_ = entryModel_->index(insertIndex, SftpEntryModel::NameColumn);
    renamingSourcePath_.clear();
    renamingOriginalName_ = name;
    creatingEntry_ = true;
    creatingFile_ = true;
    beginInlineEdit(insertIndex);
}

void SftpPanel::startNewFileUpload(const QString &remotePath, const QString &fileName)
{
    if (!newFileTempDir_) {
        newFileTempDir_ = std::make_unique<QTemporaryDir>();
        if (!newFileTempDir_->isValid()) {
            newFileTempDir_.reset();
            setStatus(QCoreApplication::translate("zetty", "新建文件失败"), true);
            showError(QCoreApplication::translate("zetty", "新建文件"),
                      QCoreApplication::translate("zetty", "无法创建本地临时目录。"));
            return;
        }
    }
    const QString directory =
        QDir(newFileTempDir_->path()).filePath(QString::number(++newFileCounter_));
    if (!QDir().mkpath(directory)) {
        setStatus(QCoreApplication::translate("zetty", "新建文件失败"), true);
        showError(QCoreApplication::translate("zetty", "新建文件"),
                  QCoreApplication::translate("zetty", "无法创建本地临时文件。"));
        return;
    }
    const QString localPath = QDir(directory).filePath(fileName);
    QFile file(localPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        setStatus(QCoreApplication::translate("zetty", "新建文件失败"), true);
        showError(QCoreApplication::translate("zetty", "新建文件"),
                  QCoreApplication::translate("zetty", "无法创建本地临时文件：%1").arg(file.errorString()));
        return;
    }
    file.close();
    QFile::setPermissions(localPath,
                          QFileDevice::ReadOwner | QFileDevice::WriteOwner
                              | QFileDevice::ReadGroup | QFileDevice::ReadOther);

    TransferTask task;
    task.upload = true;
    task.localPath = localPath;
    task.remotePath = remotePath;
    submitTransferBatch({task}, QCoreApplication::translate("zetty", "正在创建文件…"), true,
                        QCoreApplication::translate("zetty", "文件已创建"));
}

void SftpPanel::beginPathEdit(bool moving, const QString &sourcePath,
                              bool sourceIsDirectory)
{
    if (!pathEditBar_ || !pathEdit_ || !canOperate())
        return;
    if (moving && (searchEngine_.isActive() || sourcePath.isEmpty()))
        return;
    if (editingPath_) {
        if (!moving) {
            pathEdit_->setFocus(Qt::OtherFocusReason);
            pathEdit_->selectAll();
            return;
        }
        finishPathEdit();
    }

    editingPath_ = true;
    moveSourcePath_ = moving ? sourcePath : QString();
    moveSourceName_ = moving ? QFileInfo(sourcePath).fileName() : QString();
    moveSourceIsDirectory_ = moving && sourceIsDirectory;
    pathEditPrompt_->setText(moving ? QCoreApplication::translate("zetty", "移动到") : QCoreApplication::translate("zetty", "路径"));
    pathEdit_->setPlaceholderText(
        moving ? QCoreApplication::translate("zetty", "输入目标目录，回车移动，Esc 取消")
               : QCoreApplication::translate("zetty", "输入远程路径，回车跳转，Esc 取消"));
    pathEdit_->setToolTip(moving ? QCoreApplication::translate("zetty", "移动到的远程目录")
                                 : QCoreApplication::translate("zetty", "远程路径，支持 ~ 和相对路径"));
    pathEdit_->setText(currentPath_.isEmpty() ? homePath_ : currentPath_);
    crumbBar_->hide();
    pathEditBar_->show();
    pathEdit_->setFocus(Qt::OtherFocusReason);
    pathEdit_->selectAll();
}

void SftpPanel::finishPathEdit()
{
    if (!pathEditBar_ || shutdownRequested_)
        return;
    const bool hadFocus = pathEdit_ && pathEdit_->hasFocus();
    editingPath_ = false;
    moveSourcePath_.clear();
    moveSourceName_.clear();
    moveSourceIsDirectory_ = false;
    pathEditBar_->hide();
    if (crumbBar_)
        crumbBar_->show();
    if (hadFocus && tree_)
        tree_->setFocus(Qt::OtherFocusReason);
}

void SftpPanel::commitPathEdit()
{
    if (!editingPath_ || !pathEdit_ || shutdownRequested_ || closedByUser_
        || !canOperate()) {
        return;
    }
    const QString input = pathEdit_->text();
    const bool moving = !moveSourcePath_.isEmpty();
    const QString sourcePath = moveSourcePath_;
    const QString sourceName = moveSourceName_;
    const bool sourceIsDirectory = moveSourceIsDirectory_;
    if (moving && input.trimmed().isEmpty()) {
        finishPathEdit();
        return;
    }

    const QString destination =
        resolveEnteredRemotePath(input, currentPath_, homePath_);
    if (moving) {
        if (sourcePath.isEmpty() || sourceName.isEmpty()) {
            finishPathEdit();
            return;
        }
        if (sourceIsDirectory
            && (destination == sourcePath
                || destination.startsWith(sourcePath + QLatin1Char('/')))) {
            showError(QCoreApplication::translate("zetty", "移动到"),
                      QCoreApplication::translate("zetty", "不能把目录移动到自身或子目录。"));
            return;
        }
        const QString targetPath = joinRemotePath(destination, sourceName);
        if (targetPath == sourcePath) {
            finishPathEdit();
            return;
        }
        finishPathEdit();
        progressBar_->hide();
        SftpMovingWork *movingWork = operation_.beginWork(
            SftpMovingWork{sourcePath, targetPath, kInvalidSftpRequestId});
        if (!movingWork)
            return;
        setBusy(true);
        movingWork->requestId = client_->renamePath(sourcePath, targetPath);
        return;
    }

    finishPathEdit();
    navigate(destination);
}

} // namespace zetty
