#include "core/ConfigStore.h"
#include "core/ConfigStoreInternal.h"
#include "core/I18n.h"
#include "core/Logging.h"
#include "core/ShortcutModel.h"
#include "core/SshValidation.h"

#include <QHash>
#include <QtMath>
#include <QCoreApplication>

namespace zetty {
namespace ConfigStoreInternal {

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
            result.node.request = SessionRequest::local(input.request.wslDistribution);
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
} // namespace ConfigStoreInternal

namespace ConfigStore {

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
    a.language = I18n::normalizeLanguage(a.language);

    TerminalSettings &t = data->terminal;
    t.defaultWslDistribution = t.defaultWslDistribution.trimmed();
    t.wslWorkingDirectory = t.wslWorkingDirectory.trimmed();
    t.shell = t.shell.trimmed();
    t.workingDirectory = t.workingDirectory.trimmed();
    if (t.localProxyType == ProxyType::None) {
        t.localProxyType = ProxyType::Http;
        t.localProxyEnabled = false;
    }
    t.localProxyHost = normalizeProxyHost(t.localProxyHost);
    if (!isValidProxyHost(t.localProxyHost)) {
        t.localProxyHost = QStringLiteral("127.0.0.1");
        t.localProxyEnabled = false;
    }
    if (!isValidSshPort(t.localProxyPort))
        t.localProxyPort = t.localProxyType == ProxyType::Socks5 ? 1080 : 17891;
    t.localProxyNoProxy.remove(QLatin1Char('\r'));
    t.localProxyNoProxy.remove(QLatin1Char('\n'));
    t.localProxyNoProxy.remove(QChar(0));
    t.localProxyNoProxy = t.localProxyNoProxy.trimmed();
    t.scrollbackLines = qBound(100, t.scrollbackLines, 200000);

    SftpSettings &sftp = data->sftp;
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
    data->vault.autoLockMinutes = data->vault.autoLockMinutes <= 0
        ? 0
        : qBound(1, data->vault.autoLockMinutes, 240);
    data->vault.clipboardClearSeconds = data->vault.clipboardClearSeconds <= 0
        ? 0
        : qBound(5, data->vault.clipboardClearSeconds, 300);
    data->session.reconnectAttempts = qBound(1, data->session.reconnectAttempts, 10);
    data->session.reconnectInterval = qBound(1, data->session.reconnectInterval, 60);

    WindowSettings &w = data->window;
    w.width = qBound(720, w.width, 10000);
    w.height = qBound(460, w.height, 10000);
    w.hostTreeWidth = qBound(kHostTreeWidthMin, w.hostTreeWidth,
                             kHostTreeWidthMax);
    QStringList collapsedProfileGroups;
    QSet<QString> collapsedProfileGroupSet;
    for (const QString &rawGroup : w.collapsedProfileGroups) {
        const QString normalized = normalizedProfileGroup(rawGroup);
        if (normalized.isEmpty())
            continue;
        QStringList foldedSegments;
        for (const QString &segment : profileGroupSegments(normalized))
            foldedSegments.append(segment.toCaseFolded());
        const QString key = foldedSegments.join(QLatin1Char('/'));
        if (key.isEmpty() || collapsedProfileGroupSet.contains(key))
            continue;
        collapsedProfileGroupSet.insert(key);
        collapsedProfileGroups.append(key);
        if (collapsedProfileGroups.size() >= kMaxCollapsedProfileGroups)
            break;
    }
    w.collapsedProfileGroups = collapsedProfileGroups;

    QSet<QString> ids;

    QSet<QString> identityIds;
    QVector<CredentialIdentity> identities;
    identities.reserve(data->credentialIdentities.size());
    for (CredentialIdentity ci : data->credentialIdentities) {
        ci.id = ci.id.trimmed();
        ci.name = ci.name.trimmed();
        ci.username = ci.username.trimmed();
        ci.identityFile = ci.identityFile.trimmed();
        if (ci.name.isEmpty() && ci.username.isEmpty() && ci.identityFile.isEmpty())
            continue;
        if (ci.id.isEmpty() || identityIds.contains(ci.id))
            ci.id = newId();
        identityIds.insert(ci.id);
        if (ci.name.isEmpty())
            ci.name = ci.username.isEmpty() ? QCoreApplication::translate("zetty", "未命名身份") : ci.username;
        identities.append(ci);
    }
    data->credentialIdentities = identities;

    QVector<JumpHost> jumpHosts;
    jumpHosts.reserve(data->jumpHosts.size());
    for (JumpHost j : data->jumpHosts) {
        j.id = j.id.trimmed();
        j.name = j.name.trimmed();
        j.host = j.host.trimmed();
        j.user = j.user.trimmed();
        j.identityFile = j.identityFile.trimmed();
        j.credentialIdentityId = j.credentialIdentityId.trimmed();
        if (!identityIds.contains(j.credentialIdentityId))
            j.credentialIdentityId.clear();
        if (j.host.isEmpty())
            continue;
        if (j.id.isEmpty() || ids.contains(j.id))
            j.id = newId();
        ids.insert(j.id);
        if (j.name.isEmpty())
            j.name = j.host;
        if (j.port <= 0 || j.port > 65535)
            j.port = 22;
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
        p.group = normalizedProfileGroup(p.group);
        p.host = p.host.trimmed();
        p.user = p.user.trimmed();
        p.identityFile = p.identityFile.trimmed();
        p.extraArgs = p.extraArgs.trimmed();
        p.credentialIdentityId = p.credentialIdentityId.trimmed();
        if (!identityIds.contains(p.credentialIdentityId))
            p.credentialIdentityId.clear();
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
        p.proxy.host = normalizeProxyHost(p.proxy.host);
        p.proxy.username = p.proxy.username.trimmed();
        if (!p.proxy.isEnabled()) {
            p.proxy = ProxyConfig{};
        } else if (!isValidProxyHost(p.proxy.host)
                   || !isValidSshPort(p.proxy.port)) {
            qCWarning(lcConfig) << "Ignoring invalid proxy configuration for profile"
                                << p.name;
            p.proxy = ProxyConfig{};
        } else if (!p.proxy.authEnabled) {
            p.proxy.username.clear();
        } else if (!isValidProxyUsername(p.proxy.username, p.proxy.type)) {
            qCWarning(lcConfig) << "Ignoring invalid proxy username for profile"
                                << p.name;
            p.proxy.authEnabled = false;
            p.proxy.username.clear();
        }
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
        t.listenAddress = t.listenAddress.trimmed();
        t.targetHost = t.targetHost.trimmed();
        t.socksUsername = t.socksUsername.trimmed();
        if (!profileIds.contains(t.profileId))
            continue;
        if (t.type == TunnelType::Unknown)
            continue;
        if (t.listenPort < 1 || t.listenPort > 65535)
            continue;
        if (t.type == TunnelType::Dynamic) {
            t.targetHost.clear();
            t.targetPort = 0;
            if (t.socksUsername.toUtf8().size() > 255)
                t.socksUsername.clear();
        } else if (t.targetHost.isEmpty() || t.targetPort < 1 || t.targetPort > 65535) {
            continue;
        }
        if (t.type != TunnelType::Dynamic)
            t.socksUsername.clear();
        if (t.id.isEmpty() || tunnelIds.contains(t.id))
            t.id = newId();
        tunnelIds.insert(t.id);
        if (t.name.isEmpty()) {
            if (t.type == TunnelType::Dynamic)
                t.name = QStringLiteral("SOCKS %1").arg(t.listenPort);
            else if (t.type == TunnelType::Remote)
                t.name = QCoreApplication::translate("zetty", "远程转发 %1").arg(t.listenPort);
            else
                t.name = QCoreApplication::translate("zetty", "本地转发 %1").arg(t.listenPort);
        }
        tunnels.append(t);
        if (tunnels.size() >= 128)
            break;
    }
    data->tunnels = tunnels;

    // Group path segments are folder identifiers in the tree, so merge case
    // variants consistently at every depth.
    QHash<QString, QString> canonicalSegments;
    for (SshProfile &p : data->profiles) {
        if (p.group.isEmpty())
            continue;
        QStringList segments = profileGroupSegments(p.group);
        QStringList canonical;
        QString keyPrefix;
        for (const QString &segment : segments) {
            const QString lower = segment.toCaseFolded();
            keyPrefix = keyPrefix.isEmpty() ? lower : keyPrefix + QLatin1Char('/') + lower;
            const auto it = canonicalSegments.constFind(keyPrefix);
            if (it != canonicalSegments.constEnd())
                canonical.append(it.value());
            else {
                canonicalSegments.insert(keyPrefix, segment);
                canonical.append(segment);
            }
        }
        p.group = canonical.join(QLatin1Char('/'));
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
    SessionLayoutState cleanedSession;
    int paneCount = 0;
    for (const SessionTabState &tab : data->savedSession.tabs) {
        if (cleanedSession.tabs.size() >= ConfigStoreInternal::kMaxLayoutTabs)
            break;
        const ConfigStoreInternal::CleanNodeResult clean =
            ConfigStoreInternal::sanitizeSessionNode(tab.root, 0, &paneCount, profileIds);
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

} // namespace ConfigStore
} // namespace zetty
