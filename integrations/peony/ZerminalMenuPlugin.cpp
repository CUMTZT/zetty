#include "ZerminalMenuPlugin.h"

#include <QAction>
#include <QDir>
#include <QFileInfo>
#include <QIcon>
#include <QProcess>
#include <QUrl>

namespace zerminal {

namespace {

QString localDirectoryFromUri(const QString &raw)
{
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return QString();
    QString path;
    if (trimmed.startsWith(QLatin1String("file://"))) {
        const QUrl url(trimmed);
        if (!url.isLocalFile())
            return QString();
        path = url.toLocalFile();
    } else if (trimmed.startsWith(QLatin1Char('/'))) {
        path = trimmed;
    } else {
        // Ignore virtual URIs such as computer:///, trash:///, smb://.
        return QString();
    }
    const QFileInfo info(path);
    if (!info.exists() || !info.isDir())
        return QString();
    return QDir::cleanPath(info.absoluteFilePath());
}

} // namespace

ZerminalMenuPlugin::ZerminalMenuPlugin(QObject *parent)
    : QObject(parent)
{
}

const QString ZerminalMenuPlugin::description()
{
    return QStringLiteral("在选定文件夹或当前目录中通过 Zerminal 打开终端。");
}

const QIcon ZerminalMenuPlugin::icon()
{
    return QIcon::fromTheme(QStringLiteral("zerminal"),
                            QIcon::fromTheme(QStringLiteral("utilities-terminal")));
}

QList<QAction *> ZerminalMenuPlugin::menuActions(Types types,
                                                 const QString &uri,
                                                 const QStringList &selectionUris)
{
    if (!enable_)
        return {};
    const bool supportedView = types.testFlag(MenuPluginInterface::DirectoryView)
        || types.testFlag(MenuPluginInterface::DesktopWindow);
    if (!supportedView)
        return {};

    QString targetDir;
    if (selectionUris.size() == 1) {
        targetDir = localDirectoryFromUri(selectionUris.first());
    } else if (selectionUris.isEmpty()) {
        targetDir = localDirectoryFromUri(uri);
    }
    if (targetDir.isEmpty())
        return {};

    auto *action = new QAction(icon(), QStringLiteral("通过 Zerminal 打开"));
    QObject::connect(action, &QAction::triggered, action, [targetDir]() {
        QProcess::startDetached(QStringLiteral("zerminal"),
                                QStringList{QStringLiteral("--dir"), targetDir});
    });
    return {action};
}

} // namespace zerminal
