#include "core/SshConfigResolver.h"

#include "core/ProcessRunner.h"
#include "core/SessionLauncher.h"
#include "core/SshValidation.h"

#include <QProcess>
#include <QCoreApplication>

namespace zetty {

namespace {

constexpr int kMaxResolverOutputBytes = 256 * 1024;

QString processError(const QByteArray &stderrData, int exitCode)
{
    const QString stderrText = QString::fromUtf8(stderrData).trimmed();
    if (!stderrText.isEmpty())
        return stderrText;
    if (exitCode < 0)
        return QCoreApplication::translate("zetty", "ssh -G 被信号终止");
    return QCoreApplication::translate("zetty", "ssh -G 失败（退出码 %1）").arg(exitCode);
}

} // namespace

SshResolvedConfig resolveSshConfigHost(const QString &host, const QString &sshProgram,
                                       const QString &user, int port)
{
    SshResolvedConfig result;
    result.host = host.trimmed();
    if (result.host.isEmpty()) {
        result.error = QCoreApplication::translate("zetty", "主机地址为空");
        return result;
    }
    if (!isValidSshHost(result.host)) {
        result.error = QCoreApplication::translate("zetty", "主机地址无效，无法用 ssh -G 解析");
        return result;
    }

    const QString program =
        sshProgram.trimmed().isEmpty() ? SessionLauncher::findSshProgram()
                                       : sshProgram.trimmed();
    if (program.isEmpty()) {
        result.error = QCoreApplication::translate("zetty", "未找到 ssh 命令");
        return result;
    }

    QProcess process;
    process.setStandardInputFile(QProcess::nullDevice());
    // Match the user's SSH invocation, including Host/Match rules. Port 22
    // is omitted by SshCommandBuilder so that ssh_config may override it.
    QStringList args{QStringLiteral("-G")};
    if (!user.isEmpty())
        args << QStringLiteral("-l") << user;
    if (port != 22)
        args << QStringLiteral("-p") << QString::number(port);
    args << result.host;
    process.start(program, args);
    if (!process.waitForStarted(1500)) {
        result.error = QCoreApplication::translate("zetty", "无法启动 ssh -G：%1").arg(process.errorString());
        return result;
    }
    if (!process.waitForFinished(4000)) {
        process.kill();
        process.waitForFinished(1000);
        result.error = QCoreApplication::translate("zetty", "ssh -G 解析超时");
        return result;
    }
    QByteArray stdoutData;
    ProcessRunner::drainChannel(&process, QProcess::StandardOutput, &stdoutData,
                                kMaxResolverOutputBytes,
                                ProcessRunner::BufferPolicy::KeepTail);
    QByteArray stderrData;
    ProcessRunner::drainChannel(&process, QProcess::StandardError, &stderrData,
                                kMaxResolverOutputBytes,
                                ProcessRunner::BufferPolicy::KeepTail);
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        result.error = processError(stderrData, process.exitCode());
        return result;
    }

    bool batchMode = true;
    QStringList preferred;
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
            const int resolvedPort = value.toInt(&portOk);
            if (portOk)
                result.port = resolvedPort;
        } else if (key == QLatin1String("controlpath")) {
            result.controlPath = value;
        } else if (key == QLatin1String("hostkeyalias")) {
            result.hostKeyAlias = value;
        } else if (key == QLatin1String("userknownhostsfile")) {
            result.userKnownHostsFiles = value;
        } else if (key == QLatin1String("batchmode")) {
            batchMode = value != QLatin1String("no");
        } else if (key == QLatin1String("preferredauthentications")) {
            preferred = value.split(QLatin1Char(','));
        } else if (key == QLatin1String("passwordauthentication") && value == QLatin1String("yes")) {
            result.interactiveAuthMethods.append(QStringLiteral("password"));
        } else if (key == QLatin1String("kbdinteractiveauthentication") && value == QLatin1String("yes")) {
            result.interactiveAuthMethods.append(QStringLiteral("keyboard-interactive"));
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
    if (batchMode) {
        result.interactiveAuthMethods.clear();
    } else if (!preferred.isEmpty()) {
        for (int i = result.interactiveAuthMethods.size() - 1; i >= 0; --i) {
            if (!preferred.contains(result.interactiveAuthMethods.at(i)))
                result.interactiveAuthMethods.removeAt(i);
        }
    }
    if (result.hostName.isEmpty())
        result.hostName = result.host;
    result.ok = true;
    return result;
}

} // namespace zetty
