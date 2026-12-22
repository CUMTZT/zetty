#pragma once

#include "core/Models.h"

#include <QByteArray>
#include <QString>
#include <QVector>

namespace zerminal {

/// Canonical identity for an SSH endpoint + jump chain.  Used both to test
/// connection equivalence (ControlMaster reuse / SFTP reuse) and to derive a
/// stable digest for shared control paths.
class SshEndpointKey {
public:
    SshEndpointKey() = default;
    SshEndpointKey(const SshProfile &profile, const QVector<JumpHost> &jumps);

    static bool sameConnection(const SshProfile &a, const SshProfile &b);
    static bool sameJumpHost(const JumpHost &a, const JumpHost &b);
    static bool sameJumpChain(const QVector<JumpHost> &a, const QVector<JumpHost> &b);

    bool matches(const SshEndpointKey &other) const;
    bool operator==(const SshEndpointKey &other) const { return matches(other); }
    bool operator!=(const SshEndpointKey &other) const { return !matches(other); }

    QByteArray stableDigest() const;

private:
    SshProfile profile_;
    QVector<JumpHost> jumps_;
};

} // namespace zerminal
