#include "core/SshConfigImport.h"

#include "core/ConfigStore.h"
#include "core/SshCommandBuilder.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>

namespace zerminal {

namespace {

constexpr int kMaxIncludeDepth = 8;
constexpr int kMaxImportedAliases = 512;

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
        candidates.append(QDir(QDir::homePath()).filePath(QStringLiteral(".ssh/") + pattern));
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
                    QStringList{fileName}, QDir::Files | QDir::Hidden | QDir::System,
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
                     QSet<QString> *visitedFiles, QSet<QString> *seenAliases)
{
    if (!result || depth > kMaxIncludeDepth) {
        if (result)
            result->warnings.append(QStringLiteral("SSH 配置 Include 嵌套过深，已跳过：%1").arg(path));
        return;
    }
    QFileInfo info(path);
    const QString canonical = info.canonicalFilePath().isEmpty()
        ? info.absoluteFilePath()
        : info.canonicalFilePath();
    if (canonical.isEmpty() || visitedFiles->contains(canonical))
        return;
    visitedFiles->insert(canonical);

    QFile file(canonical);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        result->warnings.append(
            QStringLiteral("无法读取 SSH 配置 %1：%2").arg(canonical, file.errorString()));
        return;
    }
    result->files.append(canonical);

    const QStringList lines = QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'));
    for (QString line : lines) {
        if (line.endsWith(QLatin1Char('\r')))
            line.chop(1);
        const QString withoutComment = stripComment(line).trimmed();
        if (withoutComment.isEmpty())
            continue;

        bool tokensOk = false;
        QString tokenError;
        QStringList tokens = SshCommandBuilder::splitArguments(
            withoutComment, &tokensOk, &tokenError);
        if (!tokensOk) {
            result->warnings.append(
                QStringLiteral("已忽略无法解析的 SSH 配置行：%1").arg(tokenError));
            continue;
        }
        if (tokens.isEmpty())
            continue;
        QString keyword = tokens.takeFirst().trimmed();
        const int equals = keyword.indexOf(QLatin1Char('='));
        if (equals >= 0) {
            const QString attached = keyword.mid(equals + 1).trimmed();
            keyword = keyword.left(equals);
            if (!attached.isEmpty())
                tokens.prepend(attached);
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
                    result->warnings.append(
                        QStringLiteral("SSH 配置别名超过 %1 个，后续别名已忽略。")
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
                QStringList matches;
                appendIncludeMatches(includePattern, &matches);
                for (const QString &includePath : matches)
                    parseConfigFile(includePath, depth + 1, result, visitedFiles, seenAliases);
            }
        }
    }
}

} // namespace

SshConfigImportResult discoverSshConfigAliases(const QString &configPath)
{
    SshConfigImportResult result;
    const QString path = configPath.trimmed().isEmpty()
        ? QDir(QDir::homePath()).filePath(QStringLiteral(".ssh/config"))
        : ConfigStore::expandHome(configPath.trimmed());
    const QFileInfo rootInfo(path);
    if (!rootInfo.exists() || !rootInfo.isFile()) {
        result.error = QStringLiteral("找不到 SSH 配置文件：%1").arg(path);
        return result;
    }
    if (!rootInfo.isReadable()) {
        result.error = QStringLiteral("无法读取 SSH 配置文件：%1").arg(path);
        return result;
    }

    QSet<QString> visitedFiles;
    QSet<QString> seenAliases;
    parseConfigFile(path, 0, &result, &visitedFiles, &seenAliases);
    if (result.files.isEmpty()) {
        result.error = QStringLiteral("无法读取 SSH 配置文件：%1").arg(path);
        return result;
    }
    result.ok = true;
    return result;
}

} // namespace zerminal
