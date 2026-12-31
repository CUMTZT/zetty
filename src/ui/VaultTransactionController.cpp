#include "ui/VaultTransactionController.h"

#include "core/BoundedIo.h"
#include "core/CredentialVault.h"
#include "core/SecureMemory.h"

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QSaveFile>
#include <QCoreApplication>

namespace zetty {

namespace {

constexpr qint64 kMaxVaultBackupBytes = 16 * 1024 * 1024;

} // namespace

VaultTransactionController::VaultTransactionController(CredentialVault *vault)
    : vault_(vault)
{
    captureInitialSnapshot();
}

VaultTransactionController::~VaultTransactionController()
{
    rollback();
}

void VaultTransactionController::captureInitialSnapshot()
{
    clearState();
    if (!vault_)
        return;
    const QString path = vault_->filePath();
    const QFileInfo info(path);
    fileExisted_ = info.exists() || info.isSymLink();
    if (!fileExisted_) {
        backupCaptured_ = true;
        diskStateKnown_ = true;
        expectedExists_ = false;
        return;
    }
    QString readError;
    QByteArray raw;
    if (readRegularFileBounded(path, kMaxVaultBackupBytes, &raw, &readError)) {
        fileBackup_ = raw;
        backupCaptured_ = true;
        diskHash_ = QCryptographicHash::hash(raw, QCryptographicHash::Sha256);
        diskStateKnown_ = true;
        expectedExists_ = true;
    } else {
        snapshotError_ = readError;
        expectedExists_ = true;
    }
    cleanseByteArray(&raw);
}

bool VaultTransactionController::prepareMutation(QString *error)
{
    if (error)
        error->clear();
    if (!vault_)
        return false;
    const auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    if (!diskStateKnown_) {
        return fail(QCoreApplication::translate("zetty",
            "无法确认保险库当前状态（初始快照读取失败）。请关闭并重新打开设置后再试。"));
    }
    const QString path = vault_->filePath();
    const bool currentExists = QFileInfo::exists(path) || QFileInfo(path).isSymLink();
    if (!expectedExists_) {
        if (currentExists) {
            return fail(QCoreApplication::translate("zetty",
                "保险库在设置期间已被创建或修改。为避免覆盖最新数据，请重新打开设置后再试。"));
        }
    } else {
        QByteArray raw;
        QString readError;
        bool readable = false;
        QByteArray currentHash;
        if (currentExists) {
            readable = readRegularFileBounded(path, kMaxVaultBackupBytes, &raw, &readError);
            if (readable) {
                currentHash =
                    QCryptographicHash::hash(raw, QCryptographicHash::Sha256);
            }
        }
        cleanseByteArray(&raw);
        if (!currentExists || !readable || currentHash != diskHash_) {
            return fail(QCoreApplication::translate("zetty",
                "保险库在设置期间被其他连接或进程修改。为避免覆盖最新数据，"
                "请重新打开设置后再试。"));
        }
    }
    pendingRevision_ = vault_->writeRevision();
    return true;
}

void VaultTransactionController::finishMutation()
{
    if (!vault_)
        return;
    const quint64 revision = vault_->writeRevision();
    if (revision == pendingRevision_)
        return;
    if (revision != pendingRevision_ + 1) {
        mutated_ = true;
        diskStateKnown_ = false;
        diskHash_.clear();
        return;
    }
    QByteArray raw;
    QString readError;
    if (readRegularFileBounded(vault_->filePath(), kMaxVaultBackupBytes, &raw, &readError)) {
        diskHash_ = QCryptographicHash::hash(raw, QCryptographicHash::Sha256);
        diskStateKnown_ = true;
        expectedExists_ = true;
    } else {
        diskStateKnown_ = false;
        diskHash_.clear();
    }
    mutated_ = true;
    cleanseByteArray(&raw);
}

void VaultTransactionController::commit()
{
    clearState();
}

bool VaultTransactionController::rollback(QString *error)
{
    if (error)
        error->clear();
    if (!vault_) {
        mutated_ = false;
        return true;
    }
    bool ok = true;
    QString reason;
    if (mutated_) {
        if (!backupCaptured_) {
            reason = QCoreApplication::translate("zetty", "未能读取保险库初始快照，无法回滚设置期间所做的修改。%1")
                         .arg(snapshotError_);
            ok = false;
        } else {
            const QString path = vault_->filePath();
            QLockFile vaultLock(path + QStringLiteral(".lock"));
            vaultLock.setStaleLockTime(30000);
            if (!vaultLock.tryLock(2000)) {
                reason = QCoreApplication::translate("zetty", "无法锁定保险库，未执行回滚以避免并发写入冲突。");
                ok = false;
            } else {
                const bool currentExists =
                    QFileInfo::exists(path) || QFileInfo(path).isSymLink();
                QByteArray currentRaw;
                QString readError;
                QByteArray currentHash;
                bool currentReadable = false;
                if (currentExists) {
                    currentReadable = readRegularFileBounded(
                        path, kMaxVaultBackupBytes, &currentRaw, &readError);
                    if (currentReadable) {
                        currentHash =
                            QCryptographicHash::hash(currentRaw, QCryptographicHash::Sha256);
                    }
                }
                cleanseByteArray(&currentRaw);
                const bool matches = diskStateKnown_
                    && currentExists == expectedExists_
                    && (!expectedExists_
                        || (currentReadable && currentHash == diskHash_));
                if (!matches) {
                    reason = QCoreApplication::translate("zetty",
                        "保险库在设置期间被其他连接或进程修改。为避免覆盖最新数据，"
                        "已保留磁盘内容并锁定保险库，请重新解锁后确认修改。");
                    ok = false;
                } else if (fileExisted_) {
                    QSaveFile file(path);
                    if (!file.open(QIODevice::WriteOnly)) {
                        reason = QCoreApplication::translate("zetty", "无法恢复保险库文件：%1").arg(file.errorString());
                        ok = false;
                    } else if (!file.setPermissions(QFileDevice::ReadOwner
                                                    | QFileDevice::WriteOwner)
                               || file.write(fileBackup_) != fileBackup_.size()
                               || !file.commit()) {
                        file.cancelWriting();
                        reason = QCoreApplication::translate("zetty", "无法恢复保险库文件：%1").arg(file.errorString());
                        ok = false;
                    }
                } else if (currentExists) {
                    if (!QFile::remove(path)) {
                        reason = QCoreApplication::translate("zetty", "无法删除设置期间创建的保险库文件。");
                        ok = false;
                    }
                }
            }
        }
        vault_->lock();
    }
    clearState();
    if (!ok && error)
        *error = reason;
    return ok;
}

void VaultTransactionController::clearState()
{
    mutated_ = false;
    backupCaptured_ = false;
    diskStateKnown_ = false;
    expectedExists_ = false;
    fileExisted_ = false;
    pendingRevision_ = 0;
    diskHash_.clear();
    snapshotError_.clear();
    cleanseByteArray(&fileBackup_);
}

} // namespace zetty
