#pragma once

#include "core/SftpClient.h"

#include <QList>
#include <QObject>
#include <QString>

#include <deque>
#include <functional>

class QWidget;

namespace zerminal {

/// Owns the remote-to-local editing loop for SFTP files.  It deliberately uses
/// a second SFTP connection so editor saves can be synchronised independently
/// from browsing and other panel operations.
class SftpEditManager : public QObject {
    Q_OBJECT

public:
    using ClientFactory = std::function<SftpClient *(QObject *)>;
    using OpenHandler = std::function<bool(const QString &localPath)>;

    SftpEditManager(ClientFactory clientFactory, QWidget *dialogParent,
                    OpenHandler openHandler = {}, QObject *parent = nullptr);
    ~SftpEditManager() override;

    void editFile(const QString &remotePath, quint64 size, quint32 mtime);
    void shutdown();
    bool hasPendingEdits() const;
    int pendingEditCount() const;

signals:
    void statusChanged(const QString &message);
    void errorOccurred(const QString &title, const QString &message);

private:
    enum class Phase {
        Idle,
        Downloading,
        CheckingConflict,
        Uploading,
        RefreshingBaseline,
    };

    struct EditSession;

    void ensureClientStarted();
    void handleClientClosed(const QString &message);
    void handleDirectoryListed(const QString &path, const SftpEntryList &entries,
                               const QString &error, SftpRequestId requestId);
    void handleTransferFinished(bool success, const QString &localPath,
                                const QString &remotePath, const QString &error,
                                SftpRequestId requestId);
    void processNext();
    void startDownload(EditSession *session);
    void startConflictCheck(EditSession *session);
    void startUpload(EditSession *session, bool allowOverwrite);
    bool installWatcher(EditSession *session);
    void noteLocalChange(EditSession *session, bool fileEvent);
    bool openLocalFile(EditSession *session);
    void removeSession(EditSession *session);
    void discardQueuedOpens();
    void finishUpload(EditSession *session, bool success, const QString &status,
                      const QString &errorTitle, const QString &errorMessage);
    QString remoteParentPath(const QString &remotePath) const;
    QString remoteFileName(const QString &remotePath) const;

    ClientFactory clientFactory_;
    OpenHandler openHandler_;
    QWidget *dialogParent_ = nullptr;
    SftpClient *client_ = nullptr;
    bool clientReady_ = false;
    bool shuttingDown_ = false;
    Phase phase_ = Phase::Idle;
    EditSession *current_ = nullptr;
    SftpRequestId activeRequestId_ = kInvalidSftpRequestId;
    QList<EditSession *> sessions_;
    std::deque<EditSession *> openQueue_;
};

} // namespace zerminal
