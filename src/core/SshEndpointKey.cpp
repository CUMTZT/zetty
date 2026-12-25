#include "core/SshEndpointKey.h"

#include "core/ConfigStore.h"

#include <QCryptographicHash>

namespace zerminal {

SshEndpointKey::SshEndpointKey(const SshProfile &profile, const QVector<JumpHost> &jumps)
    : profile_(profile)
    , jumps_(jumps)
{
}

bool SshEndpointKey::sameConnection(const SshProfile &a, const SshProfile &b)
{
    return a.host == b.host && a.user == b.user && a.port == b.port
        && a.identityFile == b.identityFile && a.extraArgs == b.extraArgs
        && a.backend == b.backend
        && a.proxy.type == b.proxy.type
        && a.proxy.host == b.proxy.host
        && a.proxy.port == b.proxy.port
        && a.proxy.authEnabled == b.proxy.authEnabled
        && a.proxy.username == b.proxy.username;
}

bool SshEndpointKey::sameJumpHost(const JumpHost &a, const JumpHost &b)
{
    return a.host == b.host && a.user == b.user && a.port == b.port
        && a.identityFile == b.identityFile && a.authMethod == b.authMethod;
}

bool SshEndpointKey::sameJumpChain(const QVector<JumpHost> &a, const QVector<JumpHost> &b)
{
    if (a.size() != b.size())
        return false;
    for (int i = 0; i < a.size(); ++i) {
        if (!sameJumpHost(a.at(i), b.at(i)))
            return false;
    }
    return true;
}

bool SshEndpointKey::matches(const SshEndpointKey &other) const
{
    return sameConnection(profile_, other.profile_)
        && sameJumpChain(jumps_, other.jumps_);
}

QByteArray SshEndpointKey::stableDigest() const
{
    QCryptographicHash hash(QCryptographicHash::Sha256);
    auto feed = [&hash](const QString &value) {
        const QByteArray utf8 = value.toUtf8();
        const QByteArray len = QByteArray::number(utf8.size());
        hash.addData(len);
        hash.addData(":", 1);
        hash.addData(utf8);
        hash.addData(";", 1);
    };
    feed(sshBackendToString(profile_.backend));
    feed(profile_.user);
    feed(profile_.host);
    feed(QString::number(profile_.port));
    feed(profile_.identityFile);
    feed(profile_.extraArgs);
    if (profile_.proxy.isEnabled()) {
        feed(proxyTypeToString(profile_.proxy.type));
        feed(profile_.proxy.host);
        feed(QString::number(profile_.proxy.port));
        feed(profile_.proxy.authEnabled ? QStringLiteral("1") : QStringLiteral("0"));
        feed(profile_.proxy.username);
    } else {
        feed(QStringLiteral("none"));
    }
    feed(QString::number(jumps_.size()));
    for (const JumpHost &jump : jumps_) {
        feed(jump.user);
        feed(jump.host);
        feed(QString::number(jump.port));
        feed(jump.identityFile);
        feed(sshAuthMethodToString(jump.authMethod));
    }
    return hash.result().toHex();
}

} // namespace zerminal
