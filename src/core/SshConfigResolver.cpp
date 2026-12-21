#include "core/SshConfigResolver.h"

#include "core/BoundedIo.h"
#include "core/SessionLauncher.h"

#include <QProcess>

namespace zerminal {

namespace {

constexpr int kMaxResolverOutputBytes = 256 * 1024;

bool hasControlOrSpace(const QString &value)
{
    for (const QChar ch : value) {
        if (ch.isSpace() || ch.unicode() < 0x20 || ch.unicode() == 0x7f)
            return true;
    }
    return false;
}

QByteArray drainChannel(QProcess &process, QProcess::ProcessChannel channel, int maxBytes)
{
    QByteArray output;
    process.setReadChannel(channel);
    char buffer[8192];
    for (;;) {
        const qint64 n = process.read(buffer, sizeof(buffer));
        if (n <= 0)
            break;
        appendBoundedTail(&output, QByteArray(buffer, static_cast<int>(n)), maxBytes);
    }
    return output;
}

QString processError(const QByteArray &stderrData, int exitCode)
{
    const QString stderrText = QString::fromUtf8(stderrData).trimmed();
    if (!stderrText.isEmpty())
        return stderrText;
    if (exitCode < 0)
        return QStringLiteral("ssh -G 被信号终止");
    return QStringLiteral("ssh -G 失败（退出码 %1）").arg(exitCode);
}

} // namespace

SshResolvedConfig resolveSshConfigHost(const QString &host, const QString &sshProgram)
{
    SshResolvedConfig result;
    result.host = host.trimmed();
    if (result.host.isEmpty()) {
        result.error = QStringLiteral("主机地址为空");
        return result;
    }
    if (result.host.startsWith(QLatin1Char('-')) || result.host.contains(QLatin1Char('@'))
        || hasControlOrSpace(result.host)) {
        result.error = QStringLiteral("主机地址无效，无法用 ssh -G 解析");
        return result;
    }

    const QString program =
        sshProgram.trimmed().isEmpty() ? SessionLauncher::findSshProgram()
                                       : sshProgram.trimmed();
    if (program.isEmpty()) {
        result.error = QStringLiteral("未找到 ssh 命令");
        return result;
    }

    QProcess process;
    process.setStandardInputFile(QProcess::nullDevice());
    process.start(program, QStringList{QStringLiteral("-G"), result.host});
    if (!process.waitForStarted(1500)) {
        result.error = QStringLiteral("无法启动 ssh -G：%1").arg(process.errorString());
        return result;
    }
    if (!process.waitForFinished(4000)) {
        process.kill();
        process.waitForFinished(1000);
        result.error = QStringLiteral("ssh -G 解析超时");
        return result;
    }
    const QByteArray stdoutData =
        drainChannel(process, QProcess::StandardOutput, kMaxResolverOutputBytes);
    const QByteArray stderrData =
        drainChannel(process, QProcess::StandardError, kMaxResolverOutputBytes);
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        result.error = processError(stderrData, process.exitCode());
        return result;
    }

    const QString output = QString::fromUtf8(stdoutData);
    for (const QString &line : output.split(QLatin1Char('\n'))) {
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty())
            continue;
        int separator = 0;
        while (separator < trimmed.size() && !trimmed.at(separator).isSpace())
            ++separator;
        const QString key = trimmed.left(separator).toLower();
        const QString value = trimmed.mid(separator).trimmed();
        if (key == QLatin1String("hostname")) {
            result.hostName = value;
        } else if (key == QLatin1String("user")) {
            result.user = value;
        } else if (key == QLatin1String("port")) {
            bool portOk = false;
            const int port = value.toInt(&portOk);
            if (portOk)
                result.port = port;
        } else if (key == QLatin1String("identityfile")) {
            if (!value.isEmpty() && !result.identityFiles.contains(value))
                result.identityFiles.append(value);
        } else if (key == QLatin1String("proxyjump")) {
            result.proxyJump = value.compare(QLatin1String("none"), Qt::CaseInsensitive) == 0
                ? QString() : value;
        } else if (key == QLatin1String("proxycommand")) {
            result.proxyCommand =
                value.compare(QLatin1String("none"), Qt::CaseInsensitive) == 0
                ? QString() : value;
        }
    }
    if (result.hostName.isEmpty())
        result.hostName = result.host;
    result.ok = true;
    return result;
}

} // namespace zerminal
