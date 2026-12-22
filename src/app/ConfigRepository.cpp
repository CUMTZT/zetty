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

AppConfigData ConfigRepository::launchConfig() const
{
    if (ephemeralProfiles_.isEmpty())
        return data_;
    AppConfigData merged = data_;
    for (auto it = ephemeralProfiles_.constBegin(); it != ephemeralProfiles_.constEnd(); ++it) {
        bool exists = false;
        for (const SshProfile &profile : data_.profiles) {
            if (profile.id == it.key()) {
                exists = true;
                break;
            }
        }
        if (!exists)
            merged.profiles.append(it.value());
    }
    return merged;
}

} // namespace zerminal
