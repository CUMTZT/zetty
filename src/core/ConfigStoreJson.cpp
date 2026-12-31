#include "core/ConfigStore.h"
#include "core/ConfigStoreInternal.h"

#include <QJsonArray>
#include <QJsonValue>
#include <QCoreApplication>

namespace zetty {
namespace ConfigStore {

namespace {

using namespace ::zetty::ConfigStoreInternal;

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
    if (request.isLocal && !request.wslDistribution.isEmpty())
        o.insert(QStringLiteral("wslDistribution"), request.wslDistribution);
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
        return SessionRequest::local(readString(o, "wslDistribution"));
    SessionRequest request = SessionRequest::ssh(readString(o, "profile"));
    request.remoteDirectory = readString(o, "remoteDirectory");
    return request;
}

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
                            QCoreApplication::translate("zetty", "已忽略格式不正确的会话布局节点"));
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
                            QCoreApplication::translate("zetty", "已忽略未知的会话布局节点类型"));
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
} // namespace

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
    appearance.insert(QStringLiteral("showStatusBar"), data.appearance.showStatusBar);
    appearance.insert(QStringLiteral("language"), data.appearance.language);
    root.insert(QStringLiteral("appearance"), appearance);

    QJsonObject terminal;
    if (!data.terminal.defaultWslDistribution.isEmpty())
        terminal.insert(QStringLiteral("defaultWslDistribution"), data.terminal.defaultWslDistribution);
    if (!data.terminal.wslWorkingDirectory.isEmpty())
        terminal.insert(QStringLiteral("wslWorkingDirectory"), data.terminal.wslWorkingDirectory);
    terminal.insert(QStringLiteral("shell"), data.terminal.shell);
    terminal.insert(QStringLiteral("workingDirectory"), data.terminal.workingDirectory);
    terminal.insert(QStringLiteral("scrollback"), data.terminal.scrollbackLines);
    terminal.insert(QStringLiteral("copyOnSelect"), data.terminal.copyOnSelect);
    terminal.insert(QStringLiteral("rightClickPaste"), data.terminal.rightClickPaste);
    terminal.insert(QStringLiteral("stickyCommandHeader"),
                    data.terminal.stickyCommandHeader);
    terminal.insert(QStringLiteral("allowOsc52Clipboard"),
                    data.terminal.allowOsc52Clipboard);
    if (data.terminal.localProxyEnabled
        || data.terminal.localProxyHost != QLatin1String("127.0.0.1")
        || data.terminal.localProxyPort != 17891
        || data.terminal.localProxyType != ProxyType::Http
        || data.terminal.localProxyNoProxy != QLatin1String("localhost,127.0.0.1,::1")) {
        QJsonObject localProxy;
        localProxy.insert(QStringLiteral("enabled"), data.terminal.localProxyEnabled);
        localProxy.insert(QStringLiteral("type"), proxyTypeToString(data.terminal.localProxyType));
        localProxy.insert(QStringLiteral("host"), data.terminal.localProxyHost);
        localProxy.insert(QStringLiteral("port"), data.terminal.localProxyPort);
        localProxy.insert(QStringLiteral("noProxy"), data.terminal.localProxyNoProxy);
        terminal.insert(QStringLiteral("localProxy"), localProxy);
    }
    root.insert(QStringLiteral("terminal"), terminal);

    QJsonObject sftp;
    sftp.insert(QStringLiteral("sortField"),
                sftpSortFieldToString(data.sftp.sortField));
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
    window.insert(QStringLiteral("hostTreeOpen"), data.window.hostTreeOpen);
    window.insert(QStringLiteral("hostTreeWidth"), data.window.hostTreeWidth);
    window.insert(QStringLiteral("collapsedProfileGroups"),
                  stringListToJson(data.window.collapsedProfileGroups));
    root.insert(QStringLiteral("window"), window);

    QJsonObject vault;
    vault.insert(QStringLiteral("autoLockMinutes"), data.vault.autoLockMinutes);
    vault.insert(QStringLiteral("clipboardClearSeconds"), data.vault.clipboardClearSeconds);
    vault.insert(QStringLiteral("showStatusBarIndicator"), data.vault.showStatusBarIndicator);
    root.insert(QStringLiteral("vault"), vault);

    QJsonArray identitiesArray;
    for (const CredentialIdentity &ci : data.credentialIdentities) {
        QJsonObject o;
        o.insert(QStringLiteral("id"), ci.id);
        o.insert(QStringLiteral("name"), ci.name);
        o.insert(QStringLiteral("username"), ci.username);
        o.insert(QStringLiteral("authMethod"), sshAuthMethodToString(ci.authMethod));
        o.insert(QStringLiteral("identityFile"), ci.identityFile);
        identitiesArray.append(o);
    }
    if (!identitiesArray.isEmpty())
        root.insert(QStringLiteral("credentialIdentities"), identitiesArray);

    QJsonArray jumpsArray;
    for (const JumpHost &j : data.jumpHosts) {
        QJsonObject o;
        o.insert(QStringLiteral("id"), j.id);
        o.insert(QStringLiteral("name"), j.name);
        o.insert(QStringLiteral("host"), j.host);
        o.insert(QStringLiteral("user"), j.user);
        o.insert(QStringLiteral("port"), j.port);
        o.insert(QStringLiteral("identityFile"), j.identityFile);
        o.insert(QStringLiteral("authMethod"), sshAuthMethodToString(j.authMethod));
        if (!j.credentialIdentityId.isEmpty())
            o.insert(QStringLiteral("credentialIdentity"), j.credentialIdentityId);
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
        o.insert(QStringLiteral("backend"), sshBackendToString(p.backend));
        o.insert(QStringLiteral("authMethod"), sshAuthMethodToString(p.authMethod));
        if (!p.credentialIdentityId.isEmpty())
            o.insert(QStringLiteral("credentialIdentity"), p.credentialIdentityId);
        o.insert(QStringLiteral("jumpHosts"), stringListToJson(p.jumpHostIds));
        if (p.proxy.isEnabled()) {
            QJsonObject proxyObj;
            proxyObj.insert(QStringLiteral("type"), proxyTypeToString(p.proxy.type));
            proxyObj.insert(QStringLiteral("host"), p.proxy.host);
            proxyObj.insert(QStringLiteral("port"), p.proxy.port);
            proxyObj.insert(QStringLiteral("authEnabled"), p.proxy.authEnabled);
            if (!p.proxy.username.isEmpty())
                proxyObj.insert(QStringLiteral("username"), p.proxy.username);
            o.insert(QStringLiteral("proxy"), proxyObj);
        }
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
        o.insert(QStringLiteral("type"), tunnelTypeToString(t.type));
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
    data.appearance.showStatusBar =
        readBool(appearance, "showStatusBar", data.appearance.showStatusBar);
    data.appearance.language =
        readString(appearance, "language", data.appearance.language);

    const QJsonObject terminal = object.value(QStringLiteral("terminal")).toObject();
    data.terminal.defaultWslDistribution = readString(terminal, "defaultWslDistribution");
    data.terminal.wslWorkingDirectory = readString(terminal, "wslWorkingDirectory");
    data.terminal.shell = readString(terminal, "shell");
    data.terminal.workingDirectory = readString(terminal, "workingDirectory");
    data.terminal.scrollbackLines = readInt(terminal, "scrollback", data.terminal.scrollbackLines);
    data.terminal.copyOnSelect = readBool(terminal, "copyOnSelect", false);
    data.terminal.rightClickPaste = readBool(terminal, "rightClickPaste", false);
    data.terminal.stickyCommandHeader =
        readBool(terminal, "stickyCommandHeader", true);
    data.terminal.allowOsc52Clipboard =
        readBool(terminal, "allowOsc52Clipboard", false);
    const QJsonValue localProxyValue = terminal.value(QStringLiteral("localProxy"));
    if (localProxyValue.isObject()) {
        const QJsonObject lp = localProxyValue.toObject();
        data.terminal.localProxyEnabled = readBool(lp, "enabled", false);
        data.terminal.localProxyType = proxyTypeFromString(
            readString(lp, "type", QStringLiteral("http")));
        data.terminal.localProxyHost =
            readString(lp, "host", data.terminal.localProxyHost);
        data.terminal.localProxyPort =
            readInt(lp, "port", data.terminal.localProxyPort);
        data.terminal.localProxyNoProxy =
            readString(lp, "noProxy", data.terminal.localProxyNoProxy);
    }
    if (sourceVersion < 3) {
        data.terminal.copyOnSelect = false;
        data.terminal.rightClickPaste = false;
        data.terminal.allowOsc52Clipboard = false;
    }

    const QJsonObject sftp = object.value(QStringLiteral("sftp")).toObject();
    data.sftp.sortField = sftpSortFieldFromString(
        readString(sftp, "sortField", sftpSortFieldToString(data.sftp.sortField)));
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
    data.window.hostTreeOpen = readBool(window, "hostTreeOpen", false);
    data.window.hostTreeWidth =
        readInt(window, "hostTreeWidth", kHostTreeWidthDefault);
    data.window.collapsedProfileGroups =
        readStringList(window.value(QStringLiteral("collapsedProfileGroups")));

    const QJsonObject vault = object.value(QStringLiteral("vault")).toObject();
    data.vault.autoLockMinutes = readInt(vault, "autoLockMinutes", 15);
    data.vault.clipboardClearSeconds = readInt(vault, "clipboardClearSeconds", 30);
    data.vault.showStatusBarIndicator = readBool(vault, "showStatusBarIndicator", true);

    const QJsonValue identitiesValue =
        object.value(QStringLiteral("credentialIdentities"));
    if (identitiesValue.isArray()) {
        for (const QJsonValue &value : identitiesValue.toArray()) {
            if (!value.isObject()) {
                appendConfigWarning(warnings, omittedWarnings,
                                    QCoreApplication::translate("zetty", "已忽略一个格式不正确的凭据身份条目"));
                continue;
            }
            const QJsonObject o = value.toObject();
            CredentialIdentity ci;
            ci.id = readString(o, "id");
            ci.name = readString(o, "name");
            ci.username = readString(o, "username");
            ci.authMethod = sshAuthMethodFromString(
                readString(o, "authMethod", QStringLiteral("auto")));
            ci.identityFile = readString(o, "identityFile");
            data.credentialIdentities.append(ci);
        }
    }

    const QJsonValue jumpsValue = object.value(QStringLiteral("jumpHosts"));
    if (jumpsValue.isArray()) {
        const QJsonArray array = jumpsValue.toArray();
        for (const QJsonValue &value : array) {
            if (!value.isObject()) {
                appendConfigWarning(warnings, omittedWarnings, QCoreApplication::translate("zetty", "已忽略一个格式不正确的跳板机条目"));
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
            j.authMethod = sshAuthMethodFromString(
                readString(o, "authMethod", QStringLiteral("auto")));
            j.credentialIdentityId = readString(o, "credentialIdentity");
            data.jumpHosts.append(j);
        }
    }

    const QJsonValue profilesValue = object.value(QStringLiteral("profiles"));
    if (profilesValue.isArray()) {
        const QJsonArray array = profilesValue.toArray();
        for (const QJsonValue &value : array) {
            if (!value.isObject()) {
                appendConfigWarning(warnings, omittedWarnings, QCoreApplication::translate("zetty", "已忽略一个格式不正确的 SSH 主机条目"));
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
            p.backend = sshBackendFromString(
                readString(o, "backend", QStringLiteral("openssh")));
            p.authMethod = sshAuthMethodFromString(
                readString(o, "authMethod", QStringLiteral("auto")));
            p.credentialIdentityId = readString(o, "credentialIdentity");
            const QJsonValue proxyValue = o.value(QStringLiteral("proxy"));
            if (proxyValue.isObject()) {
                const QJsonObject proxyObj = proxyValue.toObject();
                p.proxy.type = proxyTypeFromString(
                    readString(proxyObj, "type", QStringLiteral("none")));
                p.proxy.host = readString(proxyObj, "host");
                p.proxy.port = readInt(proxyObj, "port", defaultProxyPort(p.proxy.type));
                p.proxy.authEnabled = readBool(proxyObj, "authEnabled", false);
                p.proxy.username = readString(proxyObj, "username");
            }
            data.profiles.append(p);
        }
    }

    data.recentProfileIds = readStringList(object.value(QStringLiteral("recentProfiles")));

    const QJsonValue tunnelsValue = object.value(QStringLiteral("tunnels"));
    if (tunnelsValue.isArray()) {
        const QJsonArray array = tunnelsValue.toArray();
        for (const QJsonValue &value : array) {
            if (!value.isObject()) {
                appendConfigWarning(warnings, omittedWarnings, QCoreApplication::translate("zetty", "已忽略一个格式不正确的 SSH 隧道条目"));
                continue;
            }
            const QJsonObject o = value.toObject();
            SshTunnel t;
            t.id = readString(o, "id");
            t.name = readString(o, "name");
            t.profileId = readString(o, "profile");
            t.type = tunnelTypeFromString(readString(o, "type", QStringLiteral("local")));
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

} // namespace ConfigStore
} // namespace zetty
