#include "core/QtCompat.h"
#include "core/SftpClient.h"

#include "core/BoundedIo.h"
#include "core/BuiltinSshBackend.h"
#include "core/LocalStage.h"
#include "core/SftpTransfer.h"
#include "core/SshCommandBuilder.h"

#include <QDateTime>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QLocale>
#include <QMetaType>
#include <QPointer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQueue>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QTimer>
#include <QtConcurrent>

#include <atomic>
#include <exception>
#include <optional>
#include <cerrno>
#include <cstring>
#include <functional>
#include <fcntl.h>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

#include "core/SftpClientInternal.h"

namespace zerminal {

namespace sftpInternal {

std::atomic<int> g_pendingRemoteCleanups{0};
bool g_shutdownBudgetActive = false;
QElapsedTimer g_shutdownBudgetTimer;
qint64 g_shutdownBudgetMs = 0;

int shutdownStopWaitMs(int defaultMs)
{
    if (!g_shutdownBudgetActive)
        return defaultMs;
    const qint64 remaining = g_shutdownBudgetMs - g_shutdownBudgetTimer.elapsed();
    if (remaining <= 0)
        return 0;
    return static_cast<int>(qMin<qint64>(defaultMs, remaining));
}

void retireKilledProcess(QProcess *proc, std::function<void()> cleanup)
{
    if (!proc) {
        if (cleanup)
            cleanup();
        return;
    }
    if (proc->state() == QProcess::NotRunning) {
        if (cleanup)
            cleanup();
        proc->deleteLater();
        return;
    }
    // Keep the process independent of its owning panel so panel destruction
    // cannot block while the process is reaped.  This bounds window closing
    // only; Qt may still wait for a remaining process during application
    // teardown after the event loop has returned.
    proc->setParent(QCoreApplication::instance());
    const auto done = std::make_shared<std::atomic<bool>>(false);
    auto complete = [proc, cleanup = std::move(cleanup), done]() {
        if (!done->exchange(true) && cleanup)
            cleanup();
        proc->deleteLater();
    };
    QObject::connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                     proc, [complete](int, QProcess::ExitStatus) { complete(); });
    QObject::connect(proc, &QProcess::errorOccurred, proc,
                     [complete](QProcess::ProcessError error) {
                         if (error == QProcess::FailedToStart)
                             complete();
                     });
    // A process that is still Starting must not receive its queued batch
    // once cancellation has won.  Catch the late start and kill it there.
    QObject::connect(proc, &QProcess::started, proc, [proc]() {
        if (proc->state() != QProcess::NotRunning)
            proc->kill();
    });
    proc->kill();
}

void finishKilledProcess(QProcess *proc, int waitMs,
                         std::function<void()> cleanup)
{
    if (!proc) {
        if (cleanup)
            cleanup();
        return;
    }
    if (proc->state() == QProcess::NotRunning) {
        if (cleanup)
            cleanup();
        proc->deleteLater();
        return;
    }
    if (proc->state() == QProcess::Starting) {
        retireKilledProcess(proc, std::move(cleanup));
        return;
    }
    proc->kill();
    if (waitMs > 0 && proc->waitForFinished(waitMs)) {
        if (cleanup)
            cleanup();
        proc->deleteLater();
        return;
    }
    if (proc->state() == QProcess::NotRunning) {
        if (cleanup)
            cleanup();
        proc->deleteLater();
        return;
    }
    retireKilledProcess(proc, std::move(cleanup));
}


void drainQProcessChannel(QProcess *process, QProcess::ProcessChannel channel,
                          QByteArray *buffer, int maxBytes)
{
    if (!process || !buffer)
        return;
    const QProcess::ProcessChannel previous = process->readChannel();
    process->setReadChannel(channel);
    char chunk[8192];
    for (;;) {
        const qint64 n = process->read(chunk, sizeof(chunk));
        if (n <= 0)
            break;
        if (buffer->size() >= maxBytes)
            continue;
        const int take = qMin(static_cast<int>(n), maxBytes - buffer->size());
        if (take > 0)
            buffer->append(chunk, take);
    }
    process->setReadChannel(previous);
}

bool batchSafe(const QString &value)
{
    return !value.contains(QLatin1Char('\n')) && !value.contains(QLatin1Char('\r'))
        && !value.contains(QChar(0));
}

QString quoteSftpArgument(const QString &value)
{
    QString escaped = value;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QString textFromBytes(const QByteArray &bytes)
{
    return QString::fromLocal8Bit(bytes).trimmed();
}

QProcessEnvironment sftpProcessEnvironment()
{
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C.UTF-8"));
    env.insert(QStringLiteral("LANG"), QStringLiteral("C.UTF-8"));
    return env;
}

QString sftpFailureText(const QByteArray &stdoutData, const QByteArray &stderrData, int exitCode)
{
    QString detail = textFromBytes(stderrData);
    if (detail.isEmpty())
        detail = textFromBytes(stdoutData);
    if (detail.isEmpty())
        detail = QStringLiteral("SFTP 命令失败（退出码 %1）").arg(exitCode);
    return detail;
}

QString parsePwd(const QByteArray &output)
{
    QString result;
    const QStringList lines = QString::fromUtf8(output).trimmed().split(
        QLatin1Char('\n'), ZERMINAL_SKIP_EMPTY_PARTS);
    for (QString line : lines) {
        line = line.trimmed();
        if (line.startsWith(QStringLiteral("sftp>")))
            line = line.mid(5).trimmed();
        if (line.startsWith(QStringLiteral("Remote working directory:")))
            line = line.mid(QStringLiteral("Remote working directory:").size()).trimmed();
        if (line.startsWith(QLatin1Char('/')))
            result = line;
    }
    return result;
}

QString remoteParentPath(const QString &path)
{
    const int slash = path.lastIndexOf(QLatin1Char('/'));
    if (slash < 0)
        return QStringLiteral(".");
    return slash == 0 ? QStringLiteral("/") : path.left(slash);
}

QString remoteBaseName(const QString &path)
{
    const int slash = path.lastIndexOf(QLatin1Char('/'));
    return slash < 0 ? path : path.mid(slash + 1);
}

QString remoteChildPath(const QString &directory, const QString &name)
{
    if (name.startsWith(QLatin1Char('/')))
        return name;
    if (directory.isEmpty() || directory == QLatin1String("/"))
        return QLatin1Char('/') + name;
    if (directory.endsWith(QLatin1Char('/')))
        return directory + name;
    return directory + QLatin1Char('/') + name;
}

bool listingFollowsToDirectory(const QByteArray &output)
{
    const QRegularExpression re(QStringLiteral(
        R"((?:^|\n)\s*([\-dlcbps])[rwxstST\-]{9})"));
    const QRegularExpressionMatch match = re.match(QString::fromUtf8(output));
    return match.hasMatch() && match.captured(1) == QLatin1String("d");
}

QString octalPermissions(quint32 permissions)
{
    return QString::number(static_cast<qulonglong>(permissions & 07777), 8)
        .rightJustified(3, QLatin1Char('0'));
}

quint32 modeFromPermissions(const QString &permissions)
{
    if (permissions.size() < 10)
        return 0;
    const QChar type = permissions.at(0);
    mode_t mode = S_IFREG;
    if (type == QLatin1Char('d'))
        mode = S_IFDIR;
    else if (type == QLatin1Char('l'))
        mode = S_IFLNK;

    static const mode_t bits[] = {
        S_IRUSR, S_IWUSR, S_IXUSR,
        S_IRGRP, S_IWGRP, S_IXGRP,
        S_IROTH, S_IWOTH, S_IXOTH,
    };
    for (int i = 0; i < 9; ++i) {
        const QChar ch = permissions.at(i + 1);
        if (ch == QLatin1Char('r') || ch == QLatin1Char('s') || ch == QLatin1Char('t'))
            mode |= bits[i];
        else if (ch == QLatin1Char('w'))
            mode |= bits[i];
        else if (ch == QLatin1Char('x')
                 || ((ch == QLatin1Char('s') || ch == QLatin1Char('t')) && (i == 2 || i == 5 || i == 8)))
            mode |= bits[i];
        if (i == 2 && (ch == QLatin1Char('s') || ch == QLatin1Char('S')))
            mode |= S_ISUID;
        else if (i == 5 && (ch == QLatin1Char('s') || ch == QLatin1Char('S')))
            mode |= S_ISGID;
        else if (i == 8 && (ch == QLatin1Char('t') || ch == QLatin1Char('T')))
            mode |= S_ISVTX;
    }
    return static_cast<quint32>(mode);
}

quint32 parseMtime(const QString &month, const QString &day, const QString &timeOrYear)
{
    QLocale locale = QLocale::c();
    QDateTime parsed;
    if (timeOrYear.contains(QLatin1Char(':'))) {
        const QString text = QStringLiteral("%1 %2 %3 %4")
                                 .arg(month, day, QString::number(QDate::currentDate().year()),
                                      timeOrYear);
        parsed = locale.toDateTime(text, QStringLiteral("MMM d yyyy HH:mm"));
        if (parsed.isValid() && parsed > QDateTime::currentDateTime().addDays(1))
            parsed = parsed.addYears(-1);
    } else {
        const QString text = QStringLiteral("%1 %2 %3").arg(month, day, timeOrYear);
        parsed = locale.toDateTime(text, QStringLiteral("MMM d yyyy"));
    }
    if (!parsed.isValid())
        return 0;
    return static_cast<quint32>(parsed.toSecsSinceEpoch());
}

SftpEntryList parseListing(const QByteArray &output)
{
    SftpEntryList entries;
    const QRegularExpression re(QStringLiteral(
        R"(^([\-dlcbps])([rwxstST\-]{9})([.+@]?)\s+\S+\s+\S+\s+\S+\s+(\d+)\s+([A-Za-z]{3})\s+(\d{1,2})\s+(\d{1,2}:\d{2}|\d{4})\s+(.+)$)"));
    int start = 0;
    while (start < output.size() && entries.size() < kMaxListingEntries) {
        int end = output.indexOf('\n', start);
        if (end < 0)
            end = output.size();
        const int length = end - start;
        if (length > 0 && length <= kMaxListingLineBytes) {
            QString line = QString::fromUtf8(output.constData() + start, length).trimmed();
            if (!line.isEmpty()) {
                const QRegularExpressionMatch match = re.match(line);
                if (match.hasMatch()) {
                    const QString type = match.captured(1);
                    const QString permissions = match.captured(1) + match.captured(2);
                    QString name = match.captured(8);
                    SftpEntry entry;
                    if (type == QLatin1String("l")) {
                        const int arrow = name.indexOf(QStringLiteral(" -> "));
                        if (arrow >= 0)
                            name = name.left(arrow);
                        entry.isSymlink = true;
                    }
                    // Some sftp versions prefix the requested directory in ls -l output.
                    // Strip the symlink target first, since it can contain slashes too.
                    name = name.section(QLatin1Char('/'), -1);
                    if (!name.isEmpty() && name != QLatin1String(".")
                        && name != QLatin1String("..")) {
                        entry.name = name;
                        entry.size = match.captured(4).toULongLong();
                        entry.permissions = modeFromPermissions(permissions);
                        entry.isDirectory = type == QLatin1String("d");
                        entry.isRegularFile = type == QLatin1String("-");
                        entry.mtime = parseMtime(match.captured(5), match.captured(6),
                                                 match.captured(7));
                        entries.append(entry);
                    }
                }
            }
        }
        if (end >= output.size())
            break;
        start = end + 1;
    }
    return entries;
}

std::shared_ptr<QFile> materializeConfig(const QString &text, QString *error)
{
    auto file = std::make_shared<QTemporaryFile>(
        QDir(QDir::tempPath()).filePath(QStringLiteral("zerminal-sftp-XXXXXX")));
    file->setAutoRemove(true);
    if (!file->open()) {
        if (error)
            *error = QStringLiteral("无法创建临时 SFTP 配置：%1").arg(file->errorString());
        return nullptr;
    }
    if (!file->setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
        if (error)
            *error = QStringLiteral("无法设置临时 SFTP 配置权限：%1").arg(file->errorString());
        file->close();
        return nullptr;
    }
    const QByteArray bytes = text.toUtf8();
    if (file->write(bytes) != bytes.size() || !file->flush()) {
        if (error)
            *error = QStringLiteral("无法写入临时 SFTP 配置：%1").arg(file->errorString());
        return nullptr;
    }
    file->close();
    return file;
}

} // namespace sftpInternal

using namespace sftpInternal;

SftpClient *SftpClient::create(const SftpLaunchSpec &spec, SftpPromptHandler promptHandler,
                               QObject *parent)
{
    qRegisterMetaType<SftpEntryList>("SftpEntryList");
    qRegisterMetaType<SftpEntryList>("zerminal::SftpEntryList");
    if (spec.useSystemSftp)
        return createSystemSftpClient(spec, parent);
    return createLibssh2SftpClient(spec, std::move(promptHandler), parent);
}

int pendingRemoteCleanupCount()
{
    return g_pendingRemoteCleanups.load();
}

void beginRemoteCleanupShutdown(int timeoutMs)
{
    g_shutdownBudgetMs = qMax(0, timeoutMs);
    g_shutdownBudgetTimer.start();
    g_shutdownBudgetActive = true;
}

void waitForPendingRemoteCleanup()
{
    if (!g_shutdownBudgetActive || !QCoreApplication::instance())
        return;
    if (g_pendingRemoteCleanups.load() <= 0)
        return;
    const qint64 remaining = g_shutdownBudgetMs - g_shutdownBudgetTimer.elapsed();
    if (remaining <= 0)
        return;
    QEventLoop loop;
    QTimer pollTimer;
    pollTimer.setInterval(25);
    QObject::connect(&pollTimer, &QTimer::timeout, &loop, [&loop]() {
        const qint64 left = g_shutdownBudgetMs - g_shutdownBudgetTimer.elapsed();
        if (g_pendingRemoteCleanups.load() <= 0 || left <= 0)
            loop.quit();
    });
    QTimer timeoutTimer;
    timeoutTimer.setSingleShot(true);
    QObject::connect(&timeoutTimer, &QTimer::timeout, &loop, &QEventLoop::quit);
    pollTimer.start();
    timeoutTimer.start(static_cast<int>(qMin<qint64>(remaining, 600000)));
    if (g_pendingRemoteCleanups.load() > 0)
        loop.exec(QEventLoop::ExcludeUserInputEvents);
    pollTimer.stop();
    timeoutTimer.stop();
}

void waitForPendingRemoteCleanup(int timeoutMs)
{
    if (!g_shutdownBudgetActive)
        beginRemoteCleanupShutdown(timeoutMs);
    waitForPendingRemoteCleanup();
}

SftpLaunchSpec sftpLaunchSpecForSession(const LaunchSpec &launch,
                                        const QString &initialDirectory)
{
    SftpLaunchSpec spec;
    if (!launch.hasSshSnapshot)
        return spec;
    spec.profile = launch.sshProfile;
    spec.jumpHosts = launch.sshJumpHosts;
    spec.sshSettings = launch.sshSettings;
    spec.controlPath = launch.sshControlPath;
    spec.initialDirectory = initialDirectory;
    const QByteArray knownHostsOverride = qgetenv("ZERMINAL_KNOWN_HOSTS");
    if (!knownHostsOverride.isEmpty())
        spec.knownHostsPath = QString::fromLocal8Bit(knownHostsOverride);
    if (launch.backend == LaunchBackend::BuiltinSsh) {
        spec.useSystemSftp = false;
        spec.builtinPlan = launch.builtinSsh;
    } else {
        spec.useSystemSftp = true;
    }
    return spec;
}

} // namespace zerminal
