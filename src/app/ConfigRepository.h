#pragma once

#include "core/Models.h"
#include "core/ProfileResolver.h"

#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>

namespace zerminal {

/// Owns the live AppConfigData and ephemeral quick-connect profiles with
/// domain-scoped change signals so views do not mutate or copy raw config
/// structures directly across the codebase.
class ConfigRepository : public QObject, public IProfileResolver {
    Q_OBJECT

public:
    explicit ConfigRepository(const QString &configDir, const AppConfigData &initial,
                              QObject *parent = nullptr);

    const QString &configDir() const { return configDir_; }
    const AppConfigData &data() const { return data_; }
    AppConfigData &mutableData() { return data_; }

    const TerminalSettings &terminalSettings() const override
    {
        return data_.terminal;
    }
    const SshSettings &sshSettings() const override { return data_.ssh; }
    const SshProfile *findProfile(const QString &id) const override;
    const JumpHost *findJumpHost(const QString &id) const override;
    const SshTunnel *findTunnel(const QString &id) const;

    /// Profile mutations are scoped here so the host sidebar and selector can
    /// observe changes through profilesChanged()/recentProfilesChanged().
    bool addProfile(const SshProfile &profile);
    bool updateProfile(const QString &profileId, const SshProfile &updated);
    bool removeProfile(const QString &profileId);
    bool renameProfileGroup(const QString &group, const QString &newGroup,
                            QString *error = nullptr);
    void rememberRecentProfile(const QString &profileId);
    void clearRecentProfiles();

    /// Tunnel mutations are scoped here so non-modal editors never hold or
    /// mutate a raw AppConfigData pointer.  Each method normalizes and emits
    /// tunnelsChanged().
    bool addTunnel(const SshTunnel &tunnel);
    bool updateTunnel(const QString &tunnelId, const SshTunnel &updated);
    bool removeTunnel(const QString &tunnelId);

    /// Applies settings pages from SettingsDialog, normalizes, and emits
    /// domain-scoped signals for changed sections.
    void applySettings(const AppConfigData &updated);
    void normalize();
    bool save(QString *error = nullptr) const;

    void registerEphemeralProfile(const SshProfile &profile);
    void removeEphemeralProfile(const QString &profileId);
    void pruneEphemeralProfiles(const QSet<QString> &referencedIds);
    bool hasEphemeralProfiles() const { return !ephemeralProfiles_.isEmpty(); }

signals:
    void appearanceChanged(const AppearanceSettings &appearance);
    void terminalSettingsChanged(const TerminalSettings &terminal);
    void sftpSettingsChanged(const SftpSettings &sftp);
    void sessionSettingsChanged(const SessionSettings &session);
    void shortcutsChanged(const QMap<QString, ShortcutState> &shortcuts);
    void profilesChanged();
    void recentProfilesChanged();
    void tunnelsChanged();

private:
    QString configDir_;
    AppConfigData data_;
    QHash<QString, SshProfile> ephemeralProfiles_;
};

} // namespace zerminal
