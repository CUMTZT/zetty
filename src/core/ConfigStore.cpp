#include "core/ConfigStore.h"
#include "core/BoundedIo.h"
#include "core/Logging.h"
#include "core/QtCompat.h"
#include "core/PrivateFile.h"
#include "core/ShortcutModel.h"

#include <QDir>
#include <QStandardPaths>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QSaveFile>
#include <QUuid>

#include <algorithm>
#include <QCoreApplication>

namespace zetty {
namespace ConfigStore {

namespace {
constexpr qint64 kMaxConfigFileBytes = 8 * 1024 * 1024;
} // namespace

QString defaultConfigDir()
{
    const QString explicitDir = qEnvironmentVariable("ZETTY_CONFIG_DIR");
    if (!explicitDir.isEmpty())
        return QDir::cleanPath(explicitDir);

    const QString base = qEnvironmentVariable("XDG_CONFIG_HOME");
    if (!base.isEmpty() && QDir::isAbsolutePath(base))
        return QDir::cleanPath(QDir(base).filePath(QStringLiteral("zetty")));
#ifdef Q_OS_WIN
    return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation))
        .filePath(QStringLiteral("zetty"));
#elif defined(Q_OS_MACOS)
    return QDir::cleanPath(QDir(QDir::homePath()).filePath(
        QStringLiteral("Library/Application Support/zetty")));
#else
    return QDir::cleanPath(QDir(QDir::homePath()).filePath(
        QStringLiteral(".config/zetty")));
#endif
}

QString configFilePath(const QString &configDir)
{
    return QDir(configDir).filePath(QStringLiteral("config.json"));
}

QString newId()
{
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

QString normalizedProfileGroup(const QString &value)
{
    QString normalized = value.trimmed();
    normalized.replace(QLatin1Char('\\'), QLatin1Char('/'));
    const QStringList rawParts = normalized.split(QLatin1Char('/'), ZETTY_SKIP_EMPTY_PARTS);
    QStringList parts;
    for (const QString &rawPart : rawParts) {
        QString part = rawPart.trimmed();
        if (part.isEmpty() || part == QLatin1String(".") || part == QLatin1String(".."))
            continue;
        if (part.compare(QCoreApplication::translate("zetty", "未分组"), Qt::CaseInsensitive) == 0)
            continue;
        if (part.size() > 48)
            part = part.left(48);
        parts.append(part);
        if (parts.size() >= 8)
            break;
    }
    QString joined = parts.join(QLatin1Char('/'));
    while (joined.size() > 128 && parts.size() > 1) {
        parts.removeLast();
        joined = parts.join(QLatin1Char('/'));
    }
    if (joined.size() > 128)
        joined = joined.left(128);
    return joined;
}

QStringList profileGroupSegments(const QString &value)
{
    const QString normalized = normalizedProfileGroup(value);
    if (normalized.isEmpty())
        return QStringList();
    return normalized.split(QLatin1Char('/'), ZETTY_SKIP_EMPTY_PARTS);
}

QStringList profileGroupNames(const QVector<SshProfile> &profiles)
{
    QStringList groups;
    for (const SshProfile &profile : profiles) {
        const QString group = normalizedProfileGroup(profile.group);
        if (group.isEmpty() || groups.contains(group, Qt::CaseInsensitive))
            continue;
        groups.append(group);
    }
    std::sort(groups.begin(), groups.end(), [](const QString &a, const QString &b) {
        const int cmp = a.compare(b, Qt::CaseInsensitive);
        return cmp != 0 ? cmp < 0 : a < b;
    });
    return groups;
}

QString sshDirectory()
{
#ifdef Q_OS_WIN
    const auto home = qEnvironmentVariable("USERPROFILE");
    if (!home.isEmpty() && QDir::isAbsolutePath(home))
        return QDir(home).filePath(QStringLiteral(".ssh"));
#endif
    return QDir::home().filePath(QStringLiteral(".ssh"));
}

QString expandHome(const QString &raw)
{
    const QString path = QDir::fromNativeSeparators(raw);
    if (path == QLatin1String("~"))
        return QDir::homePath();
    if (path.startsWith(QLatin1String("~/")))
        return QDir::homePath() + path.mid(1);
    return path;
}

QString cursorStyleToString(CursorStyle style)
{
    switch (style) {
    case CursorStyle::Bar:
        return QStringLiteral("bar");
    case CursorStyle::Underline:
        return QStringLiteral("underline");
    case CursorStyle::Block:
    default:
        return QStringLiteral("block");
    }
}

CursorStyle cursorStyleFromString(const QString &value)
{
    const QString v = value.trimmed().toLower();
    if (v == QLatin1String("bar"))
        return CursorStyle::Bar;
    if (v == QLatin1String("underline"))
        return CursorStyle::Underline;
    return CursorStyle::Block;
}

QString normalizedSshBackend(const QString &value)
{
    return sshBackendToString(sshBackendFromString(value));
}

QString normalizedAuthMethod(const QString &value)
{
    return sshAuthMethodToString(sshAuthMethodFromString(value));
}

void rememberRecentProfile(AppConfigData *data, const QString &profileId)
{
    if (!data)
        return;
    const QString id = profileId.trimmed();
    if (id.isEmpty())
        return;
    bool exists = false;
    for (const SshProfile &profile : data->profiles) {
        if (profile.id == id) {
            exists = true;
            break;
        }
    }
    if (!exists)
        return;
    data->recentProfileIds.removeAll(id);
    data->recentProfileIds.prepend(id);
    while (data->recentProfileIds.size() > kRecentProfileLimit)
        data->recentProfileIds.removeLast();
}

bool load(const QString &configDir, AppConfigData *out, QString *error, bool *firstRun,
          QStringList *warnings, int *omittedWarnings)
{
    if (firstRun)
        *firstRun = false;
    if (error)
        error->clear();
    if (warnings)
        warnings->clear();
    if (omittedWarnings)
        *omittedWarnings = 0;
    if (!out)
        return false;
    *out = AppConfigData();
    normalize(out);

    const QString path = configFilePath(configDir);
    const QFileInfo info(path);
    if (!info.exists() && !info.isSymLink()) {
        if (firstRun)
            *firstRun = true;
        qCDebug(lcConfig) << "Config file not found, using defaults:" << path;
        return true;
    }
    QByteArray raw;
    QString readError;
    if (!readRegularFileBounded(path, kMaxConfigFileBytes, &raw, &readError)) {
        if (error) {
            *error = QCoreApplication::translate("zetty", "无法读取配置文件 %1：%2").arg(path, readError);
        }
        qCWarning(lcConfig) << "Failed to read config file:" << path << readError;
        return false;
    }

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        const QString detail = parseError.error != QJsonParseError::NoError
            ? parseError.errorString()
            : QCoreApplication::translate("zetty", "根节点不是 JSON 对象");
        if (error) {
            *error = QCoreApplication::translate("zetty", "配置文件 %1 格式无效：%2")
                         .arg(path, detail);
        }
        qCWarning(lcConfig) << "Invalid config JSON:" << path << detail;
        return false;
    }

    *out = fromJson(doc.object(), warnings, omittedWarnings);
    const int warningCount = warnings ? warnings->size() : 0;
    const int omittedCount = omittedWarnings ? *omittedWarnings : 0;
    if (warningCount > 0 || omittedCount > 0) {
        qCWarning(lcConfig) << "Loaded config with warnings:" << path
                            << "warnings=" << warningCount
                            << "omitted=" << omittedCount;
    } else {
        qCDebug(lcConfig) << "Loaded config:" << path;
    }
    return true;
}

bool save(const QString &configDir, const AppConfigData &data, QString *error)
{
    if (error)
        error->clear();

    if (!QDir().mkpath(configDir)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法创建配置目录 %1").arg(configDir);
        qCWarning(lcConfig) << "Failed to create config directory:" << configDir;
        return false;
    }

    const QString path = configFilePath(configDir);
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法写入配置文件 %1：%2").arg(path, file.errorString());
        qCWarning(lcConfig) << "Failed to open config file:" << path << file.errorString();
        return false;
    }
    if (!makePrivate(file, error))
        return false;
    const QByteArray payload = QJsonDocument(toJson(data)).toJson(QJsonDocument::Indented);
    if (file.write(payload) != payload.size()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "写入配置文件失败：%1").arg(file.errorString());
        qCWarning(lcConfig) << "Failed to write config file:" << path
                            << file.errorString();
        file.cancelWriting();
        return false;
    }
    if (!file.commit()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "保存配置文件失败：%1").arg(file.errorString());
        qCWarning(lcConfig) << "Failed to commit config file:" << path
                            << file.errorString();
        return false;
    }
    qCDebug(lcConfig) << "Saved config:" << path;
    return true;
}

} // namespace ConfigStore
} // namespace zetty
