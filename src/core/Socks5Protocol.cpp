#include "core/Socks5Protocol.h"

#include "core/SecureMemory.h"

#include "core/SocketCompat.h"

namespace zerminal {

namespace {

void consumeAndCleanse(QByteArray *bytes, int count)
{
    if (!bytes || count <= 0)
        return;
    const int bounded = qMin(count, bytes->size());
    if (bytes->isDetached())
        OPENSSL_cleanse(bytes->data(), static_cast<size_t>(bounded));
    bytes->remove(0, bounded);
}

} // namespace

QByteArray socks5Reply(quint8 code)
{
    const char response[10] = {
        5, static_cast<char>(code), 0, 1, 0, 0, 0, 0, 0, 0,
    };
    return QByteArray(response, static_cast<int>(sizeof(response)));
}

bool constantTimeEquals(const QByteArray &left, const QByteArray &right)
{
    if (left.size() != right.size())
        return false;
    unsigned char difference = 0;
    for (int i = 0; i < left.size(); ++i) {
        difference |= static_cast<unsigned char>(left.at(i))
            ^ static_cast<unsigned char>(right.at(i));
    }
    return difference == 0;
}

Socks5Result advanceSocks5(Socks5Stage *stage, QByteArray *handshake,
                           QByteArray *toClient, const Socks5Config &config)
{
    Socks5Result result;
    if (!stage || !handshake || !toClient || *stage == Socks5Stage::Failed) {
        result.step = Socks5Step::Failed;
        return result;
    }

    if (*stage == Socks5Stage::Greeting) {
        if (handshake->size() < 2) {
            result.step = Socks5Step::NeedMoreData;
            return result;
        }
        const auto *data =
            reinterpret_cast<const unsigned char *>(handshake->constData());
        if (data[0] != 5) {
            *stage = Socks5Stage::Failed;
            result.step = Socks5Step::Failed;
            return result;
        }
        const int methods = data[1];
        if (handshake->size() < 2 + methods) {
            result.step = Socks5Step::NeedMoreData;
            return result;
        }
        bool supportsNoAuth = false;
        bool supportsUserPass = false;
        for (int i = 0; i < methods; ++i) {
            if (data[2 + i] == 0)
                supportsNoAuth = true;
            else if (data[2 + i] == 2)
                supportsUserPass = true;
        }
        handshake->remove(0, 2 + methods);
        if (config.authEnabled) {
            if (!supportsUserPass) {
                toClient->append(QByteArray("\x05\xff", 2));
                *stage = Socks5Stage::Failed;
                result.step = Socks5Step::Failed;
                return result;
            }
            toClient->append(QByteArray("\x05\x02", 2));
            *stage = Socks5Stage::Auth;
            result.step = Socks5Step::Continue;
            return result;
        }
        if (!supportsNoAuth) {
            toClient->append(QByteArray("\x05\xff", 2));
            *stage = Socks5Stage::Failed;
            result.step = Socks5Step::Failed;
            return result;
        }
        toClient->append(QByteArray("\x05\x00", 2));
        *stage = Socks5Stage::Request;
        result.step = Socks5Step::Continue;
        return result;
    }

    if (*stage == Socks5Stage::Auth) {
        if (handshake->size() < 2) {
            result.step = Socks5Step::NeedMoreData;
            return result;
        }
        const auto *data =
            reinterpret_cast<const unsigned char *>(handshake->constData());
        if (data[0] != 1) {
            toClient->append(QByteArray("\x01\x01", 2));
            *stage = Socks5Stage::Failed;
            result.step = Socks5Step::Failed;
            return result;
        }
        const int usernameLength = data[1];
        if (handshake->size() < 2 + usernameLength + 1) {
            result.step = Socks5Step::NeedMoreData;
            return result;
        }
        const int passwordLength = data[2 + usernameLength];
        if (handshake->size() < 2 + usernameLength + 1 + passwordLength) {
            result.step = Socks5Step::NeedMoreData;
            return result;
        }
        QByteArray username(reinterpret_cast<const char *>(data + 2), usernameLength);
        QByteArray password(
            reinterpret_cast<const char *>(data + 2 + usernameLength + 1),
            passwordLength);
        ByteArrayCleanser usernameCleanser(&username);
        ByteArrayCleanser passwordCleanser(&password);
        consumeAndCleanse(handshake, 2 + usernameLength + 1 + passwordLength);

        QByteArray expectedUser = config.username.toUtf8();
        QByteArray expectedPass = config.password.toUtf8();
        ByteArrayCleanser expectedUserCleanser(&expectedUser);
        ByteArrayCleanser expectedPassCleanser(&expectedPass);

        if (usernameLength == 0 || passwordLength == 0
            || !constantTimeEquals(username, expectedUser)
            || !constantTimeEquals(password, expectedPass)) {
            toClient->append(QByteArray("\x01\x01", 2));
            *stage = Socks5Stage::Failed;
            result.step = Socks5Step::Failed;
            return result;
        }
        toClient->append(QByteArray("\x01\x00", 2));
        *stage = Socks5Stage::Request;
        result.step = Socks5Step::Continue;
        return result;
    }

    if (*stage != Socks5Stage::Request) {
        result.step = Socks5Step::NeedMoreData;
        return result;
    }
    if (handshake->size() < 4) {
        result.step = Socks5Step::NeedMoreData;
        return result;
    }
    const auto *data =
        reinterpret_cast<const unsigned char *>(handshake->constData());
    if (data[0] != 5 || data[2] != 0) {
        toClient->append(socks5Reply(0x01));
        *stage = Socks5Stage::Failed;
        result.step = Socks5Step::Failed;
        return result;
    }
    const unsigned char command = data[1];
    if (command != 1) {
        toClient->append(socks5Reply(0x07));
        *stage = Socks5Stage::Failed;
        result.step = Socks5Step::Failed;
        return result;
    }
    const unsigned char addressType = data[3];
    int offset = 4;
    QString target;
    if (addressType == 1) {
        if (handshake->size() < offset + 4 + 2) {
            result.step = Socks5Step::NeedMoreData;
            return result;
        }
        char text[INET_ADDRSTRLEN] = {};
        if (!::inet_ntop(AF_INET, data + offset, text, sizeof(text))) {
            toClient->append(socks5Reply(0x01));
            *stage = Socks5Stage::Failed;
            result.step = Socks5Step::Failed;
            return result;
        }
        target = QString::fromLatin1(text);
        offset += 4;
    } else if (addressType == 3) {
        if (handshake->size() < offset + 1) {
            result.step = Socks5Step::NeedMoreData;
            return result;
        }
        const int length = data[offset];
        if (handshake->size() < offset + 1 + length + 2) {
            result.step = Socks5Step::NeedMoreData;
            return result;
        }
        target = QString::fromUtf8(
            reinterpret_cast<const char *>(data + offset + 1), length);
        offset += 1 + length;
    } else if (addressType == 4) {
        if (handshake->size() < offset + 16 + 2) {
            result.step = Socks5Step::NeedMoreData;
            return result;
        }
        char text[INET6_ADDRSTRLEN] = {};
        if (!::inet_ntop(AF_INET6, data + offset, text, sizeof(text))) {
            toClient->append(socks5Reply(0x01));
            *stage = Socks5Stage::Failed;
            result.step = Socks5Step::Failed;
            return result;
        }
        target = QString::fromLatin1(text);
        offset += 16;
    } else {
        toClient->append(socks5Reply(0x08));
        *stage = Socks5Stage::Failed;
        result.step = Socks5Step::Failed;
        return result;
    }
    const int port = (static_cast<int>(data[offset]) << 8)
        | static_cast<int>(data[offset + 1]);
    offset += 2;
    if (target.isEmpty() || port < 1 || port > 65535) {
        toClient->append(socks5Reply(0x01));
        *stage = Socks5Stage::Failed;
        result.step = Socks5Step::Failed;
        return result;
    }
    handshake->remove(0, offset);
    result.step = Socks5Step::OpenChannel;
    result.target.host = target;
    result.target.port = port;
    return result;
}

} // namespace zerminal
