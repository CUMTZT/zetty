#pragma once

#include "core/ByteQueue.h"
#include "core/ITerminalTransport.h"
#include "core/Models.h"

#include <QByteArray>
#include <QObject>
#include <QTimer>
#include <memory>

class QSocketNotifier;

namespace zerminal {

/// Runs a local program (shell or ssh) inside a pseudo terminal.
///
/// Data is delivered asynchronously through dataReceived(); exit status is
/// reported through finished(). The child is placed in its own session by
/// forkpty(), so it receives SIGHUP when the pane is closed.
class PtyProcess : public QObject, public ITerminalTransport {
    Q_OBJECT

public:
    explicit PtyProcess(QObject *parent = nullptr);
    ~PtyProcess() override;

    bool start(const LaunchSpec &spec, int cols, int rows, QString *error = nullptr);
    bool write(const QByteArray &data);
    bool sendInput(const QByteArray &data) override { return write(data); }
    qint64 writeCapacity() const override;
    bool isAsyncWriteManaged() const override { return false; }
    void resize(int cols, int rows);
    void resizeTransport(int cols, int rows) override { resize(cols, rows); }
    void stop();
    void stopTransport() override { stop(); }
    bool isTransportRunning() const override { return isRunning(); }

    bool isRunning() const { return running_; }
    qint64 processId() const { return pid_; }
    /// Bytes accepted from the UI but not yet written to the PTY.
    qint64 pendingWriteBytes() const;
    /// True when a foreground job (for example vim, top or a suspended shell
    /// command) owns the PTY rather than the shell itself.
    /// On Windows, WSL launches always return false: their Linux process tree
    /// is not visible through the Windows job object.
    bool hasForegroundJob() const override;
    /// Best-effort local process working directory.  On Linux this reads
    /// /proc/<pid>/cwd; platforms without a cheap lookup return an empty path.
    QString workingDirectory() const;

signals:
    void dataReceived(const QByteArray &data);
    void finished(int exitCode, bool normalExit, const QString &message);
    /// A write was refused because the queued input already reached its
    /// safety bound.  Previously accepted bytes are preserved.
    void writeRejected();
    /// The queued local write buffer changed size and may have more capacity.
    void writeBufferChanged(qint64 pendingBytes);

private:
    qint64 pid_ = -1;
    bool running_ = false;
    QTimer *childTimer_ = nullptr;
#ifdef Q_OS_WIN
    struct Console;
    std::shared_ptr<Console> console_;
    void pump();
#else
private slots:
    void onReadReady();
    void onWriteReady();
    void checkChild();

private:
    void flushWrites();
    void drainAvailable();
    void closeMaster();
    void closeChildWatch();
    void finalize(int waitStatus);

    int masterFd_ = -1;
    bool childExited_ = false;
    int exitStatus_ = 0;
    QSocketNotifier *readNotifier_ = nullptr;
    QSocketNotifier *writeNotifier_ = nullptr;
    QSocketNotifier *childNotifier_ = nullptr;
    int childPidfd_ = -1;
    ByteQueue writeBuffer_;
#endif
};

} // namespace zerminal
