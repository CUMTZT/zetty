#include "app/ConfigRepository.h"

#include "core/ConfigStore.h"
#include "core/Logging.h"

#include <QDir>

namespace zerminal {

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
    data_.appearance = updated.appearance;
    data_.terminal = updated.terminal;
    data_.sftp = updated.sftp;
    data_.ssh = updated.ssh;
    data_.session = updated.session;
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

} // namespace zerminal
