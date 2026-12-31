#pragma once

#include "core/SftpTypes.h"

#include <QCoreApplication>
#include <QString>

namespace zetty {

/// Structured error categories decouple retry/reconnect logic and future i18n
/// from localized error message text.
enum class SftpErrorCode {
    None = 0,
    NoConnection,
    ConnectionLost,
    Timeout,
    AuthFailed,
    HostKeyFailed,
    PermissionDenied,
    NotFound,
    Cancelled,
    ProtocolError,
    IoError,
    Unknown,
};

struct SftpError {
    SftpErrorCode code = SftpErrorCode::None;
    QString message;
    int sftpStatus = -1;

    bool isOk() const noexcept { return code == SftpErrorCode::None; }
    bool isTransient() const noexcept
    {
        return code == SftpErrorCode::NoConnection
            || code == SftpErrorCode::ConnectionLost
            || code == SftpErrorCode::Timeout;
    }
};

inline SftpError classifySftpError(const QString &message, int explicitSftpStatus = -1)
{
    SftpError err;
    err.message = message;
    if (message.trimmed().isEmpty() && explicitSftpStatus < 0)
        return err;

    const QString text = stripQuotedPathSegments(message.trimmed().toLower());
    err.sftpStatus = explicitSftpStatus >= 0
        ? explicitSftpStatus
        : terminalSftpStatusCode(text);

    if (text.contains(QStringLiteral("已取消"))
        || text.contains(QStringLiteral("用户取消"))
        || text.contains(QStringLiteral("使用者取消"))
        || text.contains(QCoreApplication::translate("zetty", "已取消").toLower())
        || text.contains(QStringLiteral("cancelled"))
        || text.contains(QStringLiteral("canceled"))) {
        err.code = SftpErrorCode::Cancelled;
        return err;
    }
    if (text.contains(QStringLiteral("host key"))
        || text.contains(QStringLiteral("remote host identification"))
        || text.contains(QStringLiteral("主机密钥"))
        || text.contains(QStringLiteral("主機金鑰"))
        || text.contains(QStringLiteral("known_hosts"))) {
        err.code = SftpErrorCode::HostKeyFailed;
        return err;
    }
    if (text.contains(QStringLiteral("authentication failed"))
        || text.contains(QStringLiteral("unable to authenticate"))
        || text.contains(QStringLiteral("too many authentication failures"))
        || text.contains(QStringLiteral("认证失败"))
        || text.contains(QStringLiteral("驗證失敗"))
        || text.contains(QStringLiteral("認證失敗"))
        || text.contains(QStringLiteral("密码认证失败"))
        || text.contains(QStringLiteral("密碼驗證失敗"))
        || text.contains(QStringLiteral("公钥认证失败"))
        || text.contains(QStringLiteral("公鑰驗證失敗"))
        || text.contains(QStringLiteral("键盘交互认证失败"))
        || text.contains(QStringLiteral("鍵盤互動驗證失敗"))) {
        err.code = SftpErrorCode::AuthFailed;
        return err;
    }
    if (err.sftpStatus == 6) {
        err.code = SftpErrorCode::NoConnection;
        return err;
    }
    if (err.sftpStatus == 7) {
        err.code = SftpErrorCode::ConnectionLost;
        return err;
    }
    if (err.sftpStatus == 2) {
        if (!isTransientSftpConnectionError(message)) {
            err.code = SftpErrorCode::NotFound;
            return err;
        }
    }
    if (err.sftpStatus == 3 || text.contains(QStringLiteral("permission denied"))) {
        if (!isTransientSftpConnectionError(message)) {
            err.code = SftpErrorCode::PermissionDenied;
            return err;
        }
    }
    if (isTransientSftpConnectionError(message)) {
        err.code = (text.contains(QStringLiteral("timeout"))
                    || text.contains(QStringLiteral("timed out"))
                    || text.contains(QStringLiteral("超时"))
                    || text.contains(QStringLiteral("逾時")))
            ? SftpErrorCode::Timeout
            : SftpErrorCode::ConnectionLost;
        return err;
    }
    err.code = err.sftpStatus >= 0 ? SftpErrorCode::ProtocolError : SftpErrorCode::Unknown;
    return err;
}

} // namespace zetty
