#include "core/Wsl.h"
#include "core/QtCompat.h"

#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <windows.h>
#include <QCoreApplication>

namespace zetty::Wsl {

static QString program()
{
    wchar_t directory[MAX_PATH];
    const UINT n = GetSystemDirectoryW(directory, MAX_PATH);
    if (!n || n >= MAX_PATH)
        return {};
    const QString path = QDir(QString::fromWCharArray(directory, n)).filePath(QStringLiteral("wsl.exe"));
    return QFileInfo(path).isFile() ? path : QString();
}

QStringList distributions()
{
    // Reading registrations avoids starting WSL or waiting on a CLI process
    // in the GUI thread. Only accept a registered name as a launch argument.
    if (program().isEmpty())
        return {};
    QSettings registry(QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Lxss"),
                       QSettings::NativeFormat);
    QStringList names;
    for (const auto &group : registry.childGroups()) {
        const QString name = registry.value(group + QStringLiteral("/DistributionName")).toString();
        if (name.isEmpty() || name.startsWith(QLatin1Char('-')) || name == QLatin1String(".")
            || name == QLatin1String("..") || name.contains(QLatin1Char('/'))
            || name.contains(QLatin1Char('\\')) || name.contains(QChar(0)))
            continue;
        names.append(name);
    }
    names.removeDuplicates();
    names.sort(Qt::CaseInsensitive);
    return names;
}

bool prepareLaunch(LaunchSpec &spec, const QString &linuxDirectory, QString *error)
{
    const QString name = spec.request.wslDistribution;
    spec.program = program();
    if (spec.program.isEmpty() || !distributions().contains(name, Qt::CaseInsensitive)) {
        *error = QCoreApplication::translate("zetty", "未找到 WSL 发行版“%1”。请检查 WSL 安装，或在设置中选择其他终端。").arg(name);
        return false;
    }
    const QString path = linuxDirectory.isEmpty() ? QStringLiteral("~") : linuxDirectory;
    if ((!path.startsWith(QLatin1Char('/')) && path != QLatin1String("~"))
        || path.contains(QChar(0)) || path.contains(QLatin1Char('\n')) || path.contains(QLatin1Char('\r'))) {
        *error = QCoreApplication::translate("zetty", "WSL 启动目录应为 Linux 绝对路径，例如 /home，或留空使用主目录。");
        return false;
    }
    spec.args = QStringList{QStringLiteral("--distribution"), name, QStringLiteral("--cd"), path};
    spec.workingDirectory = QDir::homePath();
    spec.displayName = QStringLiteral("WSL · %1").arg(name);
    spec.detail = path;

    // Pass only the terminal and proxy variables added by SessionLauncher.
    // Keep the user's existing mappings and restrict new ones to Windows -> Linux.
    QStringList mapping = qEnvironmentVariable("WSLENV").split(QLatin1Char(':'), ZETTY_SKIP_EMPTY_PARTS);
    for (auto it = spec.environment.cbegin(); it != spec.environment.cend(); ++it) {
        bool mapped = false;
        for (const auto &entry : mapping) {
            if (entry.section(QLatin1Char('/'), 0, 0) == it.key()) {
                mapped = true;
                break;
            }
        }
        if (!mapped)
            mapping.append(it.key() + QStringLiteral("/u"));
    }
    spec.environment.insert(QStringLiteral("WSLENV"), mapping.join(QLatin1Char(':')));
    return true;
}

QString resolvePromptPath(const QString &user, const QString &path)
{
    if (path.isEmpty() || !path.startsWith(QLatin1Char('~')))
        return path;
    if (path != QLatin1String("~") && !path.startsWith(QLatin1String("~/")))
        return QString();
    const QString name = user.trimmed();
    if (name.isEmpty() || name == QLatin1String(".") || name == QLatin1String("..")
        || name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\'))
        || name.contains(QChar(0))) {
        return QString();
    }
    const QString home = name == QLatin1String("root")
        ? QStringLiteral("/root")
        : QStringLiteral("/home/") + name;
    return path == QLatin1String("~") ? home : home + path.mid(1);
}

QString explorerPath(const QString &distribution, const QString &linuxDirectory)
{
    // Reject paths which Windows could interpret outside this distribution.
    if (distribution.isEmpty() || distribution.contains(QLatin1Char('/'))
        || distribution.contains(QLatin1Char('\\')) || distribution == QLatin1String("..")
        || distribution == QLatin1String("."))
        return {};
    const QString root = QStringLiteral("//wsl.localhost/") + distribution;
    if (!linuxDirectory.startsWith(QLatin1Char('/')) || linuxDirectory.contains(QLatin1Char('\\'))
        || linuxDirectory.contains(QLatin1Char(':')) || linuxDirectory.contains(QChar(0)))
        return root;
    QStringList components;
    for (const auto &part : linuxDirectory.split(QLatin1Char('/'), ZETTY_SKIP_EMPTY_PARTS)) {
        if (part == QLatin1String("..")) {
            if (!components.isEmpty())
                components.removeLast();
        } else if (part != QLatin1String(".")) {
            components.append(part);
        }
    }
    return root + QLatin1Char('/') + components.join(QLatin1Char('/'));
}

} // namespace zetty::Wsl
