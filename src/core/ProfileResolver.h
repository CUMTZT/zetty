#pragma once

#include "core/Models.h"

#include <QString>

namespace zerminal {

/// Read-only access to the configuration needed to resolve a session.
/// Consumers such as SessionLauncher use this interface instead of copying
/// the full AppConfigData (and merging ephemeral profiles) on every launch.
class IProfileResolver {
public:
    virtual ~IProfileResolver() = default;

    virtual const TerminalSettings &terminalSettings() const = 0;
    virtual const SshSettings &sshSettings() const = 0;
    virtual const SshProfile *findProfile(const QString &id) const = 0;
    virtual const JumpHost *findJumpHost(const QString &id) const = 0;
};

/// Adapter for callers that already own an AppConfigData snapshot.
class ConfigDataProfileResolver final : public IProfileResolver {
public:
    explicit ConfigDataProfileResolver(const AppConfigData &config)
        : config_(config)
    {
    }

    const TerminalSettings &terminalSettings() const override
    {
        return config_.terminal;
    }
    const SshSettings &sshSettings() const override { return config_.ssh; }
    const SshProfile *findProfile(const QString &id) const override;
    const JumpHost *findJumpHost(const QString &id) const override;

private:
    const AppConfigData &config_;
};

} // namespace zerminal
