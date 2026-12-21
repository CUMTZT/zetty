#pragma once

#include <QMetaType>
#include <QString>
#include <QVector>
#include <QtGlobal>

namespace zerminal {

/// One directory entry returned by the built-in SFTP session.
struct SftpEntry {
    QString name;
    quint64 size = 0;
    quint32 permissions = 0;
    quint32 mtime = 0;
    bool isDirectory = false;
    bool isSymlink = false;
    bool isRegularFile = false;
};

using SftpEntryList = QVector<SftpEntry>;

/// True when an SFTP error looks like a transient transport failure rather
/// than an authentication, host-key, permission or configuration error.
/// Reconnect logic uses this to decide whether an operation may be retried.
inline bool isTransientSftpConnectionError(const QString &message)
{
    const QString text = message.trimmed().toLower();
    if (text.isEmpty())
        return false;
    static const char *const hardTokens[] = {
        "permission denied",
        "host key verification failed",
        "remote host identification has changed",
        "no matching host key",
        "no matching key exchange",
        "no matching cipher",
        "too many authentication failures",
        "authentication failed",
        "unable to authenticate",
        "invalid user",
        "load key",
        "private key",
        "bad permissions",
        "认证失败",
        "认证已取消",
        "用户取消",
        "主机密钥",
        "known_hosts",
        "算法不匹配",
        "密码认证失败",
        "公钥认证失败",
        "键盘交互认证失败",
    };
    for (const char *token : hardTokens) {
        if (text.contains(QString::fromUtf8(token)))
            return false;
    }
    static const char *const transientTokens[] = {
        "connection closed",
        "connection reset",
        "connection refused",
        "connection timed out",
        "connection lost",
        "connection failed",
        "operation timed out",
        "broken pipe",
        "no route to host",
        "network is unreachable",
        "host is down",
        "socket",
        "closed by remote host",
        "disconnected",
        "kex_exchange_identification",
        "timeout",
        "timed out",
        "unexpected eof",
        "failed to send",
        "failed to receive",
        "unable to send",
        "unable to receive",
        "channel_write",
        "channel_read",
        "channel_open",
        "failed to open a channel",
        "unable to open a channel",
        "sftp 6",
        "sftp 7",
        "连接已断开",
        "连接被重置",
        "连接超时",
        "连接失败",
        "连接丢失",
        "无法连接",
        "断开连接",
        "网络不可达",
        "读取 ssh 会话失败",
        "向 ssh 会话写入数据失败",
        "ssh 会话已断开",
        "套接字",
    };
    for (const char *token : transientTokens) {
        if (text.contains(QString::fromUtf8(token)))
            return true;
    }
    return false;
}

} // namespace zerminal

Q_DECLARE_METATYPE(zerminal::SftpEntry)
Q_DECLARE_METATYPE(zerminal::SftpEntryList)
