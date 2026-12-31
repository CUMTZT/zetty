#include "core/QtCompat.h"
#include "core/SftpClient.h"

#include "core/BoundedIo.h"
#include "core/BuiltinSshBackend.h"
#include "core/LocalStage.h"
#include "core/SftpTransfer.h"
#include "core/SshCommandBuilder.h"
#include "core/SshConfigResolver.h"
#include "core/SessionLauncher.h"
#include "core/TempConfigFile.h"

#include <QDateTime>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QLocale>
#include <QMetaObject>
#include <QMetaType>
#include <QPointer>
#include <QVector>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQueue>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTimer>
#include <QtConcurrent>

#include <atomic>
#include <exception>
#include <mutex>
#include <optional>
#include <cerrno>
#include <cstring>
#include <functional>
#include <memory>
#include <libssh2_sftp.h>

#include "core/SftpClientInternal.h"

namespace zetty {

namespace sftpInternal {

std::atomic<int> g_pendingRemoteCleanups{0};
std::mutex g_cleanupWaitMutex;
QVector<QPointer<QEventLoop>> g_cleanupWaiters;
bool g_shutdownBudgetActive = false;
QElapsedTimer g_shutdownBudgetTimer;
qint64 g_shutdownBudgetMs = 0;

void beginPendingRemoteCleanup()
{
    g_pendingRemoteCleanups.fetch_add(1, std::memory_order_acq_rel);
}

void finishPendingRemoteCleanup()
{
    if (g_pendingRemoteCleanups.fetch_sub(1, std::memory_order_acq_rel) > 1)
        return;
    std::lock_guard<std::mutex> lock(g_cleanupWaitMutex);
    for (const QPointer<QEventLoop> &waiter : g_cleanupWaiters) {
        if (waiter)
            QMetaObject::invokeMethod(waiter, &QEventLoop::quit, Qt::QueuedConnection);
    }
    g_cleanupWaiters.clear();
}

int shutdownStopWaitMs(int defaultMs)
{
    if (!g_shutdownBudgetActive)
        return defaultMs;
    const qint64 remaining = g_shutdownBudgetMs - g_shutdownBudgetTimer.elapsed();
    if (remaining <= 0)
        return 0;
    return static_cast<int>(qMin<qint64>(defaultMs, remaining));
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
        detail = QCoreApplication::translate("zetty", "SFTP 命令失败（退出码 %1）").arg(exitCode);
    return detail;
}

QString parsePwd(const QByteArray &output)
{
    QString result;
    const QStringList lines = QString::fromUtf8(output).trimmed().split(
        QLatin1Char('\n'), ZETTY_SKIP_EMPTY_PARTS);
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
    quint32 mode = LIBSSH2_SFTP_S_IFREG;
    if (type == QLatin1Char('d'))
        mode = LIBSSH2_SFTP_S_IFDIR;
    else if (type == QLatin1Char('l'))
        mode = LIBSSH2_SFTP_S_IFLNK;

    static const quint32 bits[] = {
        LIBSSH2_SFTP_S_IRUSR, LIBSSH2_SFTP_S_IWUSR, LIBSSH2_SFTP_S_IXUSR,
        LIBSSH2_SFTP_S_IRGRP, LIBSSH2_SFTP_S_IWGRP, LIBSSH2_SFTP_S_IXGRP,
        LIBSSH2_SFTP_S_IROTH, LIBSSH2_SFTP_S_IWOTH, LIBSSH2_SFTP_S_IXOTH,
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
            mode |= 04000;
        else if (i == 5 && (ch == QLatin1Char('s') || ch == QLatin1Char('S')))
            mode |= 02000;
        else if (i == 8 && (ch == QLatin1Char('t') || ch == QLatin1Char('T')))
            mode |= 01000;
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
        R"(^([\-dlcbps])([rwxstST\-]{9})([.+@]?)\s+\S+\s+\S+\s+\S+\s+(\d+)\s+(?:([A-Za-z]{3})\s+(\d{1,2})|(\d{1,2})\s+([A-Za-z]{3}))\s+(\d{1,2}:\d{2}|\d{4})\s+(.+)$)"));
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
                    QString name = match.captured(10);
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
                        // Windows OpenSSH can use day-month order.
                        const bool dayFirst = match.capturedStart(7) >= 0;
                        entry.mtime = parseMtime(match.captured(dayFirst ? 8 : 5),
                                                 match.captured(dayFirst ? 7 : 6), match.captured(9));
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

} // namespace sftpInternal

using namespace sftpInternal;

SftpRequestId SftpClient::nextRequestId()
{
    return nextRequestId_.fetch_add(1, std::memory_order_relaxed) + 1;
}

SftpClient *SftpClient::create(const SftpLaunchSpec &spec, SftpPromptHandler promptHandler,
                               QObject *parent)
{
    qRegisterMetaType<SftpEntryList>("SftpEntryList");
    qRegisterMetaType<SftpEntryList>("zetty::SftpEntryList");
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
    {
        std::lock_guard<std::mutex> lock(g_cleanupWaitMutex);
        g_cleanupWaiters.append(&loop);
    }
    QTimer timeoutTimer;
    timeoutTimer.setSingleShot(true);
    QObject::connect(&timeoutTimer, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeoutTimer.start(static_cast<int>(qMin<qint64>(remaining, 600000)));
    if (g_pendingRemoteCleanups.load(std::memory_order_acquire) > 0)
        loop.exec(QEventLoop::ExcludeUserInputEvents);
    timeoutTimer.stop();
    {
        std::lock_guard<std::mutex> lock(g_cleanupWaitMutex);
        g_cleanupWaiters.removeAll(QPointer<QEventLoop>(&loop));
    }
}

void waitForPendingRemoteCleanup(int timeoutMs)
{
    if (!g_shutdownBudgetActive)
        beginRemoteCleanupShutdown(timeoutMs);
    waitForPendingRemoteCleanup();
}

std::optional<BuiltinSshPlan> interactiveSftpPlan(const SftpLaunchSpec &spec,
                                                 const QString &failure,
                                                 const SshResolvedConfig &resolved)
{
    // Libssh2 cannot reproduce an arbitrary OpenSSH route or host-key policy.
    const SshProfile &profile = spec.profile;
    if (!spec.useSystemSftp || profile.proxy.isEnabled() || !spec.controlPath.isEmpty()
        || !spec.jumpHosts.isEmpty() || !profile.jumpHostIds.isEmpty()
        || !profile.extraArgs.trimmed().isEmpty()
        || !resolved.ok || !resolved.proxyJump.isEmpty() || !resolved.proxyCommand.isEmpty()
        || !resolved.hostKeyAlias.isEmpty() || !resolved.controlPath.isEmpty()
        || resolved.hostName != profile.host
        || resolved.user.isEmpty() || (!profile.user.isEmpty() && profile.user != resolved.user)
        || resolved.port != profile.port) {
        return std::nullopt;
    }

    // Match the login failure for this endpoint, never an SFTP file error,
    // a host-key failure, or an authentication error from another hop.
    const QString target = resolved.user + QLatin1Char('@') + resolved.hostName;
    const QRegularExpression denied(
        QStringLiteral(R"((?:^|\n)%1: Permission denied \(([^)\r\n]+)\)\.?\s*(?:\n|$))")
            .arg(QRegularExpression::escape(target)));
    const auto match = denied.match(failure);
    if (!match.hasMatch()
        || failure.contains(QStringLiteral("Host key verification failed"), Qt::CaseInsensitive)
        || failure.contains(QStringLiteral("REMOTE HOST IDENTIFICATION HAS CHANGED"), Qt::CaseInsensitive))
        return std::nullopt;
    const auto advertised = match.captured(1).split(QLatin1Char(','));
    SshProfile interactive = profile;
    interactive.user = resolved.user;
    interactive.name = QStringLiteral("SFTP · %1").arg(profile.name.isEmpty() ? target : profile.name);
    interactive.authMethod = SshAuthMethod::Auto;
    for (const QString &method : {QStringLiteral("password"), QStringLiteral("keyboard-interactive")}) {
        if (advertised.contains(method) && resolved.interactiveAuthMethods.contains(method)) {
            interactive.authMethod = sshAuthMethodFromString(method);
            break;
        }
    }
    if (interactive.authMethod == SshAuthMethod::Auto)
        return std::nullopt;

    AppConfigData config;
    config.ssh = spec.sshSettings;
    BuiltinSshPlan plan;
    if (!SessionLauncher::buildBuiltinPlan(interactive, config, &plan))
        return std::nullopt;
    if (!spec.knownHostsPath.isEmpty()) {
        plan.knownHostsPath = spec.knownHostsPath;
    } else {
        const QString paths = QDir::fromNativeSeparators(resolved.userKnownHostsFiles);
        const QString standard = QDir::fromNativeSeparators(plan.knownHostsPath);
        const QString defaultFiles = standard + QLatin1Char(' ') + standard + QLatin1Char('2');
        if (paths != standard && paths != defaultFiles)
            return std::nullopt;
    }
    return plan;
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
    spec.knownHostsPath = TempConfigFile::knownHostsOverride();
    if (launch.backend == LaunchBackend::BuiltinSsh) {
        spec.useSystemSftp = false;
        spec.builtinPlan = launch.builtinSsh;
    } else {
        spec.useSystemSftp = true;
    }
    return spec;
}

} // namespace zetty
