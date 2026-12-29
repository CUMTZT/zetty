#pragma once

#include <QString>

namespace zerminal {

/// Single source of truth for vault entry keys such as
/// "profile:<id>:password", "jump:<id>:passphrase" and
/// "tunnel:<id>:socks-password".
class CredentialVaultKey {
public:
    enum class Owner {
        Profile,
        Jump,
        Tunnel,
        Identity,
    };

    enum class Kind {
        Password,
        Passphrase,
        SocksPassword,
        ProxyPassword,
    };

    struct Parts {
        Owner owner = Owner::Profile;
        QString id;
        Kind kind = Kind::Password;
    };

    static QString make(Owner owner, const QString &id, Kind kind);
    static bool parse(const QString &key, Parts *parts);

    static QString profile(const QString &id, Kind kind);
    static QString jump(const QString &id, Kind kind);
    static QString tunnel(const QString &id, Kind kind);
    static QString identity(const QString &id, Kind kind);
};

} // namespace zerminal
