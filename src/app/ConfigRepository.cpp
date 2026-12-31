#include "app/ConfigRepository.h"

#include "core/ConfigStore.h"
#include "core/Logging.h"
#include "core/QtCompat.h"

#include <QDir>
#include <QCoreApplication>

namespace zetty {

ConfigRepository::ConfigRepository(const QString &configDir, const AppConfigData &initial,
                                   QObject *parent)
    : QObject(parent)
    , configDir_(QDir::cleanPath(configDir))
    , data_(initial)
{
    ConfigStore::normalize(&data_);
}

void ConfigRepository::applySettings(const AppConfigData &updated)
{
    const QStringList previousRecent = data_.recentProfileIds;
    data_.appearance = updated.appearance;
    data_.terminal = updated.terminal;
    data_.sftp = updated.sftp;
    data_.ssh = updated.ssh;
    data_.vault = updated.vault;
    data_.session = updated.session;
    data_.credentialIdentities = updated.credentialIdentities;
    data_.profiles = updated.profiles;
    data_.jumpHosts = updated.jumpHosts;
    data_.tunnels = updated.tunnels;
    data_.shortcuts = updated.shortcuts;
    ConfigStore::normalize(&data_);
    qCDebug(lcConfig) << "Applied settings: profiles=" << data_.profiles.size()
                      << "tunnels=" << data_.tunnels.size();
    emit appearanceChanged(data_.appearance);
    emit terminalSettingsChanged(data_.terminal);
    emit sftpSettingsChanged(data_.sftp);
    emit sessionSettingsChanged(data_.session);
    emit shortcutsChanged(data_.shortcuts);
    emit profilesChanged();
    if (data_.recentProfileIds != previousRecent)
        emit recentProfilesChanged();
    emit tunnelsChanged();
}

void ConfigRepository::normalize()
{
    ConfigStore::normalize(&data_);
}

bool ConfigRepository::save(QString *error) const
{
    const bool ok = ConfigStore::save(configDir_, data_, error);
    if (!ok) {
        qCWarning(lcConfig) << "Failed to save config:"
                            << (error ? *error : QString());
    }
    return ok;
}

void ConfigRepository::registerEphemeralProfile(const SshProfile &profile)
{
    if (!profile.id.isEmpty())
        ephemeralProfiles_.insert(profile.id, profile);
}

void ConfigRepository::removeEphemeralProfile(const QString &profileId)
{
    ephemeralProfiles_.remove(profileId);
}

void ConfigRepository::pruneEphemeralProfiles(const QSet<QString> &referencedIds)
{
    if (ephemeralProfiles_.isEmpty())
        return;
    for (auto it = ephemeralProfiles_.begin(); it != ephemeralProfiles_.end();) {
        if (!referencedIds.contains(it.key()))
            it = ephemeralProfiles_.erase(it);
        else
            ++it;
    }
}

const SshProfile *ConfigRepository::findProfile(const QString &id) const
{
    for (const SshProfile &profile : data_.profiles) {
        if (profile.id == id)
            return &profile;
    }
    const auto it = ephemeralProfiles_.constFind(id);
    return it != ephemeralProfiles_.constEnd() ? &it.value() : nullptr;
}

const JumpHost *ConfigRepository::findJumpHost(const QString &id) const
{
    for (const JumpHost &jump : data_.jumpHosts) {
        if (jump.id == id)
            return &jump;
    }
    return nullptr;
}

bool ConfigRepository::addProfile(const SshProfile &profile)
{
    SshProfile prepared = profile;
    prepared.id = prepared.id.trimmed();
    if (prepared.id.isEmpty())
        prepared.id = ConfigStore::newId();
    for (const SshProfile &existing : data_.profiles) {
        if (existing.id == prepared.id)
            return false;
    }
    const AppConfigData previous = data_;
    data_.profiles.append(prepared);
    ConfigStore::normalize(&data_);
    bool found = false;
    for (const SshProfile &saved : data_.profiles) {
        if (saved.id == prepared.id) {
            found = true;
            break;
        }
    }
    if (!found) {
        data_ = previous;
        return false;
    }
    emit profilesChanged();
    if (data_.recentProfileIds != previous.recentProfileIds)
        emit recentProfilesChanged();
    return true;
}

bool ConfigRepository::updateProfile(const QString &profileId,
                                     const SshProfile &updated)
{
    int index = -1;
    for (int i = 0; i < data_.profiles.size(); ++i) {
        if (data_.profiles.at(i).id == profileId) {
            index = i;
            break;
        }
    }
    if (index < 0)
        return false;
    SshProfile prepared = updated;
    prepared.id = profileId;
    const AppConfigData previous = data_;
    data_.profiles[index] = prepared;
    ConfigStore::normalize(&data_);
    bool found = false;
    for (const SshProfile &saved : data_.profiles) {
        if (saved.id == profileId) {
            found = true;
            break;
        }
    }
    if (!found) {
        data_ = previous;
        return false;
    }
    emit profilesChanged();
    if (data_.recentProfileIds != previous.recentProfileIds)
        emit recentProfilesChanged();
    return true;
}

bool ConfigRepository::removeProfile(const QString &profileId)
{
    const AppConfigData previous = data_;
    bool removedProfile = false;
    for (int i = data_.profiles.size() - 1; i >= 0; --i) {
        if (data_.profiles.at(i).id == profileId) {
            data_.profiles.removeAt(i);
            removedProfile = true;
        }
    }
    if (!removedProfile)
        return false;
    bool removedTunnels = false;
    for (int i = data_.tunnels.size() - 1; i >= 0; --i) {
        if (data_.tunnels.at(i).profileId == profileId) {
            data_.tunnels.removeAt(i);
            removedTunnels = true;
        }
    }
    ConfigStore::normalize(&data_);
    emit profilesChanged();
    if (removedTunnels)
        emit tunnelsChanged();
    if (data_.recentProfileIds != previous.recentProfileIds)
        emit recentProfilesChanged();
    return true;
}

bool ConfigRepository::renameProfileGroup(const QString &group,
                                          const QString &newGroup,
                                          QString *error)
{
    const auto setError = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    if (error)
        error->clear();
    const QStringList fromSegments = ConfigStore::profileGroupSegments(group);
    if (fromSegments.isEmpty())
        return setError(QCoreApplication::translate("zetty", "原分组路径无效。"));

    // Validate the target path before ConfigStore::normalize() can silently
    // truncate it or descendants to the 8-level / 128-character limits.
    QString rawTarget = newGroup.trimmed();
    rawTarget.replace(QLatin1Char('\\'), QLatin1Char('/'));
    QStringList toSegments;
    const QStringList rawParts =
        rawTarget.split(QLatin1Char('/'), ZETTY_SKIP_EMPTY_PARTS);
    for (const QString &rawPart : rawParts) {
        QString part = rawPart.trimmed();
        if (part.isEmpty() || part == QLatin1String(".") || part == QLatin1String(".."))
            continue;
        if (part.compare(QCoreApplication::translate("zetty", "未分组"), Qt::CaseInsensitive) == 0)
            continue;
        if (part.size() > 48)
            return setError(QCoreApplication::translate("zetty", "分组名称不能超过 48 个字符。"));
        toSegments.append(part);
        if (toSegments.size() > 8)
            return setError(QCoreApplication::translate("zetty", "分组路径最多支持 8 层。"));
    }
    if (toSegments.isEmpty())
        return setError(QCoreApplication::translate("zetty", "目标分组路径无效。"));
    if (toSegments.join(QLatin1Char('/')).size() > 128)
        return setError(QCoreApplication::translate("zetty", "分组路径不能超过 128 个字符。"));
    bool samePath = fromSegments == toSegments;
    if (samePath)
        return setError(QCoreApplication::translate("zetty", "分组名称未变化。"));

    QVector<QPair<int, QString>> updates;
    for (int index = 0; index < data_.profiles.size(); ++index) {
        const SshProfile &profile = data_.profiles.at(index);
        const QStringList segments = ConfigStore::profileGroupSegments(profile.group);
        if (segments.size() < fromSegments.size())
            continue;
        bool matchesPrefix = true;
        for (int i = 0; i < fromSegments.size(); ++i) {
            if (segments.at(i).compare(fromSegments.at(i), Qt::CaseInsensitive) != 0) {
                matchesPrefix = false;
                break;
            }
        }
        if (!matchesPrefix)
            continue;
        QStringList replaced = toSegments;
        for (int i = fromSegments.size(); i < segments.size(); ++i)
            replaced.append(segments.at(i));
        if (replaced.size() > 8) {
            return setError(
                QCoreApplication::translate("zetty", "重命名后的子分组路径超过 8 层，请缩短目标分组名称。"));
        }
        const QString candidate = replaced.join(QLatin1Char('/'));
        if (candidate.size() > 128) {
            return setError(
                QCoreApplication::translate("zetty", "重命名后的子分组路径超过 128 个字符，请缩短目标分组名称。"));
        }
        updates.append(qMakePair(index, candidate));
    }
    if (updates.isEmpty())
        return setError(QCoreApplication::translate("zetty", "找不到要重命名的分组。"));

    const AppConfigData previous = data_;
    for (const auto &update : updates)
        data_.profiles[update.first].group = update.second;
    ConfigStore::normalize(&data_);
    emit profilesChanged();
    if (data_.recentProfileIds != previous.recentProfileIds)
        emit recentProfilesChanged();
    return true;
}

void ConfigRepository::rememberRecentProfile(const QString &profileId)
{
    const QStringList previous = data_.recentProfileIds;
    ConfigStore::rememberRecentProfile(&data_, profileId);
    if (data_.recentProfileIds != previous)
        emit recentProfilesChanged();
}

void ConfigRepository::clearRecentProfiles()
{
    if (data_.recentProfileIds.isEmpty())
        return;
    data_.recentProfileIds.clear();
    emit recentProfilesChanged();
}

const SshTunnel *ConfigRepository::findTunnel(const QString &id) const
{
    for (const SshTunnel &tunnel : data_.tunnels) {
        if (tunnel.id == id)
            return &tunnel;
    }
    return nullptr;
}

bool ConfigRepository::addTunnel(const SshTunnel &tunnel)
{
    SshTunnel prepared = tunnel;
    prepared.id = prepared.id.trimmed();
    if (prepared.id.isEmpty() || findTunnel(prepared.id))
        return false;
    const QVector<SshTunnel> previousTunnels = data_.tunnels;
    data_.tunnels.append(prepared);
    ConfigStore::normalize(&data_);
    if (!findTunnel(prepared.id)) {
        data_.tunnels = previousTunnels;
        return false;
    }
    emit tunnelsChanged();
    return true;
}

bool ConfigRepository::updateTunnel(const QString &tunnelId, const SshTunnel &updated)
{
    const QString normalizedId = tunnelId.trimmed();
    if (normalizedId.isEmpty())
        return false;
    int index = -1;
    for (int i = 0; i < data_.tunnels.size(); ++i) {
        if (data_.tunnels.at(i).id == normalizedId) {
            index = i;
            break;
        }
    }
    if (index < 0)
        return false;
    SshTunnel prepared = updated;
    prepared.id = normalizedId;
    const QVector<SshTunnel> previousTunnels = data_.tunnels;
    data_.tunnels[index] = prepared;
    ConfigStore::normalize(&data_);
    if (!findTunnel(normalizedId)) {
        data_.tunnels = previousTunnels;
        return false;
    }
    emit tunnelsChanged();
    return true;
}

bool ConfigRepository::removeTunnel(const QString &tunnelId)
{
    const QString normalizedId = tunnelId.trimmed();
    bool removed = false;
    for (int i = data_.tunnels.size() - 1; i >= 0; --i) {
        if (data_.tunnels.at(i).id == normalizedId) {
            data_.tunnels.removeAt(i);
            removed = true;
        }
    }
    if (!removed)
        return false;
    ConfigStore::normalize(&data_);
    emit tunnelsChanged();
    return true;
}

} // namespace zetty
