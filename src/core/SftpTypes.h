#pragma once

#include <QMetaType>
#include <QChar>
#include <QString>
#include <QVector>
#include <QtGlobal>

namespace zetty {

/// Unique identifier for one asynchronous SFTP request.  Zero is reserved for
/// unsolicited or internal requests and never returned by SftpClient methods.
using SftpRequestId = quint64;
inline constexpr SftpRequestId kInvalidSftpRequestId = 0;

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

inline bool isAsciiDigit(QChar ch)
{
    return ch >= QLatin1Char('0') && ch <= QLatin1Char('9');
}

inline QString stripQuotedPathSegments(const QString &text)
{
    QString result;
    result.reserve(text.size());
    int cursor = 0;
    while (cursor < text.size()) {
        const QChar ch = text.at(cursor);
        if (ch != QLatin1Char('"') && ch != QLatin1Char('`')) {
            result.append(ch);
            ++cursor;
            continue;
        }
        const QChar quote = ch;
        int end = cursor + 1;
        bool closed = false;
        while (end < text.size()) {
            const QChar current = text.at(end);
            if (quote == QLatin1Char('"') && current == QLatin1Char('\\')
                && end + 1 < text.size()) {
                end += 2;
                continue;
            }
            if (current == quote) {
                closed = true;
                break;
            }
            ++end;
        }
        result.append(QLatin1Char(' '));
        if (closed) {
            cursor = end + 1;
            continue;
        }
        // Unclosed quote: keep the remainder so a trailing SFTP status code is
        // still visible to the classifier.
        result.append(text.mid(cursor + 1));
        break;
    }
    return result;
}

inline int terminalSftpStatusCode(const QString &text)
{
    int result = -1;
    for (int pos = text.indexOf(QStringLiteral("sftp "));
         pos >= 0;
         pos = text.indexOf(QStringLiteral("sftp "), pos + 1)) {
        if (pos == 0)
            continue;
        const QChar previous = text.at(pos - 1);
        if (previous != QLatin1Char('(') && previous != QChar(0xFF08))
            continue;
        int cursor = pos + 5;
        if (cursor >= text.size() || !isAsciiDigit(text.at(cursor)))
            continue;
        int code = 0;
        while (cursor < text.size() && isAsciiDigit(text.at(cursor))) {
            code = code * 10 + text.at(cursor).digitValue();
            if (code > 1000)
                break;
            ++cursor;
        }
        if (cursor < text.size()
            && (text.at(cursor) == QLatin1Char(')') || text.at(cursor) == QChar(0xFF09))) {
            result = code;
        }
    }
    return result;
}

inline bool hasTransientSftpStatusCode(const QString &text)
{
    for (int pos = text.indexOf(QStringLiteral("sftp "));
         pos >= 0;
         pos = text.indexOf(QStringLiteral("sftp "), pos + 1)) {
        if (pos > 0) {
            const QChar previous = text.at(pos - 1);
            if (previous.isLetterOrNumber() || previous == QLatin1Char('_'))
                continue;
        }
        int cursor = pos + 5;
        if (cursor >= text.size() || !isAsciiDigit(text.at(cursor)))
            continue;
        int code = 0;
        while (cursor < text.size() && isAsciiDigit(text.at(cursor))) {
            code = code * 10 + text.at(cursor).digitValue();
            if (code > 1000)
                break;
            ++cursor;
        }
        if (code != 6 && code != 7)
            continue;
        if (cursor < text.size()) {
            const QChar next = text.at(cursor);
            if (next.isLetterOrNumber() || next == QLatin1Char('/')
                || next == QLatin1Char('\\') || next == QLatin1Char('_')
                || next == QLatin1Char('-') || next == QLatin1Char('.')) {
                continue;
            }
        }
        return true;
    }
    return false;
}

/// True when an SFTP error looks like a transient transport failure rather
/// than an authentication, host-key, permission or configuration error.
/// Reconnect logic uses this to decide whether an operation may be retried.
inline bool isTransientSftpConnectionError(const QString &message)
{
    const QString text = stripQuotedPathSegments(message.trimmed().toLower());
    if (text.trimmed().isEmpty())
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
        "驗證失敗",
        "認證失敗",
        "驗證已取消",
        "認證已取消",
        "使用者取消",
        "主機金鑰",
        "演算法不相符",
        "密碼驗證失敗",
        "公鑰驗證失敗",
        "鍵盤互動驗證失敗",
        "algorithm mismatch",
        "no matching",
        "password authentication failed",
        "public key authentication failed",
        "keyboard-interactive authentication failed",
        "authentication cancelled",
        "authentication canceled",
        "cancelled by user",
        "canceled by user",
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
        "socket error",
        "socket closed",
        "socket connection",
        "socket timeout",
        "socket is not connected",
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
        "連線已中斷",
        "連線被重設",
        "連線逾時",
        "連線失敗",
        "連線遺失",
        "無法連線",
        "中斷連線",
        "網路無法連線",
        "讀取 ssh 工作階段失敗",
        "寫入 ssh 工作階段失敗",
        "ssh 工作階段已中斷",
        "通訊端",
        "failed to read from ssh session",
        "failed to write to ssh session",
        "ssh session disconnected",
        "unable to connect",
        "cannot connect",
    };
    for (const char *token : transientTokens) {
        if (text.contains(QString::fromUtf8(token)))
            return true;
    }
    const int terminalCode = terminalSftpStatusCode(text);
    if (terminalCode == 6 || terminalCode == 7)
        return true;
    // A terminal SFTP status code is authoritative; filesystem paths may
    // contain words like "sftp 6" or "connection reset" that are not errors.
    if (terminalCode == 2 || terminalCode == 3 || terminalCode == 4
        || terminalCode == 5 || terminalCode == 8) {
        return false;
    }
    // SFTP status 6 (no connection) and 7 (connection lost) are transient,
    // while paths or codes such as "sftp 60", "mysftp 6" or "sftp 2" must not
    // match.
    return hasTransientSftpStatusCode(text);
}

} // namespace zetty

Q_DECLARE_METATYPE(zetty::SftpEntry)
Q_DECLARE_METATYPE(zetty::SftpEntryList)
