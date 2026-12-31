#include "core/SshConfigImport.h"

#include "core/BoundedIo.h"
#include "core/ConfigStore.h"
#include "core/SshCommandBuilder.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>

#include <deque>
#include <QCoreApplication>

namespace zetty {

namespace {

constexpr int kMaxIncludeDepth = 8;
constexpr int kMaxImportedAliases = 512;
constexpr int kMaxConfigFiles = 128;
constexpr qint64 kMaxConfigFileBytes = 1024 * 1024;
constexpr qint64 kMaxTotalConfigBytes = 8 * 1024 * 1024;
constexpr int kMaxConfigLineChars = 16 * 1024;
constexpr int kMaxImportWarnings = 64;

void appendImportWarning(SshConfigImportResult *result, const QString &message)
{
    if (result && result->warnings.size() < kMaxImportWarnings)
        result->warnings.append(message);
}

QString stripComment(const QString &line)
{
    bool inDoubleQuotes = false;
    bool escaped = false;
    for (int i = 0; i < line.size(); ++i) {
        const QChar ch = line.at(i);
        if (escaped) {
            escaped = false;
            continue;
        }
        if (ch == QLatin1Char('\\')) {
            escaped = true;
            continue;
        }
        if (ch == QLatin1Char('"')) {
            inDoubleQuotes = !inDoubleQuotes;
            continue;
        }
        if (ch == QLatin1Char('#') && !inDoubleQuotes)
            return line.left(i);
    }
    return line;
}

bool hasGlob(const QString &path)
{
    return path.contains(QLatin1Char('*')) || path.contains(QLatin1Char('?'))
        || path.contains(QLatin1Char('['));
}

void appendIncludeMatches(const QString &rawPattern, QStringList *matches)
{
    const QString pattern = ConfigStore::expandHome(rawPattern.trimmed());
    if (pattern.isEmpty())
        return;

    QStringList candidates;
    if (QDir::isAbsolutePath(pattern)) {
        candidates.append(pattern);
    } else {
        candidates.append(QDir(ConfigStore::sshDirectory()).filePath(pattern));
    }

    QSet<QString> seen;
    for (const QString &candidate : candidates) {
        QStringList paths;
        if (!hasGlob(candidate)) {
            if (QFileInfo(candidate).isFile())
                paths.append(candidate);
        } else {
            const QFileInfo patternInfo(candidate);
            const QString directory = patternInfo.absolutePath();
            const QString fileName = patternInfo.fileName();
            if (!directory.isEmpty() && !fileName.isEmpty()) {
                const QStringList names = QDir(directory).entryList(
                    QStringList{fileName}, QDir::Files | QDir::Hidden,
                    QDir::Name);
                for (const QString &name : names)
                    paths.append(QDir(directory).filePath(name));
            }
        }
        for (const QString &path : paths) {
            const QString absolute = QFileInfo(path).absoluteFilePath();
            if (seen.contains(absolute))
                continue;
            seen.insert(absolute);
            matches->append(absolute);
        }
    }
}

void parseConfigFile(const QString &path, int depth, SshConfigImportResult *result,
                     QSet<QString> *visitedFiles, QSet<QString> *seenAliases,
                     qint64 *totalBytes)
{
    if (!result || !visitedFiles || !seenAliases || !totalBytes)
        return;
    if (depth > kMaxIncludeDepth) {
        appendImportWarning(result,
                            QCoreApplication::translate("zetty", "SSH 配置 Include 嵌套过深，已跳过：%1").arg(path));
        return;
    }
    if (result->aliases.size() >= kMaxImportedAliases)
        return;
    if (visitedFiles->size() >= kMaxConfigFiles) {
        appendImportWarning(
            result, QCoreApplication::translate("zetty", "SSH 配置 Include 文件数量超过上限（%1）")
                        .arg(kMaxConfigFiles));
        return;
    }
    if (*totalBytes >= kMaxTotalConfigBytes) {
        appendImportWarning(result, QCoreApplication::translate("zetty", "SSH 配置总大小超过上限（%1 字节）")
                                        .arg(kMaxTotalConfigBytes));
        return;
    }
    QFileInfo info(path);
    const QString canonical = info.canonicalFilePath().isEmpty()
        ? info.absoluteFilePath()
        : info.canonicalFilePath();
    if (canonical.isEmpty() || visitedFiles->contains(canonical))
        return;
    visitedFiles->insert(canonical);

    QByteArray raw;
    QString readError;
    if (!readRegularFileBounded(canonical, kMaxConfigFileBytes, &raw, &readError)) {
        appendImportWarning(result,
                            QCoreApplication::translate("zetty", "无法读取 SSH 配置 %1：%2")
                                .arg(canonical, readError));
        return;
    }
    if (*totalBytes + raw.size() > kMaxTotalConfigBytes) {
        appendImportWarning(result, QCoreApplication::translate("zetty", "SSH 配置总大小超过上限（%1 字节）")
                                        .arg(kMaxTotalConfigBytes));
        return;
    }
    *totalBytes += raw.size();
    result->files.append(canonical);

    const QStringList lines = QString::fromUtf8(raw).split(QLatin1Char('\n'));
    for (QString line : lines) {
        if (line.endsWith(QLatin1Char('\r')))
            line.chop(1);
        if (line.size() > kMaxConfigLineChars) {
            appendImportWarning(
                result,
                QCoreApplication::translate("zetty", "已忽略超过 %1 字符的 SSH 配置行").arg(kMaxConfigLineChars));
            continue;
        }
        const QString withoutComment = stripComment(line).trimmed();
        if (withoutComment.isEmpty())
            continue;

        bool tokensOk = false;
        QString tokenError;
        const QStringList parsedTokens = SshCommandBuilder::splitArguments(
            withoutComment, &tokensOk, &tokenError);
        if (!tokensOk) {
            appendImportWarning(
                result,
                QCoreApplication::translate("zetty", "已忽略无法解析的 SSH 配置行：%1").arg(tokenError));
            continue;
        }
        if (parsedTokens.isEmpty())
            continue;
        std::deque<QString> tokens(parsedTokens.cbegin(), parsedTokens.cend());
        QString keyword = tokens.front().trimmed();
        tokens.pop_front();
        const int equals = keyword.indexOf(QLatin1Char('='));
        if (equals >= 0) {
            const QString attached = keyword.mid(equals + 1).trimmed();
            keyword = keyword.left(equals);
            if (!attached.isEmpty())
                tokens.push_front(attached);
        }
        keyword = keyword.toLower();

        if (keyword == QLatin1String("host")) {
            for (const QString &rawAlias : tokens) {
                const QString alias = rawAlias.trimmed();
                if (alias.isEmpty() || alias.startsWith(QLatin1Char('-'))
                    || alias.startsWith(QLatin1Char('!'))) {
                    continue;
                }
                bool pattern = false;
                for (const QChar ch : alias) {
                    if (ch.isSpace() || ch.unicode() < 0x20 || ch.unicode() == 0x7f
                        || QStringLiteral("*?[]%/@#=,\\").contains(ch)) {
                        pattern = true;
                        break;
                    }
                }
                if (pattern)
                    continue;
                const QString key = alias.toCaseFolded();
                if (seenAliases->contains(key))
                    continue;
                if (result->aliases.size() >= kMaxImportedAliases) {
                    appendImportWarning(
                        result,
                        QCoreApplication::translate("zetty", "SSH 配置别名超过 %1 个，后续别名已忽略。")
                            .arg(kMaxImportedAliases));
                    break;
                }
                seenAliases->insert(key);
                SshConfigAliasInfo aliasInfo;
                aliasInfo.alias = alias;
                aliasInfo.sourceFile = canonical;
                result->aliases.append(aliasInfo);
            }
        } else if (keyword == QLatin1String("include")) {
            for (const QString &includePattern : tokens) {
                if (result->aliases.size() >= kMaxImportedAliases
                    || visitedFiles->size() >= kMaxConfigFiles
                    || *totalBytes >= kMaxTotalConfigBytes) {
                    break;
                }
                QStringList matches;
                appendIncludeMatches(includePattern, &matches);
                for (const QString &includePath : matches) {
                    if (result->aliases.size() >= kMaxImportedAliases
                        || visitedFiles->size() >= kMaxConfigFiles
                        || *totalBytes >= kMaxTotalConfigBytes) {
                        break;
                    }
                    parseConfigFile(includePath, depth + 1, result, visitedFiles,
                                    seenAliases, totalBytes);
                }
            }
        }
    }
}

} // namespace

SshConfigImportResult discoverSshConfigAliases(const QString &configPath)
{
    SshConfigImportResult result;
    const QString path = configPath.trimmed().isEmpty()
        ? QDir(ConfigStore::sshDirectory()).filePath(QStringLiteral("config"))
        : ConfigStore::expandHome(configPath.trimmed());
    const QFileInfo rootInfo(path);
    if (!rootInfo.exists() || !rootInfo.isFile()) {
        result.error = QCoreApplication::translate("zetty", "找不到 SSH 配置文件：%1").arg(path);
        return result;
    }
    if (!rootInfo.isReadable()) {
        result.error = QCoreApplication::translate("zetty", "无法读取 SSH 配置文件：%1").arg(path);
        return result;
    }

    QSet<QString> visitedFiles;
    QSet<QString> seenAliases;
    qint64 totalBytes = 0;
    parseConfigFile(path, 0, &result, &visitedFiles, &seenAliases, &totalBytes);
    if (result.files.isEmpty()) {
        result.error = QCoreApplication::translate("zetty", "无法读取 SSH 配置文件：%1").arg(path);
        return result;
    }
    result.ok = true;
    return result;
}

} // namespace zetty
