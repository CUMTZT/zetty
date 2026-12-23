#include "core/TempConfigFile.h"

#include <QDir>
#include <QFileDevice>
#include <QTemporaryFile>

namespace zerminal {

namespace TempConfigFile {

std::shared_ptr<QFile> materialize(const QString &pattern, const QString &kind,
                                   const QString &text, QString *error)
{
    auto file = std::make_shared<QTemporaryFile>(
        QDir(QDir::tempPath()).filePath(pattern));
    file->setAutoRemove(true);
    if (!file->open()) {
        if (error) {
            *error = QStringLiteral("无法创建临时%1配置：%2")
                         .arg(kind, file->errorString());
        }
        return nullptr;
    }
    if (!file->setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
        if (error) {
            *error = QStringLiteral("无法设置临时%1配置权限：%2")
                         .arg(kind, file->errorString());
        }
        file->close();
        return nullptr;
    }
    const QByteArray bytes = text.toUtf8();
    if (file->write(bytes) != bytes.size() || !file->flush()) {
        if (error) {
            *error = QStringLiteral("无法写入临时%1配置：%2")
                         .arg(kind, file->errorString());
        }
        file->close();
        return nullptr;
    }
    file->close();
    return file;
}

QString knownHostsOverride()
{
    const QByteArray overrideValue = qgetenv("ZERMINAL_KNOWN_HOSTS");
    return overrideValue.isEmpty() ? QString() : QString::fromLocal8Bit(overrideValue);
}

QString knownHostsPath(const QString &fallback)
{
    const QString overrideValue = knownHostsOverride();
    return overrideValue.isEmpty() ? fallback : overrideValue;
}

} // namespace TempConfigFile

} // namespace zerminal
