#include "core/TempConfigFile.h"
#include "core/PrivateFile.h"

#include <QDir>
#include <QFileDevice>
#include <QTemporaryFile>
#include <QCoreApplication>

namespace zetty {

namespace TempConfigFile {

std::shared_ptr<QFile> materialize(const QString &pattern, const QString &kind,
                                   const QString &text, QString *error)
{
    auto file = std::make_shared<QTemporaryFile>(
        QDir(QDir::tempPath()).filePath(pattern));
    file->setAutoRemove(true);
    if (!file->open()) {
        if (error) {
            *error = QCoreApplication::translate("zetty", "无法创建临时%1配置：%2")
                         .arg(kind, file->errorString());
        }
        return nullptr;
    }
    if (!makePrivate(*file)) {
        if (error) {
            *error = QCoreApplication::translate("zetty", "无法设置临时%1配置权限：%2")
                         .arg(kind, file->errorString());
        }
        file->close();
        return nullptr;
    }
    const QByteArray bytes = text.toUtf8();
    if (file->write(bytes) != bytes.size() || !file->flush()) {
        if (error) {
            *error = QCoreApplication::translate("zetty", "无法写入临时%1配置：%2")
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
    return qEnvironmentVariable("ZETTY_KNOWN_HOSTS");
}

QString knownHostsPath(const QString &fallback)
{
    const QString overrideValue = knownHostsOverride();
    return overrideValue.isEmpty() ? fallback : overrideValue;
}

} // namespace TempConfigFile

} // namespace zetty
