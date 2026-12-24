#include "core/ProfileResolver.h"

namespace zerminal {

const SshProfile *ConfigDataProfileResolver::findProfile(const QString &id) const
{
    for (const SshProfile &profile : config_.profiles) {
        if (profile.id == id)
            return &profile;
    }
    return nullptr;
}

const JumpHost *ConfigDataProfileResolver::findJumpHost(const QString &id) const
{
    for (const JumpHost &jump : config_.jumpHosts) {
        if (jump.id == id)
            return &jump;
    }
    return nullptr;
}

} // namespace zerminal
