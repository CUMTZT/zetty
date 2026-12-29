#include <QCoreApplication>
#include <QFile>
#include <QThread>

#include <cstdio>

// Run under a temporary ssh.exe name to test launch arguments, or directly
// to supply SFTP batch replies and terminal escape sequences without a shell.
int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QStringList args = app.arguments();
    if (args.size() == 3 && args.at(1) == QLatin1String("--prompt")) {
        const QByteArray bytes = QByteArray::fromBase64(args.at(2).toLatin1());
        std::fwrite(bytes.constData(), 1, bytes.size(), stdout);
        std::fflush(stdout);
    } else if (args.contains(QStringLiteral("-b"))) {
        char line[1024];
        while (std::fgets(line, sizeof(line), stdin)) {
            const QByteArray command = QByteArray(line).trimmed();
            if (command == "pwd")
                std::puts("Remote working directory: /root");
            else if (command.startsWith("ls -la") && command.contains("/var/log"))
                std::puts("-rw-r--r-- 1 root root 123 Dec 10 10:00 /var/log/syslog");
            else if (command.startsWith("ls -la") && command.contains("/root"))
                std::puts("drwxr-xr-x 2 root root 4096 Dec 10 10:00 /root/go");
            else if (!command.isEmpty())
                return 1;
        }
        return 0;
    } else if (qEnvironmentVariableIsSet("ZERMINAL_TEST_SSH_ARGS_FILE")) {
        QFile log(qEnvironmentVariable("ZERMINAL_TEST_SSH_ARGS_FILE"));
        if (!log.open(QIODevice::WriteOnly))
            return 1;
        log.write(args.mid(1).join(QLatin1Char('\n')).toUtf8());
    }
    QThread::sleep(30);
    return 0;
}
