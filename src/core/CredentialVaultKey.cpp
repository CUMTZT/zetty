#include "core/CredentialVaultKey.h"

namespace zerminal {

namespace {

QString ownerPrefix(CredentialVaultKey::Owner owner)
{
    switch (owner) {
    case CredentialVaultKey::Owner::Profile:
        return QStringLiteral("profile:");
    case CredentialVaultKey::Owner::Jump:
        return QStringLiteral("jump:");
    case CredentialVaultKey::Owner::Tunnel:
        return QStringLiteral("tunnel:");
    case CredentialVaultKey::Owner::Identity:
        return QStringLiteral("identity:");
    }
    return QString();
}

bool parseOwner(const QString &key, CredentialVaultKey::Owner *owner)
{
    if (!owner)
        return false;
    if (key.startsWith(QLatin1String("profile:"))) {
        *owner = CredentialVaultKey::Owner::Profile;
        return true;
    }
    if (key.startsWith(QLatin1String("jump:"))) {
        *owner = CredentialVaultKey::Owner::Jump;
        return true;
    }
    if (key.startsWith(QLatin1String("tunnel:"))) {
        *owner = CredentialVaultKey::Owner::Tunnel;
        return true;
    }
    if (key.startsWith(QLatin1String("identity:"))) {
        *owner = CredentialVaultKey::Owner::Identity;
        return true;
    }
    return false;
}

QString kindSuffix(CredentialVaultKey::Kind kind)
{
    switch (kind) {
    case CredentialVaultKey::Kind::Password:
        return QStringLiteral(":password");
    case CredentialVaultKey::Kind::Passphrase:
        return QStringLiteral(":passphrase");
    case CredentialVaultKey::Kind::SocksPassword:
        return QStringLiteral(":socks-password");
    case CredentialVaultKey::Kind::ProxyPassword:
        return QStringLiteral(":proxy-password");
    }
    return QString();
}

bool parseKind(const QString &rest, CredentialVaultKey::Kind *kind, QString *id)
{
    struct Suffix {
        const char *text;
        CredentialVaultKey::Kind kind;
    };
    static const Suffix suffixes[] = {
        {":password", CredentialVaultKey::Kind::Password},
        {":passphrase", CredentialVaultKey::Kind::Passphrase},
        {":socks-password", CredentialVaultKey::Kind::SocksPassword},
        {":proxy-password", CredentialVaultKey::Kind::ProxyPassword},
    };
    for (const Suffix &suffix : suffixes) {
        const QString text = QString::fromLatin1(suffix.text);
        if (!rest.endsWith(text))
            continue;
        const QString candidate = rest.left(rest.size() - text.size());
        if (candidate.isEmpty())
            return false;
        if (id)
            *id = candidate;
        if (kind)
            *kind = suffix.kind;
        return true;
    }
    return false;
}

} // namespace

QString CredentialVaultKey::make(Owner owner, const QString &id, Kind kind)
{
    if (id.isEmpty())
        return QString();
    return ownerPrefix(owner) + id + kindSuffix(kind);
}

bool CredentialVaultKey::parse(const QString &key, Parts *parts)
{
    if (!parts)
        return false;
    Owner owner = Owner::Profile;
    if (!parseOwner(key, &owner))
        return false;
    const QString prefix = ownerPrefix(owner);
    const QString rest = key.mid(prefix.size());
    QString id;
    Kind kind = Kind::Password;
    if (!parseKind(rest, &kind, &id))
        return false;
    parts->owner = owner;
    parts->id = id;
    parts->kind = kind;
    return true;
}

QString CredentialVaultKey::profile(const QString &id, Kind kind)
{
    return make(Owner::Profile, id, kind);
}

QString CredentialVaultKey::jump(const QString &id, Kind kind)
{
    return make(Owner::Jump, id, kind);
}

QString CredentialVaultKey::tunnel(const QString &id, Kind kind)
{
    return make(Owner::Tunnel, id, kind);
}

QString CredentialVaultKey::identity(const QString &id, Kind kind)
{
    return make(Owner::Identity, id, kind);
}

} // namespace zerminal
