#include "Version.h"
#include "core/ConfigStore.h"
#include "core/Logging.h"
#include "core/ProxyBridge.h"
#include "core/QtCompat.h"
#include "ui/MainWindow.h"

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFont>
#include <QFontDatabase>
#include <QIcon>
#include <QLibraryInfo>
#include <QMessageBox>
#include <QStyleFactory>
#include <QTranslator>

using namespace zerminal;

namespace {

void loadBundledFonts()
{
    const QStringList fonts = {
        QStringLiteral(":/fonts/JetBrainsMono-Regular.ttf"),
        QStringLiteral(":/fonts/JetBrainsMono-Bold.ttf"),
        QStringLiteral(":/fonts/JetBrainsMono-Italic.ttf"),
        QStringLiteral(":/fonts/JetBrainsMono-BoldItalic.ttf"),
    };
    for (const QString &font : fonts) {
        if (QFontDatabase::addApplicationFont(font) < 0)
            qWarning("zerminal: failed to load bundled font %s", qPrintable(font));
    }
}

QString pickUiFontFamily()
{
    const QStringList families = availableFontFamilies();
    const QStringList candidates = {
#ifdef Q_OS_WIN
        QStringLiteral("Microsoft YaHei UI"),
        QStringLiteral("Microsoft YaHei"),
#endif
        QStringLiteral("PingFang SC"),
        QStringLiteral("Hiragino Sans GB"),
        QStringLiteral("Heiti SC"),
        QStringLiteral("Noto Sans CJK SC"),
        QStringLiteral("Noto Sans SC"),
        QStringLiteral("Source Han Sans SC"),
        QStringLiteral("WenQuanYi Micro Hei"),
        QStringLiteral("DejaVu Sans"),
    };
    for (const QString &candidate : candidates) {
        if (families.contains(candidate))
            return candidate;
    }
    return QString();
}

QString formatLoadWarnings(const QStringList &warnings, int omittedWarnings)
{
    constexpr int kMaxLines = 8;
    constexpr int kMaxChars = 1200;
    const QStringList lines = warnings.mid(0, kMaxLines);
    QString text = lines.join(QLatin1Char('\n'));
    const int hidden = omittedWarnings + qMax(0, warnings.size() - kMaxLines);
    QString omittedNote;
    if (hidden > 0)
        omittedNote = QStringLiteral("\n… 另有 %1 条警告").arg(hidden);
    if (text.size() + omittedNote.size() > kMaxChars) {
        const int budget = qMax(0, kMaxChars - omittedNote.size() - 1);
        text = text.left(budget);
        if (!text.isEmpty() && text.at(text.size() - 1).isHighSurrogate())
            text.chop(1);
        text += QStringLiteral("…");
    }
    return text + omittedNote;
}

QString backupCorruptConfig(const QString &configPath)
{
    if (!QFile::exists(configPath))
        return QString();
    const QString backupPath =
        configPath + QStringLiteral(".corrupt-")
        + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    if (QFile::rename(configPath, backupPath))
        return backupPath;
    return QString();
}

} // namespace

int main(int argc, char **argv)
{
    if (isProxyBridgeInvocation(argc, argv))
        return runProxyBridge(argc, argv);

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    QApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    QApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
#endif
    QApplication app(argc, argv);

    QCoreApplication::setApplicationName(QStringLiteral("zerminal"));
    QCoreApplication::setOrganizationName(QStringLiteral("zerminal"));
    QCoreApplication::setApplicationVersion(QStringLiteral(ZERMINAL_VERSION_STRING));
    QApplication::setApplicationDisplayName(QStringLiteral("Zerminal"));
    QGuiApplication::setDesktopFileName(QStringLiteral("zerminal"));
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/icons/zerminal.png")));
    QApplication::setStyle(QStyleFactory::create(QStringLiteral("Fusion")));

    // Standard dialogs (the Qt file browser, message boxes, etc.) are part of
    // the user-visible UI as well; use the Chinese Qt catalog when the system
    // provides it. The zerminal-specific strings are already Chinese.
    QTranslator qtTranslator;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const QString translationsPath = QLibraryInfo::path(QLibraryInfo::TranslationsPath);
#else
    const QString translationsPath = QLibraryInfo::location(QLibraryInfo::TranslationsPath);
#endif
    if (qtTranslator.load(QStringLiteral("qtbase_zh_CN"), translationsPath)
        || qtTranslator.load(QStringLiteral("qt_zh_CN"), translationsPath))
        app.installTranslator(&qtTranslator);

    loadBundledFonts();
    if (const QString family = pickUiFontFamily(); !family.isEmpty()) {
        QFont uiFont(family);
        uiFont.setPointSizeF(10.0);
        QApplication::setFont(uiFont);
    }

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("Zerminal — 基于 Qt 5 / Qt 6 的现代终端，支持 OpenSSH、内置 libssh2、"
                       "跳板机与加密保险库。"));
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption configDirOption(
        QStringList{QStringLiteral("config-dir")},
        QStringLiteral("使用指定的配置目录（覆盖 ZERMINAL_CONFIG_DIR 与默认路径）。"),
        QStringLiteral("目录"));
    const QCommandLineOption profileOption(
        QStringList{QStringLiteral("profile")},
        QStringLiteral("启动时打开指定的 SSH 主机（名称或 ID），不恢复上次布局。"),
        QStringLiteral("主机名称或 ID"));
    const QCommandLineOption dirOption(
        QStringList{QStringLiteral("dir"), QStringLiteral("working-directory")},
        QStringLiteral("启动时在指定本地目录打开终端标签页，不恢复上次布局。"),
        QStringLiteral("目录"));
    const QCommandLineOption noRestoreOption(
        QStringList{QStringLiteral("no-restore")},
        QStringLiteral("本次启动不恢复上次的标签页和分屏布局。"));
    const QCommandLineOption logLevelOption(
        QStringList{QStringLiteral("log-level")},
        QStringLiteral("日志级别：debug、info、warning 或 error（默认 info）。"),
        QStringLiteral("级别"));
    parser.addOption(configDirOption);
    parser.addOption(profileOption);
    parser.addOption(dirOption);
    parser.addOption(noRestoreOption);
    parser.addOption(logLevelOption);
    parser.process(app);
    if (parser.isSet(logLevelOption)
        && !configureLogLevel(parser.value(logLevelOption))) {
        qWarning("zerminal: 未知日志级别 %s", qPrintable(parser.value(logLevelOption)));
        return 2;
    }

    QString configDir;
    if (parser.isSet(configDirOption))
        configDir = QDir(parser.value(configDirOption)).absolutePath();
    else
        configDir = ConfigStore::defaultConfigDir();

    AppConfigData config;
    QString loadError;
    QStringList loadWarnings;
    int omittedLoadWarnings = 0;
    bool firstRun = false;
    const bool loaded =
        ConfigStore::load(configDir, &config, &loadError, &firstRun, &loadWarnings,
                          &omittedLoadWarnings);
    if (!loaded) {
        const QString configPath = ConfigStore::configFilePath(configDir);
        const QString backupPath = backupCorruptConfig(configPath);
        const QString backupText = backupPath.isEmpty()
            ? QStringLiteral("无法备份原文件；本次使用默认配置，继续操作可能会覆盖原文件。")
            : QStringLiteral("原文件已备份为：%1").arg(backupPath);
        QMessageBox::warning(
            nullptr, QStringLiteral("配置读取失败"),
            QStringLiteral("%1\n\n%2\n本次使用默认配置启动。").arg(loadError, backupText));
        config = AppConfigData();
        ConfigStore::normalize(&config);
    } else if (!loadWarnings.isEmpty()) {
        QMessageBox::warning(
            nullptr, QStringLiteral("配置已部分恢复"),
            QStringLiteral("部分配置条目格式不正确，已忽略：\n\n%1")
                .arg(formatLoadWarnings(loadWarnings, omittedLoadWarnings)));
    }
    Q_UNUSED(firstRun);

    QString startupDir;
    if (parser.isSet(dirOption)) {
        const QString rawDir = parser.value(dirOption).trimmed();
        if (!rawDir.isEmpty())
            startupDir = QDir(rawDir).absolutePath();
    }
    zerminal::MainWindow window(configDir, config, parser.value(profileOption),
                                !parser.isSet(noRestoreOption), nullptr, startupDir);
    window.showWindow();
    const int exitCode = QApplication::exec();
    // closeEvent normally handles this while the event loop is alive.  Keep a
    // final bounded flush for quit paths that bypass window close events.
    window.shutdownSftpForExit();
    return exitCode;
}
