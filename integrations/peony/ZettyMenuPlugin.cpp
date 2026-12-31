#include "ZettyMenuPlugin.h"

#include <QAction>
#include <QDir>
#include <QFileInfo>
#include <QIcon>
#include <QLocale>
#include <QProcess>
#include <QUrl>

namespace zetty {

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

ZettyMenuPlugin::ZettyMenuPlugin(QObject *parent)
    : QObject(parent)
{
}

const QString ZettyMenuPlugin::description()
{
    const QLocale loc = QLocale::system();
    if (loc.language() == QLocale::Chinese) {
        const QString name = loc.name().toLower();
        const bool trad = loc.script() == QLocale::TraditionalChineseScript
            || name.startsWith(QLatin1String("zh_tw"))
            || name.startsWith(QLatin1String("zh_hk"))
            || name.startsWith(QLatin1String("zh_mo"))
            || name.startsWith(QLatin1String("zh_hant"));
        return trad
            ? QStringLiteral("在選取的資料夾或目前目錄中透過 Zetty 開啟終端機。")
            : QStringLiteral("在选定文件夹或当前目录中通过 Zetty 打开终端。");
    }
    return QStringLiteral("Open a Zetty terminal in the selected folder or current directory.");
}

const QIcon ZettyMenuPlugin::icon()
{
    return QIcon::fromTheme(QStringLiteral("zetty"),
                            QIcon::fromTheme(QStringLiteral("utilities-terminal")));
}

QList<QAction *> ZettyMenuPlugin::menuActions(Types types,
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

    const QLocale loc = QLocale::system();
    QString label = QStringLiteral("Open in Zetty");
    if (loc.language() == QLocale::Chinese) {
        const QString name = loc.name().toLower();
        const bool trad = loc.script() == QLocale::TraditionalChineseScript
            || name.startsWith(QLatin1String("zh_tw"))
            || name.startsWith(QLatin1String("zh_hk"))
            || name.startsWith(QLatin1String("zh_mo"))
            || name.startsWith(QLatin1String("zh_hant"));
        label = trad ? QStringLiteral("透過 Zetty 開啟")
                     : QStringLiteral("通过 Zetty 打开");
    }
    auto *action = new QAction(icon(), label);
    QObject::connect(action, &QAction::triggered, action, [targetDir]() {
        QProcess::startDetached(QStringLiteral("zetty"),
                                QStringList{QStringLiteral("--dir"), targetDir});
    });
    return {action};
}

} // namespace zetty
