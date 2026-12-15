#pragma once

#include "core/Models.h"
#include "core/SftpTypes.h"
#include "core/SshPrompt.h"

#include <QObject>
#include <QPointer>
#include <QString>

#include <functional>

class QThread;

namespace zerminal {

class BuiltinSshWorker;

/// Asynchronous libssh2-backed SSH terminal channel for the built-in backend.
///
/// The worker thread handles socket I/O and libssh2. Password/passphrase/host
/// key/MFA prompts are marshalled to the GUI thread through promptUser().
class BuiltinSshBackend : public QObject {
    Q_OBJECT

public:
    using PromptHandler = std::function<SshPromptResponse(const SshPromptRequest &)>;

    explicit BuiltinSshBackend(QObject *parent = nullptr);
    ~BuiltinSshBackend() override;

    void setPromptHandler(PromptHandler handler) { promptHandler_ = std::move(handler); }

    bool start(const BuiltinSshPlan &plan, int cols, int rows, QString *error = nullptr);
    bool startSftp(const BuiltinSshPlan &plan, QString *error = nullptr);
    void write(const QByteArray &data);
    void resize(int cols, int rows);
    void stop();

    /// SFTP operations (valid after sftpReady()).
    void listSftpDirectory(const QString &path);
    void uploadSftpFile(const QString &localPath, const QString &remotePath);
    void downloadSftpFile(const QString &remotePath, const QString &localPath);
    void createSftpDirectory(const QString &path);
    void removeSftpFile(const QString &path);
    void removeSftpDirectory(const QString &path);

    bool isRunning() const { return running_; }

signals:
    void connected();
    void dataReceived(const QByteArray &data);
    void finished(int exitCode, bool normalExit, const QString &message);

    void sftpReady(const QString &homePath);
    void sftpDirectoryListed(const QString &path, const zerminal::SftpEntryList &entries,
                             const QString &error);
    void sftpTransferProgress(const QString &localPath, const QString &remotePath,
                              qint64 done, qint64 total);
    void sftpTransferFinished(bool success, const QString &localPath,
                              const QString &remotePath, const QString &error);
    void sftpOperationFinished(const QString &action, bool success, const QString &path,
                               const QString &error);

public slots:
    SshPromptResponse promptUser(const SshPromptRequest &request);

private slots:
    void onWorkerFinished(int exitCode, bool normalExit, const QString &message);

private:
    void cleanupThread();

    PromptHandler promptHandler_;
    QPointer<QThread> thread_;
    QPointer<BuiltinSshWorker> worker_;
    bool running_ = false;
    bool stopping_ = false;
};

} // namespace zerminal
