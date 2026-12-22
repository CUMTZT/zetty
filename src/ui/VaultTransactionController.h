#pragma once

#include <QByteArray>
#include <QString>

namespace zerminal {

class CredentialVault;

/// Encapsulates the snapshot, optimistic SHA-256 baseline check, sibling
/// QLockFile rollback, and secret cleansing for editing a CredentialVault
/// inside a cancelable dialog.
class VaultTransactionController {
public:
    explicit VaultTransactionController(CredentialVault *vault);
    ~VaultTransactionController();

    VaultTransactionController(const VaultTransactionController &) = delete;
    VaultTransactionController &operator=(const VaultTransactionController &) = delete;

    void captureInitialSnapshot();
    bool prepareMutation(QString *error = nullptr);
    void finishMutation();
    void commit();
    bool rollback(QString *error = nullptr);

private:
    void clearState();

    CredentialVault *vault_ = nullptr;
    QByteArray fileBackup_;
    QByteArray diskHash_;
    QString snapshotError_;
    quint64 pendingRevision_ = 0;
    bool fileExisted_ = false;
    bool expectedExists_ = false;
    bool backupCaptured_ = false;
    bool diskStateKnown_ = false;
    bool mutated_ = false;
};

} // namespace zerminal
