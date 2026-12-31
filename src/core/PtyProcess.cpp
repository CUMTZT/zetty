#include "core/PtyProcess.h"

#include "core/PosixError.h"
#include "core/QtCompat.h"
#include "core/UnixFd.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcessEnvironment>
#include <QSocketNotifier>

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#ifdef Q_OS_MACOS
#include <util.h>
#else
#include <pty.h>
#include <sys/syscall.h>
#endif
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <mutex>
#include <vector>

namespace zetty {

namespace {

constexpr qint64 kMaxWriteBufferBytes = 8 * 1024 * 1024;

void ignoreSigpipeOnce()
{
    static std::once_flag once;
    std::call_once(once, []() { std::signal(SIGPIPE, SIG_IGN); });
}

// A pane can disappear (or reconnect) before its child exits. Keep the old
// PID separate from the next session and never block the GUI in waitpid.
class ChildReaper final : public QTimer {
public:
    explicit ChildReaper(pid_t child)
        : QTimer(QCoreApplication::instance()), child_(child)
    {
        elapsed_.start();
        connect(this, &QTimer::timeout, this, [this]() {
            if (reaped()) {
                stop();
                deleteLater();
            } else if (!killed_ && elapsed_.elapsed() >= 250) {
                ::kill(child_, SIGKILL);
                killed_ = true;
            }
        });
        start(25);
    }

    ~ChildReaper() override
    {
        // The event loop may already have stopped at application shutdown.
        if (child_ > 0 && !reaped() && !killed_)
            ::kill(child_, SIGKILL);
    }

private:
    bool reaped()
    {
        pid_t result;
        do {
            result = ::waitpid(child_, nullptr, WNOHANG);
        } while (result < 0 && errno == EINTR);
        if (result != 0)
            child_ = -1;
        return child_ < 0;
    }

    pid_t child_;
    QElapsedTimer elapsed_;
    bool killed_ = false;
};

QString resolveProgram(const QString &program, const QProcessEnvironment &environment)
{
    if (program.isEmpty() || program.contains(QLatin1Char('/')))
        return program;

    QStringList directories = environment.value(QStringLiteral("PATH"))
                                  .split(QLatin1Char(':'), ZETTY_SKIP_EMPTY_PARTS);
    // A GUI application launched from Finder may not inherit an interactive
    // PATH.  The shell itself is normally resolved with an absolute path, but
    // keep the usual Unix locations as a fallback for program names.
    directories.append(QStringList{QStringLiteral("/usr/local/bin"), QStringLiteral("/usr/bin"),
                                   QStringLiteral("/bin"), QStringLiteral("/usr/sbin"),
                                   QStringLiteral("/sbin")});
#ifdef Q_OS_MACOS
    directories.append(QStringList{QStringLiteral("/opt/homebrew/bin"),
                                   QStringLiteral("/opt/homebrew/sbin")});
#endif
    for (const QString &directory : directories) {
        if (directory.isEmpty())
            continue;
        const QString candidate = QDir(directory).filePath(program);
        const QFileInfo info(candidate);
        if (info.isFile() && info.isExecutable())
            return info.absoluteFilePath();
    }
    return program;
}

void closeExtraDescriptors(int start)
{
    rlim_t limit = 1024;
    struct rlimit rl {};
    if (::getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY)
        limit = qMin<rlim_t>(rl.rlim_cur, 65536);
    else if (rl.rlim_cur == RLIM_INFINITY)
        limit = 65536;
    for (rlim_t fd = static_cast<rlim_t>(start); fd < limit; ++fd)
        ::close(static_cast<int>(fd));
}

QByteArray waitStatusMessage(int status, int *exitCode, bool *normalExit)
{
    if (WIFEXITED(status)) {
        const int code = WEXITSTATUS(status);
        if (exitCode)
            *exitCode = code;
        if (normalExit)
            *normalExit = true;
        return QCoreApplication::translate("zetty", "退出码 %1").arg(code).toUtf8();
    }
    if (WIFSIGNALED(status)) {
        const int signal = WTERMSIG(status);
        if (exitCode)
            *exitCode = 128 + signal;
        if (normalExit)
            *normalExit = false;
        return QCoreApplication::translate("zetty", "进程被信号 %1 终止").arg(signal).toUtf8();
    }
    if (exitCode)
        *exitCode = -1;
    if (normalExit)
        *normalExit = false;
    return QCoreApplication::translate("zetty", "进程已结束").toUtf8();
}

} // namespace

PtyProcess::PtyProcess(QObject *parent)
    : QObject(parent)
{
    ignoreSigpipeOnce();
    childTimer_ = new QTimer(this);
    connect(childTimer_, &QTimer::timeout, this, &PtyProcess::checkChild);
}

PtyProcess::~PtyProcess()
{
    stop();
}

bool PtyProcess::start(const LaunchSpec &spec, int cols, int rows, QString *error)
{
    if (error)
        error->clear();
    if (running_)
        stop();

    if (spec.program.trimmed().isEmpty()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "没有可执行的程序");
        return false;
    }

    // Prepare every byte buffer before fork so the child only performs
    // async-signal-safe system calls.
    std::vector<QByteArray> argStorage;
    argStorage.push_back(QFile::encodeName(spec.program));
    for (const QString &arg : spec.args)
        argStorage.push_back(arg.toLocal8Bit());
    std::vector<char *> argv;
    argv.reserve(argStorage.size() + 1);
    for (QByteArray &arg : argStorage)
        argv.push_back(arg.data());
    argv.push_back(nullptr);

    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    for (auto it = spec.environment.constBegin(); it != spec.environment.constEnd(); ++it)
        environment.insert(it.key(), it.value());

    std::vector<QByteArray> envStorage;
    const QStringList envList = environment.toStringList();
    envStorage.reserve(static_cast<size_t>(envList.size()));
    for (const QString &entry : envList)
        envStorage.push_back(entry.toLocal8Bit());
    std::vector<char *> envp;
    envp.reserve(envStorage.size() + 1);
    for (QByteArray &entry : envStorage)
        envp.push_back(entry.data());
    envp.push_back(nullptr);

    // forkpty() is followed only by async-signal-safe operations in the
    // child, so executable lookup and all buffer preparation happen here.
    const QString resolvedProgram = resolveProgram(spec.program, environment);
    const QByteArray program = QFile::encodeName(resolvedProgram);
    const QByteArray workingDir = QFile::encodeName(spec.workingDirectory);

    cols = qMax(1, cols);
    rows = qMax(1, rows);
    struct winsize ws;
    std::memset(&ws, 0, sizeof(ws));
    ws.ws_col = static_cast<unsigned short>(qMin(cols, 10000));
    ws.ws_row = static_cast<unsigned short>(qMin(rows, 10000));

#if defined(TIOCSCTTY)
    // forkpty handles setsid() and the controlling terminal.
#endif
    int master = -1;
    pid_t child = -1;
#ifdef Q_OS_MACOS
    std::unique_lock<std::mutex> guard(socketForkMutex);
    child = forkpty(&master, nullptr, nullptr, &ws);
    if (child < 0) {
        if (error) {
            *error = QCoreApplication::translate("zetty", "无法创建伪终端：%1")
                         .arg(posixErrorString(errno));
        }
        return false;
    }
#else
    // Linux: create the PTY master with O_CLOEXEC and fork manually so no
    // other thread can leak a just-created descriptor into its child between
    // creation and a later fcntl(FD_CLOEXEC).
    master = ::posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (master < 0) {
        if (error) {
            *error = QCoreApplication::translate("zetty", "无法创建伪终端：%1")
                         .arg(posixErrorString(errno));
        }
        return false;
    }
    if (::grantpt(master) != 0 || ::unlockpt(master) != 0) {
        const int saved = errno;
        ::close(master);
        if (error) {
            *error = QCoreApplication::translate("zetty", "无法创建伪终端：%1")
                         .arg(posixErrorString(saved));
        }
        return false;
    }
    char slaveName[256] = {};
    if (::ptsname_r(master, slaveName, sizeof(slaveName)) != 0) {
        const int saved = errno;
        ::close(master);
        if (error) {
            *error = QCoreApplication::translate("zetty", "无法创建伪终端：%1")
                         .arg(posixErrorString(saved));
        }
        return false;
    }
    child = ::fork();
    if (child == 0) {
        ::close(master);
        ::setsid();
        const int slave = ::open(slaveName, O_RDWR | O_NOCTTY | O_CLOEXEC);
        if (slave < 0)
            _exit(127);
        ::fcntl(slave, F_SETFD, 0);
        ::ioctl(slave, TIOCSCTTY, 0);
        ::ioctl(slave, TIOCSWINSZ, &ws);
        ::dup2(slave, STDIN_FILENO);
        ::dup2(slave, STDOUT_FILENO);
        ::dup2(slave, STDERR_FILENO);
        if (slave > STDERR_FILENO)
            ::close(slave);
#ifdef SYS_close_range
        if (::syscall(SYS_close_range, 3U, ~0U, 0U) != 0)
            closeExtraDescriptors(3);
#else
        closeExtraDescriptors(3);
#endif
    }
    if (child < 0) {
        const int saved = errno;
        ::close(master);
        if (error) {
            *error = QCoreApplication::translate("zetty", "无法创建伪终端：%1")
                         .arg(posixErrorString(saved));
        }
        return false;
    }
#endif
    if (child == 0) {
        // Child
#ifdef Q_OS_MACOS
        closeExtraDescriptors(3);
#endif
        std::signal(SIGPIPE, SIG_DFL);
        if (!workingDir.isEmpty() && ::chdir(workingDir.constData()) != 0) {
            const char *msg = "[Zetty] chdir failed\n";
            (void)!::write(STDERR_FILENO, msg, std::strlen(msg));
            _exit(127);
        }
        ::execve(program.constData(), argv.data(), envp.data());
        const char *msg = "[Zetty] execve failed\n";
        (void)!::write(STDERR_FILENO, msg, std::strlen(msg));
        _exit(127);
    }

    masterFd_ = master;
    pid_ = child;
    running_ = true;
    writeBuffer_.clear();

    const int flags = ::fcntl(masterFd_, F_GETFL, 0);
    if (flags >= 0)
        ::fcntl(masterFd_, F_SETFL, flags | O_NONBLOCK);
    ::fcntl(masterFd_, F_SETFD, FD_CLOEXEC);
#ifdef Q_OS_MACOS
    // Hold the fork/PTY lock until the descriptor is close-on-exec so another
    // thread's fork cannot inherit it.
    guard.unlock();
#endif

    readNotifier_ = new QSocketNotifier(masterFd_, QSocketNotifier::Read, this);
    connect(readNotifier_, &QSocketNotifier::activated, this, &PtyProcess::onReadReady);
    writeNotifier_ = new QSocketNotifier(masterFd_, QSocketNotifier::Write, this);
    writeNotifier_->setEnabled(false);
    connect(writeNotifier_, &QSocketNotifier::activated, this, &PtyProcess::onWriteReady);
    childExited_ = false;
    bool watchingExit = false;
#if defined(Q_OS_LINUX) && defined(SYS_pidfd_open)
    const int pidfd = static_cast<int>(::syscall(SYS_pidfd_open, child, 0));
    if (pidfd >= 0) {
        ::fcntl(pidfd, F_SETFD, FD_CLOEXEC);
        childPidfd_ = pidfd;
        childNotifier_ = new QSocketNotifier(pidfd, QSocketNotifier::Read, this);
        connect(childNotifier_, &QSocketNotifier::activated, this, &PtyProcess::checkChild);
        watchingExit = true;
    }
#endif
    if (!watchingExit)
        childTimer_->start(100);
    return true;
}

void PtyProcess::drainAvailable()
{
    if (masterFd_ < 0)
        return;
    // Bound each notifier activation. The descriptor stays readable if a
    // busy shell has more output, allowing pending UI events to run first.
    constexpr int budget = 16384;
    QByteArray chunk;
    while (chunk.size() < budget) {
        char buffer[budget];
        const ssize_t n = ::read(masterFd_, buffer, budget - chunk.size());
        if (n > 0) {
            chunk.append(buffer, static_cast<int>(n));
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            break;
        if (readNotifier_)
            readNotifier_->setEnabled(false);
        break;
    }
    const bool more = chunk.size() == budget;
    if (!chunk.isEmpty())
        emit dataReceived(chunk);
    if (childExited_ && running_) {
        if (more)
            childTimer_->start(1);
        else
            finalize(exitStatus_);
    }
}

void PtyProcess::onReadReady()
{
    if (!running_ || masterFd_ < 0)
        return;
    drainAvailable();
}

void PtyProcess::flushWrites()
{
    if (masterFd_ < 0 || writeBuffer_.isEmpty())
        return;
    bool changed = false;
    bool more = false;
    while (!writeBuffer_.isEmpty()) {
        const ssize_t n = ::write(masterFd_, writeBuffer_.contiguousData(),
                                  static_cast<size_t>(writeBuffer_.contiguousSize()));
        if (n > 0) {
            writeBuffer_.consume(static_cast<int>(n));
            changed = true;
            if (writeBuffer_.isEmpty())
                writeBuffer_.shrinkIfEmpty();
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            more = true;
            break;
        }
        // EIO/EPIPE: the peer is gone; exit status arrives through the child timer.
        writeBuffer_.clear();
        changed = true;
        break;
    }
    const int pending = writeBuffer_.size();
    if (writeNotifier_)
        writeNotifier_->setEnabled(more && pending > 0);
    if (changed)
        emit writeBufferChanged(pending);
}

void PtyProcess::onWriteReady()
{
    if (!running_)
        return;
    flushWrites();
}

qint64 PtyProcess::pendingWriteBytes() const
{
    return writeBuffer_.size();
}

qint64 PtyProcess::writeCapacity() const
{
    return kMaxWriteBufferBytes - pendingWriteBytes();
}

bool PtyProcess::write(const QByteArray &data)
{
    if (!running_ || data.isEmpty())
        return false;
    if (pendingWriteBytes() + data.size() > kMaxWriteBufferBytes) {
        emit writeRejected();
        return false;
    }
    writeBuffer_.append(data);
    flushWrites();
    return true;
}

void PtyProcess::resize(int cols, int rows)
{
    if (masterFd_ < 0)
        return;
    struct winsize ws;
    std::memset(&ws, 0, sizeof(ws));
    ws.ws_col = static_cast<unsigned short>(qMax(1, qMin(cols, 10000)));
    ws.ws_row = static_cast<unsigned short>(qMax(1, qMin(rows, 10000)));
    ::ioctl(masterFd_, TIOCSWINSZ, &ws);
}

void PtyProcess::checkChild()
{
    if (!running_)
        return;
    if (!childExited_) {
        int status = 0;
        const pid_t result = ::waitpid(static_cast<pid_t>(pid_), &status, WNOHANG);
        if (result == 0 || (result < 0 && errno == EINTR))
            return;
        childExited_ = true;
        pid_ = -1;
        exitStatus_ = result > 0 ? status : 0;
        closeChildWatch();
    }
    // Deliver trailing output before finished(), in the same bounded chunks.
    drainAvailable();
}

void PtyProcess::closeChildWatch()
{
    if (childNotifier_) {
        childNotifier_->setEnabled(false);
        childNotifier_->deleteLater();
        childNotifier_ = nullptr;
    }
    if (childPidfd_ >= 0) {
        ::close(childPidfd_);
        childPidfd_ = -1;
    }
    if (childTimer_)
        childTimer_->stop();
}

void PtyProcess::closeMaster()
{
    if (readNotifier_) {
        readNotifier_->setEnabled(false);
        readNotifier_->deleteLater();
        readNotifier_ = nullptr;
    }
    if (writeNotifier_) {
        writeNotifier_->setEnabled(false);
        writeNotifier_->deleteLater();
        writeNotifier_ = nullptr;
    }
    if (masterFd_ >= 0) {
        ::close(masterFd_);
        masterFd_ = -1;
    }
}

void PtyProcess::finalize(int waitStatus)
{
    if (!running_)
        return;
    closeChildWatch();
    closeMaster();
    running_ = false;
    pid_ = -1;
    writeBuffer_.clear();
    int exitCode = -1;
    bool normalExit = false;
    const QByteArray message = waitStatusMessage(waitStatus, &exitCode, &normalExit);
    emit finished(exitCode, normalExit, QString::fromUtf8(message));
}

void PtyProcess::stop()
{
    closeChildWatch();
    const pid_t child = static_cast<pid_t>(pid_);
    running_ = false;
    pid_ = -1;
    writeBuffer_.clear();
    if (child > 0)
        ::kill(child, SIGHUP);
    // On macOS an exiting shell can wait for pending terminal output to
    // drain. Close the master before trying to reap it, even after SIGKILL.
    closeMaster();
    if (child > 0)
        new ChildReaper(child);
}

bool PtyProcess::hasForegroundJob() const
{
    if (!running_ || masterFd_ < 0 || pid_ <= 0)
        return false;
    const pid_t foreground = ::tcgetpgrp(masterFd_);
    return foreground > 0 && static_cast<qint64>(foreground) != pid_;
}

QString PtyProcess::workingDirectory() const
{
#ifdef Q_OS_LINUX
    if (!running_ || pid_ <= 0)
        return QString();
    const QByteArray procPath =
        QFile::encodeName(QStringLiteral("/proc/%1/cwd").arg(pid_));
    char buffer[4096];
    const ssize_t length = ::readlink(procPath.constData(), buffer, sizeof(buffer) - 1);
    if (length <= 0 || static_cast<size_t>(length) >= sizeof(buffer) - 1)
        return QString();
    return QFile::decodeName(QByteArray(buffer, static_cast<int>(length)));
#else
    return QString();
#endif
}

} // namespace zetty
