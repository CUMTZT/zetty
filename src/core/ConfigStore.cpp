#include "core/ConfigStore.h"
#include "core/BoundedIo.h"
#include "core/ShortcutModel.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>
#include <QSaveFile>
#include <QSet>
#include <QUuid>
#include <QtMath>

#include <algorithm>
#include <functional>

namespace zerminal {
namespace ConfigStore {

namespace {

QString readString(const QJsonObject &o, const char *key, const QString &fallback = QString())
{
    const QJsonValue v = o.value(QLatin1String(key));
    return v.isString() ? v.toString() : fallback;
}

constexpr int kMaxConfigWarnings = 32;

void appendConfigWarning(QStringList *warnings, int *omittedWarnings,
                         const QString &message)
{
    if (!warnings) {
        if (omittedWarnings)
            ++(*omittedWarnings);
        return;
    }
    if (warnings->size() < kMaxConfigWarnings) {
        warnings->append(message);
    } else if (omittedWarnings) {
        ++(*omittedWarnings);
    }
}

int readInt(const QJsonObject &o, const char *key, int fallback)
{
    const QJsonValue v = o.value(QLatin1String(key));
    if (v.isDouble())
        return v.toInt(fallback);
    if (v.isString()) {
        bool ok = false;
        const int parsed = v.toString().toInt(&ok);
        return ok ? parsed : fallback;
    }
    return fallback;
}

qreal readReal(const QJsonObject &o, const char *key, qreal fallback)
{
    const QJsonValue v = o.value(QLatin1String(key));
    if (v.isDouble())
        return v.toDouble(fallback);
    if (v.isString()) {
        bool ok = false;
        const qreal parsed = v.toString().toDouble(&ok);
        return ok ? parsed : fallback;
    }
    return fallback;
}

bool readBool(const QJsonObject &o, const char *key, bool fallback)
{
    const QJsonValue v = o.value(QLatin1String(key));
    return v.isBool() ? v.toBool() : fallback;
}

QJsonArray stringListToJson(const QStringList &values)
{
    QJsonArray array;
    for (const QString &value : values)
        array.append(value);
    return array;
}

QStringList readStringList(const QJsonValue &v)
{
    QStringList result;
    if (!v.isArray())
        return result;
    const QJsonArray array = v.toArray();
    for (const QJsonValue &item : array) {
        if (item.isString())
            result.append(item.toString());
    }
    return result;
}

QJsonObject requestToJson(const SessionRequest &request)
{
    QJsonObject o;
    o.insert(QStringLiteral("local"), request.isLocal);
    if (!request.isLocal) {
        o.insert(QStringLiteral("profile"), request.profileId);
        if (!request.remoteDirectory.isEmpty())
            o.insert(QStringLiteral("remoteDirectory"), request.remoteDirectory);
    }
    return o;
}

SessionRequest requestFromJson(const QJsonObject &o)
{
    if (readBool(o, "local", true))
        return SessionRequest::local();
    SessionRequest request = SessionRequest::ssh(readString(o, "profile"));
    request.remoteDirectory = readString(o, "remoteDirectory");
    return request;
}

constexpr int kMaxLayoutDepth = 16;
constexpr int kMaxLayoutPanes = 64;
constexpr int kMaxLayoutTabs = 32;
constexpr qint64 kMaxConfigFileBytes = 8 * 1024 * 1024;

QJsonObject sessionNodeToJson(const SessionNodeState &node, int depth = 0)
{
    QJsonObject o;
    if (!node.isSplit) {
        o.insert(QStringLiteral("type"), QStringLiteral("pane"));
        o.insert(QStringLiteral("request"), requestToJson(node.request));
        return o;
    }
    if (depth >= kMaxLayoutDepth) {
        o.insert(QStringLiteral("type"), QStringLiteral("pane"));
        o.insert(QStringLiteral("request"), requestToJson(SessionRequest::local()));
        return o;
    }
    o.insert(QStringLiteral("type"), QStringLiteral("split"));
    o.insert(QStringLiteral("orientation"),
             node.orientation == Qt::Vertical ? QStringLiteral("vertical")
                                              : QStringLiteral("horizontal"));
    if (!node.sizes.isEmpty()) {
        QJsonArray sizes;
        for (int size : node.sizes)
            sizes.append(size);
        o.insert(QStringLiteral("sizes"), sizes);
    }
    QJsonArray children;
    for (const SessionNodeState &child : node.children)
        children.append(sessionNodeToJson(child, depth + 1));
    o.insert(QStringLiteral("children"), children);
    return o;
}

SessionNodeState sessionNodeFromJson(const QJsonValue &value, int depth, bool *ok,
                                     QStringList *warnings, int *omittedWarnings)
{
    SessionNodeState node;
    if (!ok)
        return node;
    *ok = false;
    if (depth > 24 || !value.isObject()) {
        appendConfigWarning(warnings, omittedWarnings,
                            QStringLiteral("已忽略格式不正确的会话布局节点"));
        return node;
    }
    const QJsonObject o = value.toObject();
    const QString type = readString(o, "type");
    if (type == QLatin1String("pane")) {
        node.isSplit = false;
        node.request = requestFromJson(o.value(QStringLiteral("request")).toObject());
        *ok = true;
        return node;
    }
    if (type != QLatin1String("split")) {
        appendConfigWarning(warnings, omittedWarnings,
                            QStringLiteral("已忽略未知的会话布局节点类型"));
        return node;
    }
    node.isSplit = true;
    node.orientation = readString(o, "orientation") == QLatin1String("vertical")
        ? Qt::Vertical
        : Qt::Horizontal;
    const QJsonValue childrenValue = o.value(QStringLiteral("children"));
    if (!childrenValue.isArray())
        return node;
    for (const QJsonValue &childValue : childrenValue.toArray()) {
        bool childOk = false;
        const SessionNodeState child =
            sessionNodeFromJson(childValue, depth + 1, &childOk, warnings,
                                omittedWarnings);
        if (childOk)
            node.children.append(child);
    }
    if (node.children.isEmpty())
        return node;
    const QJsonArray sizeArray = o.value(QStringLiteral("sizes")).toArray();
    if (sizeArray.size() == node.children.size()) {
        bool sizesOk = true;
        for (const QJsonValue &sizeValue : sizeArray) {
            if (!sizeValue.isDouble() || sizeValue.toInt() <= 0) {
                sizesOk = false;
                break;
            }
            node.sizes.append(sizeValue.toInt());
        }
        if (!sizesOk)
            node.sizes.clear();
    }
    *ok = true;
    return node;
}

// Sanity limits protect the UI against cyclic/huge crafted layouts.
struct CleanNodeResult {
    SessionNodeState node;
    bool ok = false;
};

CleanNodeResult sanitizeSessionNode(const SessionNodeState &input, int depth,
                                    int *paneCount, const QSet<QString> &profileIds)
{
    CleanNodeResult result;
    if (!paneCount || depth > kMaxLayoutDepth)
        return result;

    if (!input.isSplit) {
        if (*paneCount >= kMaxLayoutPanes)
            return result;
        if (input.request.isLocal) {
            ++(*paneCount);
            result.node.isSplit = false;
            result.node.request = SessionRequest::local();
            result.ok = true;
            return result;
        }
        if (input.request.profileId.isEmpty()
            || !profileIds.contains(input.request.profileId)) {
            return result;
        }
        ++(*paneCount);
        result.node.isSplit = false;
        result.node.request = input.request;
        if (!isValidSessionRemoteDirectory(result.node.request.remoteDirectory))
            result.node.request.remoteDirectory.clear();
        result.ok = true;
        return result;
    }

    QVector<SessionNodeState> children;
    const int paneCountBefore = *paneCount;
    for (int i = 0; i < input.children.size() && *paneCount < kMaxLayoutPanes; ++i) {
        const CleanNodeResult clean =
            sanitizeSessionNode(input.children.at(i), depth + 1, paneCount, profileIds);
        if (clean.ok)
            children.append(clean.node);
    }
    if (children.isEmpty())
        return result;
    if (children.size() == 1) {
        result.node = children.first();
        result.ok = true;
        return result;
    }
    if (*paneCount - paneCountBefore > kMaxLayoutPanes)
        return result;

    SessionNodeState split;
    split.isSplit = true;
    split.orientation = input.orientation == Qt::Vertical ? Qt::Vertical : Qt::Horizontal;
    split.children = children;
    if (input.sizes.size() == children.size()) {
        bool sizesOk = true;
        for (int size : input.sizes) {
            if (size <= 0) {
                sizesOk = false;
                break;
            }
        }
        if (sizesOk)
            split.sizes = input.sizes;
    }
    result.node = split;
    result.ok = true;
    return result;
}

} // namespace

QString defaultConfigDir()
{
    const QByteArray explicitDir = qgetenv("ZERMINAL_CONFIG_DIR");
    if (!explicitDir.isEmpty())
        return QDir::cleanPath(QString::fromLocal8Bit(explicitDir));

    const QByteArray xdg = qgetenv("XDG_CONFIG_HOME");
    if (!xdg.isEmpty()) {
        const QString base = QString::fromLocal8Bit(xdg);
        if (QDir::isAbsolutePath(base))
            return QDir::cleanPath(QDir(base).filePath(QStringLiteral("zerminal")));
    }
#ifdef Q_OS_MACOS
    return QDir::cleanPath(QDir(QDir::homePath()).filePath(
        QStringLiteral("Library/Application Support/zerminal")));
#else
    return QDir::cleanPath(QDir(QDir::homePath()).filePath(
        QStringLiteral(".config/zerminal")));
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

QStringList profileGroupNames(const QVector<SshProfile> &profiles)
{
    QStringList groups;
    for (const SshProfile &profile : profiles) {
        const QString group = profile.group.trimmed();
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

QString expandHome(const QString &path)
{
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
    return value.trimmed().toLower() == QLatin1String("builtin")
        ? QStringLiteral("builtin")
        : QStringLiteral("openssh");
}

QString normalizedAuthMethod(const QString &value)
{
    const QString v = value.trimmed().toLower();
    if (v == QLatin1String("password") || v == QLatin1String("publickey")
        || v == QLatin1String("agent") || v == QLatin1String("keyboard-interactive")) {
        return v;
    }
    return QStringLiteral("auto");
}

void normalize(AppConfigData *data)
{
    if (!data)
        return;

    data->version = 3;

    AppearanceSettings &a = data->appearance;
    a.themeId = a.themeId.trimmed();
    if (a.themeId.isEmpty())
        a.themeId = QStringLiteral("tabby-dark");
    a.fontFamily = a.fontFamily.trimmed();
    if (a.fontFamily.isEmpty())
        a.fontFamily = QStringLiteral("JetBrains Mono");
    a.fontSize = qBound(8, a.fontSize, 48);
    if (!qIsFinite(a.lineHeight))
        a.lineHeight = 1.25;
    a.lineHeight = qBound(1.0, a.lineHeight, 2.0);

    TerminalSettings &t = data->terminal;
    t.shell = t.shell.trimmed();
    t.workingDirectory = t.workingDirectory.trimmed();
    t.scrollbackLines = qBound(100, t.scrollbackLines, 200000);

    SftpSettings &sftp = data->sftp;
    sftp.sortField = sftp.sortField.trimmed().toLower();
    if (sftp.sortField != QLatin1String("size")
        && sftp.sortField != QLatin1String("modified")) {
        sftp.sortField = QStringLiteral("name");
    }
    sftp.searchMaxDirectories =
        qBound(1, sftp.searchMaxDirectories, kSftpSearchDirectoriesLimit);
    sftp.searchMaxEntries =
        qBound(1, sftp.searchMaxEntries, kSftpSearchEntriesLimit);
    sftp.searchMaxResults =
        qBound(1, sftp.searchMaxResults, kSftpSearchResultsLimit);
    QStringList bookmarks;
    using StringListSize = decltype(sftp.bookmarks.size());
    bookmarks.reserve(qMin(sftp.bookmarks.size(),
                           static_cast<StringListSize>(kSftpBookmarksLimit)));
    for (const QString &raw : sftp.bookmarks) {
        QString path = raw;
        path.replace(QLatin1Char('\\'), QLatin1Char('/'));
        while (path.contains(QLatin1String("//")))
            path.replace(QLatin1String("//"), QLatin1String("/"));
        if (path.size() > 1 && path.endsWith(QLatin1Char('/')))
            path.chop(1);
        if (!isValidSessionRemoteDirectory(path) || bookmarks.contains(path))
            continue;
        bookmarks.append(path);
        if (bookmarks.size() >= kSftpBookmarksLimit)
            break;
    }
    sftp.bookmarks = bookmarks;

    data->ssh.connectTimeout = qBound(3, data->ssh.connectTimeout, 120);
    data->session.reconnectAttempts = qBound(1, data->session.reconnectAttempts, 10);
    data->session.reconnectInterval = qBound(1, data->session.reconnectInterval, 60);

    WindowSettings &w = data->window;
    w.width = qBound(720, w.width, 10000);
    w.height = qBound(460, w.height, 10000);

    QSet<QString> ids;

    QVector<JumpHost> jumpHosts;
    jumpHosts.reserve(data->jumpHosts.size());
    for (JumpHost j : data->jumpHosts) {
        j.id = j.id.trimmed();
        j.name = j.name.trimmed();
        j.host = j.host.trimmed();
        j.user = j.user.trimmed();
        j.identityFile = j.identityFile.trimmed();
        if (j.host.isEmpty())
            continue;
        if (j.id.isEmpty() || ids.contains(j.id))
            j.id = newId();
        ids.insert(j.id);
        if (j.name.isEmpty())
            j.name = j.host;
        if (j.port <= 0 || j.port > 65535)
            j.port = 22;
        j.authMethod = normalizedAuthMethod(j.authMethod);
        jumpHosts.append(j);
    }
    data->jumpHosts = jumpHosts;

    QSet<QString> jumpIds;
    for (const JumpHost &j : data->jumpHosts)
        jumpIds.insert(j.id);

    QSet<QString> profileIds;
    QVector<SshProfile> profiles;
    profiles.reserve(data->profiles.size());
    for (SshProfile p : data->profiles) {
        p.id = p.id.trimmed();
        p.name = p.name.trimmed();
        p.group = p.group.trimmed();
        if (p.group == QStringLiteral("未分组"))
            p.group.clear();
        if (p.group.size() > 48)
            p.group = p.group.left(48);
        p.host = p.host.trimmed();
        p.user = p.user.trimmed();
        p.identityFile = p.identityFile.trimmed();
        p.extraArgs = p.extraArgs.trimmed();
        p.backend = normalizedSshBackend(p.backend);
        p.authMethod = normalizedAuthMethod(p.authMethod);
        if (p.host.isEmpty())
            continue;
        if (p.id.isEmpty() || profileIds.contains(p.id))
            p.id = newId();
        profileIds.insert(p.id);
        if (p.name.isEmpty())
            p.name = p.host;
        if (p.port <= 0 || p.port > 65535)
            p.port = 22;
        QStringList jumps;
        for (const QString &rawId : p.jumpHostIds) {
            const QString id = rawId.trimmed();
            if (id.isEmpty() || !jumpIds.contains(id) || jumps.contains(id))
                continue;
            jumps.append(id);
        }
        p.jumpHostIds = jumps;
        profiles.append(p);
    }
    data->profiles = profiles;

    QSet<QString> tunnelIds;
    QVector<SshTunnel> tunnels;
    using TunnelListSize = decltype(data->tunnels.size());
    tunnels.reserve(qMin(data->tunnels.size(),
                         static_cast<TunnelListSize>(128)));
    for (SshTunnel t : data->tunnels) {
        t.id = t.id.trimmed();
        t.name = t.name.trimmed();
        t.profileId = t.profileId.trimmed();
        t.type = t.type.trimmed().toLower();
        t.listenAddress = t.listenAddress.trimmed();
        t.targetHost = t.targetHost.trimmed();
        t.socksUsername = t.socksUsername.trimmed();
        if (!profileIds.contains(t.profileId))
            continue;
        if (t.type != QLatin1String("local") && t.type != QLatin1String("remote")
            && t.type != QLatin1String("dynamic")) {
            continue;
        }
        if (t.listenPort < 1 || t.listenPort > 65535)
            continue;
        if (t.type == QLatin1String("dynamic")) {
            t.targetHost.clear();
            t.targetPort = 0;
            if (t.socksUsername.toUtf8().size() > 255)
                t.socksUsername.clear();
        } else if (t.targetHost.isEmpty() || t.targetPort < 1 || t.targetPort > 65535) {
            continue;
        }
        if (t.type != QLatin1String("dynamic"))
            t.socksUsername.clear();
        if (t.id.isEmpty() || tunnelIds.contains(t.id))
            t.id = newId();
        tunnelIds.insert(t.id);
        if (t.name.isEmpty()) {
            if (t.type == QLatin1String("dynamic"))
                t.name = QStringLiteral("SOCKS %1").arg(t.listenPort);
            else if (t.type == QLatin1String("remote"))
                t.name = QStringLiteral("远程转发 %1").arg(t.listenPort);
            else
                t.name = QStringLiteral("本地转发 %1").arg(t.listenPort);
        }
        tunnels.append(t);
        if (tunnels.size() >= 128)
            break;
    }
    data->tunnels = tunnels;

    // Group names are identifiers in the sidebar, so merge case variants.
    QHash<QString, QString> canonicalGroups;
    for (SshProfile &p : data->profiles) {
        if (p.group.isEmpty())
            continue;
        const QString key = p.group.toCaseFolded();
        const auto it = canonicalGroups.constFind(key);
        if (it != canonicalGroups.constEnd())
            p.group = it.value();
        else
            canonicalGroups.insert(key, p.group);
    }

    QStringList recentProfiles;
    for (const QString &rawId : data->recentProfileIds) {
        const QString id = rawId.trimmed();
        if (id.isEmpty() || !profileIds.contains(id) || recentProfiles.contains(id))
            continue;
        recentProfiles.append(id);
        if (recentProfiles.size() >= kRecentProfileLimit)
            break;
    }
    data->recentProfileIds = recentProfiles;

    // Validate the saved tab/split layout against current profiles.
    QSet<QString> validProfileIds;
    for (const SshProfile &p : data->profiles)
        validProfileIds.insert(p.id);

    SessionLayoutState cleanedSession;
    int paneCount = 0;
    for (const SessionTabState &tab : data->savedSession.tabs) {
        if (cleanedSession.tabs.size() >= kMaxLayoutTabs)
            break;
        const CleanNodeResult clean =
            sanitizeSessionNode(tab.root, 0, &paneCount, validProfileIds);
        if (!clean.ok)
            continue;
        SessionTabState cleanTab;
        cleanTab.root = clean.node;
        cleanTab.customTitle = tab.customTitle.simplified().left(80);
        cleanedSession.tabs.append(cleanTab);
    }
    if (cleanedSession.tabs.isEmpty())
        cleanedSession.activeTab = 0;
    else
        cleanedSession.activeTab =
            qBound(0, data->savedSession.activeTab, cleanedSession.tabs.size() - 1);
    data->savedSession = cleanedSession;

    QMap<QString, ShortcutState> shortcuts;
    for (auto it = data->shortcuts.constBegin(); it != data->shortcuts.constEnd(); ++it) {
        QString id = it.key().trimmed();
        if (id.isEmpty())
            continue;
        const ShortcutState state = it.value();
        if (validShortcutKeys(state.keys))
            shortcuts.insert(id, state);
    }
    data->shortcuts = shortcuts;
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

QJsonObject toJson(const AppConfigData &data)
{
    QJsonObject root;
    root.insert(QStringLiteral("version"), data.version);

    QJsonObject appearance;
    appearance.insert(QStringLiteral("theme"), data.appearance.themeId);
    appearance.insert(QStringLiteral("fontFamily"), data.appearance.fontFamily);
    appearance.insert(QStringLiteral("fontSize"), data.appearance.fontSize);
    appearance.insert(QStringLiteral("lineHeight"), data.appearance.lineHeight);
    appearance.insert(QStringLiteral("cursorStyle"),
                     cursorStyleToString(data.appearance.cursorStyle));
    appearance.insert(QStringLiteral("cursorBlink"), data.appearance.cursorBlink);
    root.insert(QStringLiteral("appearance"), appearance);

    QJsonObject terminal;
    terminal.insert(QStringLiteral("shell"), data.terminal.shell);
    terminal.insert(QStringLiteral("workingDirectory"), data.terminal.workingDirectory);
    terminal.insert(QStringLiteral("scrollback"), data.terminal.scrollbackLines);
    terminal.insert(QStringLiteral("copyOnSelect"), data.terminal.copyOnSelect);
    terminal.insert(QStringLiteral("rightClickPaste"), data.terminal.rightClickPaste);
    root.insert(QStringLiteral("terminal"), terminal);

    QJsonObject sftp;
    sftp.insert(QStringLiteral("sortField"), data.sftp.sortField);
    sftp.insert(QStringLiteral("sortAscending"), data.sftp.sortAscending);
    sftp.insert(QStringLiteral("directoriesFirst"), data.sftp.directoriesFirst);
    sftp.insert(QStringLiteral("searchMaxDirectories"), data.sftp.searchMaxDirectories);
    sftp.insert(QStringLiteral("searchMaxEntries"), data.sftp.searchMaxEntries);
    sftp.insert(QStringLiteral("searchMaxResults"), data.sftp.searchMaxResults);
    QJsonArray bookmarks;
    for (const QString &path : data.sftp.bookmarks)
        bookmarks.append(path);
    sftp.insert(QStringLiteral("bookmarks"), bookmarks);
    root.insert(QStringLiteral("sftp"), sftp);

    QJsonObject ssh;
    ssh.insert(QStringLiteral("connectTimeout"), data.ssh.connectTimeout);
    ssh.insert(QStringLiteral("keepAlive"), data.ssh.keepAlive);
    root.insert(QStringLiteral("ssh"), ssh);

    QJsonObject session;
    session.insert(QStringLiteral("restoreOnStartup"), data.session.restoreOnStartup);
    session.insert(QStringLiteral("autoReconnectSsh"), data.session.autoReconnectSsh);
    session.insert(QStringLiteral("autoReconnectOnDisconnect"),
                   data.session.autoReconnectOnDisconnect);
    session.insert(QStringLiteral("reconnectAttempts"), data.session.reconnectAttempts);
    session.insert(QStringLiteral("reconnectInterval"), data.session.reconnectInterval);
    session.insert(QStringLiteral("activeTab"), data.savedSession.activeTab);
    QJsonArray tabsArray;
    for (const SessionTabState &tab : data.savedSession.tabs) {
        QJsonObject node = sessionNodeToJson(tab.root);
        if (!tab.customTitle.isEmpty())
            node.insert(QStringLiteral("customTitle"), tab.customTitle);
        tabsArray.append(node);
    }
    session.insert(QStringLiteral("tabs"), tabsArray);
    root.insert(QStringLiteral("session"), session);

    QJsonObject window;
    window.insert(QStringLiteral("hasGeometry"), data.window.hasGeometry);
    window.insert(QStringLiteral("x"), data.window.x);
    window.insert(QStringLiteral("y"), data.window.y);
    window.insert(QStringLiteral("width"), data.window.width);
    window.insert(QStringLiteral("height"), data.window.height);
    window.insert(QStringLiteral("maximized"), data.window.maximized);
    root.insert(QStringLiteral("window"), window);

    QJsonArray jumpsArray;
    for (const JumpHost &j : data.jumpHosts) {
        QJsonObject o;
        o.insert(QStringLiteral("id"), j.id);
        o.insert(QStringLiteral("name"), j.name);
        o.insert(QStringLiteral("host"), j.host);
        o.insert(QStringLiteral("user"), j.user);
        o.insert(QStringLiteral("port"), j.port);
        o.insert(QStringLiteral("identityFile"), j.identityFile);
        o.insert(QStringLiteral("authMethod"), j.authMethod);
        jumpsArray.append(o);
    }
    root.insert(QStringLiteral("jumpHosts"), jumpsArray);

    QJsonArray profilesArray;
    for (const SshProfile &p : data.profiles) {
        QJsonObject o;
        o.insert(QStringLiteral("id"), p.id);
        o.insert(QStringLiteral("name"), p.name);
        o.insert(QStringLiteral("group"), p.group);
        o.insert(QStringLiteral("host"), p.host);
        o.insert(QStringLiteral("user"), p.user);
        o.insert(QStringLiteral("port"), p.port);
        o.insert(QStringLiteral("identityFile"), p.identityFile);
        o.insert(QStringLiteral("extraArgs"), p.extraArgs);
        o.insert(QStringLiteral("backend"), p.backend);
        o.insert(QStringLiteral("authMethod"), p.authMethod);
        o.insert(QStringLiteral("jumpHosts"), stringListToJson(p.jumpHostIds));
        profilesArray.append(o);
    }
    root.insert(QStringLiteral("profiles"), profilesArray);
    root.insert(QStringLiteral("recentProfiles"),
                stringListToJson(data.recentProfileIds));

    QJsonArray tunnelsArray;
    for (const SshTunnel &t : data.tunnels) {
        QJsonObject o;
        o.insert(QStringLiteral("id"), t.id);
        o.insert(QStringLiteral("name"), t.name);
        o.insert(QStringLiteral("profile"), t.profileId);
        o.insert(QStringLiteral("type"), t.type);
        o.insert(QStringLiteral("listenAddress"), t.listenAddress);
        o.insert(QStringLiteral("listenPort"), t.listenPort);
        o.insert(QStringLiteral("targetHost"), t.targetHost);
        o.insert(QStringLiteral("targetPort"), t.targetPort);
        o.insert(QStringLiteral("socksUsername"), t.socksUsername);
        o.insert(QStringLiteral("autoStart"), t.autoStart);
        tunnelsArray.append(o);
    }
    root.insert(QStringLiteral("tunnels"), tunnelsArray);

    QJsonObject shortcuts;
    for (auto it = data.shortcuts.constBegin(); it != data.shortcuts.constEnd(); ++it) {
        if (it.value().keys.isEmpty())
            continue;
        shortcuts.insert(it.key(), QJsonArray::fromStringList(it.value().keys));
    }
    root.insert(QStringLiteral("shortcuts"), shortcuts);

    return root;
}

AppConfigData fromJson(const QJsonObject &object, QStringList *warnings,
                       int *omittedWarnings)
{
    AppConfigData data;
    const int sourceVersion = object.value(QStringLiteral("version")).toInt(1);

    const QJsonObject appearance = object.value(QStringLiteral("appearance")).toObject();
    data.appearance.themeId = readString(appearance, "theme", data.appearance.themeId);
    data.appearance.fontFamily = readString(appearance, "fontFamily", data.appearance.fontFamily);
    data.appearance.fontSize = readInt(appearance, "fontSize", data.appearance.fontSize);
    data.appearance.lineHeight = readReal(appearance, "lineHeight", data.appearance.lineHeight);
    data.appearance.cursorStyle = cursorStyleFromString(
        readString(appearance, "cursorStyle", QStringLiteral("block")));
    data.appearance.cursorBlink = readBool(appearance, "cursorBlink", true);

    const QJsonObject terminal = object.value(QStringLiteral("terminal")).toObject();
    data.terminal.shell = readString(terminal, "shell");
    data.terminal.workingDirectory = readString(terminal, "workingDirectory");
    data.terminal.scrollbackLines = readInt(terminal, "scrollback", data.terminal.scrollbackLines);
    data.terminal.copyOnSelect = readBool(terminal, "copyOnSelect", false);
    data.terminal.rightClickPaste = readBool(terminal, "rightClickPaste", false);
    if (sourceVersion < 3) {
        data.terminal.copyOnSelect = false;
        data.terminal.rightClickPaste = false;
    }

    const QJsonObject sftp = object.value(QStringLiteral("sftp")).toObject();
    data.sftp.sortField =
        readString(sftp, "sortField", data.sftp.sortField);
    data.sftp.sortAscending =
        readBool(sftp, "sortAscending", data.sftp.sortAscending);
    data.sftp.directoriesFirst =
        readBool(sftp, "directoriesFirst", data.sftp.directoriesFirst);
    data.sftp.searchMaxDirectories =
        readInt(sftp, "searchMaxDirectories", data.sftp.searchMaxDirectories);
    data.sftp.searchMaxEntries =
        readInt(sftp, "searchMaxEntries", data.sftp.searchMaxEntries);
    data.sftp.searchMaxResults =
        readInt(sftp, "searchMaxResults", data.sftp.searchMaxResults);
    data.sftp.bookmarks = readStringList(sftp.value(QStringLiteral("bookmarks")));

    const QJsonObject ssh = object.value(QStringLiteral("ssh")).toObject();
    data.ssh.connectTimeout = readInt(ssh, "connectTimeout", data.ssh.connectTimeout);
    data.ssh.keepAlive = readBool(ssh, "keepAlive", true);

    const QJsonObject session = object.value(QStringLiteral("session")).toObject();
    data.session.restoreOnStartup = readBool(session, "restoreOnStartup", true);
    data.session.autoReconnectSsh = readBool(session, "autoReconnectSsh", true);
    data.session.autoReconnectOnDisconnect =
        readBool(session, "autoReconnectOnDisconnect", true);
    data.session.reconnectAttempts = readInt(session, "reconnectAttempts", 3);
    data.session.reconnectInterval = readInt(session, "reconnectInterval", 2);
    data.savedSession.activeTab = readInt(session, "activeTab", 0);
    const QJsonValue tabsValue = session.value(QStringLiteral("tabs"));
    if (tabsValue.isArray()) {
        for (const QJsonValue &tabValue : tabsValue.toArray()) {
            bool nodeOk = false;
            const SessionNodeState node =
                sessionNodeFromJson(tabValue, 0, &nodeOk, warnings, omittedWarnings);
            if (nodeOk) {
                SessionTabState tab;
                tab.root = node;
                tab.customTitle =
                    readString(tabValue.toObject(), "customTitle").simplified().left(80);
                data.savedSession.tabs.append(tab);
            }
        }
    }

    const QJsonObject window = object.value(QStringLiteral("window")).toObject();
    data.window.hasGeometry = readBool(window, "hasGeometry", false);
    data.window.x = readInt(window, "x", data.window.x);
    data.window.y = readInt(window, "y", data.window.y);
    data.window.width = readInt(window, "width", data.window.width);
    data.window.height = readInt(window, "height", data.window.height);
    data.window.maximized = readBool(window, "maximized", false);

    const QJsonValue jumpsValue = object.value(QStringLiteral("jumpHosts"));
    if (jumpsValue.isArray()) {
        const QJsonArray array = jumpsValue.toArray();
        for (const QJsonValue &value : array) {
            if (!value.isObject()) {
                appendConfigWarning(warnings, omittedWarnings, QStringLiteral("已忽略一个格式不正确的跳板机条目"));
                continue;
            }
            const QJsonObject o = value.toObject();
            JumpHost j;
            j.id = readString(o, "id");
            j.name = readString(o, "name");
            j.host = readString(o, "host");
            j.user = readString(o, "user");
            j.port = readInt(o, "port", 22);
            j.identityFile = readString(o, "identityFile");
            j.authMethod = readString(o, "authMethod", QStringLiteral("auto"));
            data.jumpHosts.append(j);
        }
    }

    const QJsonValue profilesValue = object.value(QStringLiteral("profiles"));
    if (profilesValue.isArray()) {
        const QJsonArray array = profilesValue.toArray();
        for (const QJsonValue &value : array) {
            if (!value.isObject()) {
                appendConfigWarning(warnings, omittedWarnings, QStringLiteral("已忽略一个格式不正确的 SSH 主机条目"));
                continue;
            }
            const QJsonObject o = value.toObject();
            SshProfile p;
            p.id = readString(o, "id");
            p.name = readString(o, "name");
            p.group = readString(o, "group");
            p.host = readString(o, "host");
            p.user = readString(o, "user");
            p.port = readInt(o, "port", 22);
            p.identityFile = readString(o, "identityFile");
            p.extraArgs = readString(o, "extraArgs");
            p.jumpHostIds = readStringList(o.value(QStringLiteral("jumpHosts")));
            p.backend = readString(o, "backend", QStringLiteral("openssh"));
            p.authMethod = readString(o, "authMethod", QStringLiteral("auto"));
            data.profiles.append(p);
        }
    }

    data.recentProfileIds = readStringList(object.value(QStringLiteral("recentProfiles")));

    const QJsonValue tunnelsValue = object.value(QStringLiteral("tunnels"));
    if (tunnelsValue.isArray()) {
        const QJsonArray array = tunnelsValue.toArray();
        for (const QJsonValue &value : array) {
            if (!value.isObject()) {
                appendConfigWarning(warnings, omittedWarnings, QStringLiteral("已忽略一个格式不正确的 SSH 隧道条目"));
                continue;
            }
            const QJsonObject o = value.toObject();
            SshTunnel t;
            t.id = readString(o, "id");
            t.name = readString(o, "name");
            t.profileId = readString(o, "profile");
            t.type = readString(o, "type", QStringLiteral("local"));
            t.listenAddress = readString(o, "listenAddress");
            t.listenPort = readInt(o, "listenPort", 0);
            t.targetHost = readString(o, "targetHost");
            t.targetPort = readInt(o, "targetPort", 0);
            t.socksUsername = readString(o, "socksUsername");
            t.autoStart = readBool(o, "autoStart", false);
            data.tunnels.append(t);
        }
    }

    const QJsonValue shortcutsValue = object.value(QStringLiteral("shortcuts"));
    if (shortcutsValue.isObject()) {
        const QJsonObject shortcutsObject = shortcutsValue.toObject();
        for (auto it = shortcutsObject.constBegin(); it != shortcutsObject.constEnd(); ++it) {
            if (!it.value().isArray())
                continue;
            QStringList keys;
            for (const QJsonValue &key : it.value().toArray()) {
                if (key.isString())
                    keys.append(key.toString());
            }
            if (!keys.isEmpty()) {
                ShortcutState state;
                state.keys = keys;
                data.shortcuts.insert(it.key(), state);
            }
        }
    }

    normalize(&data);
    return data;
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
        return true;
    }
    QByteArray raw;
    QString readError;
    if (!readRegularFileBounded(path, kMaxConfigFileBytes, &raw, &readError)) {
        if (error) {
            *error = QStringLiteral("无法读取配置文件 %1：%2").arg(path, readError);
        }
        return false;
    }

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error) {
            *error = QStringLiteral("配置文件 %1 格式无效：%2")
                         .arg(path, parseError.error != QJsonParseError::NoError
                                        ? parseError.errorString()
                                        : QStringLiteral("根节点不是 JSON 对象"));
        }
        return false;
    }

    *out = fromJson(doc.object(), warnings, omittedWarnings);
    return true;
}

bool save(const QString &configDir, const AppConfigData &data, QString *error)
{
    if (error)
        error->clear();

    if (!QDir().mkpath(configDir)) {
        if (error)
            *error = QStringLiteral("无法创建配置目录 %1").arg(configDir);
        return false;
    }

    const QString path = configFilePath(configDir);
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error)
            *error = QStringLiteral("无法写入配置文件 %1：%2").arg(path, file.errorString());
        return false;
    }
    if (!file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
        if (error)
            *error = QStringLiteral("无法设置配置文件权限 %1：%2").arg(path, file.errorString());
        file.cancelWriting();
        return false;
    }
    const QByteArray payload = QJsonDocument(toJson(data)).toJson(QJsonDocument::Indented);
    if (file.write(payload) != payload.size()) {
        if (error)
            *error = QStringLiteral("写入配置文件失败：%1").arg(file.errorString());
        file.cancelWriting();
        return false;
    }
    if (!file.commit()) {
        if (error)
            *error = QStringLiteral("保存配置文件失败：%1").arg(file.errorString());
        return false;
    }
    return true;
}

} // namespace ConfigStore
} // namespace zerminal
