#pragma once

#include <QFile>
#include <QMap>
#include <QSharedPointer>
#include <QString>
#include <QStringList>
#include <QVector>
#include <Qt>

#include <memory>

namespace zetty {

constexpr int kRecentProfileLimit = 3;

struct ShortcutState {
    QStringList keys;
};

enum class CursorStyle {
    Block = 0,
    Bar = 1,
    Underline = 2,
};

struct AppearanceSettings {
    QString themeId = QStringLiteral("tabby-dark");
    QString fontFamily = QStringLiteral("JetBrains Mono");
    int fontSize = 14;          // logical pixels
    qreal lineHeight = 1.25;    // multiplier of the font line height
    CursorStyle cursorStyle = CursorStyle::Block;
    bool cursorBlink = true;
    bool showStatusBar = true;
    QString language = QStringLiteral("system"); // system | zh_CN | zh_TW | en_US
};

enum class ProxyType {
    None = 0,
    Socks5 = 1,
    Http = 2,
};

inline QString proxyTypeToString(ProxyType type)
{
    switch (type) {
    case ProxyType::Socks5:
        return QStringLiteral("socks5");
    case ProxyType::Http:
        return QStringLiteral("http");
    case ProxyType::None:
    default:
        return QStringLiteral("none");
    }
}

inline ProxyType proxyTypeFromString(const QString &value)
{
    const QString normalized = value.trimmed().toLower();
    if (normalized == QLatin1String("socks5"))
        return ProxyType::Socks5;
    if (normalized == QLatin1String("http"))
        return ProxyType::Http;
    return ProxyType::None;
}

inline int defaultProxyPort(ProxyType type)
{
    if (type == ProxyType::Socks5)
        return 1080;
    if (type == ProxyType::Http)
        return 8080;
    return 0;
}

struct ProxyConfig {
    ProxyType type = ProxyType::None;
    QString host;
    int port = 0;
    bool authEnabled = false;
    QString username;

    bool isEnabled() const { return type != ProxyType::None; }
};

struct TerminalSettings {
    QString defaultWslDistribution; // empty -> native local shell
    QString wslWorkingDirectory;    // Linux path, empty -> distribution home
    QString shell;              // empty -> platform default shell
    QString workingDirectory;   // empty -> home directory
    int scrollbackLines = 5000;
    bool copyOnSelect = false;  // legacy key: copy when clicking an existing selection
    bool rightClickPaste = false;
    bool stickyCommandHeader = true;
    /// Allow remote programs to replace the local clipboard via OSC 52.
    /// Disabled by default; queries never read local clipboard contents.
    bool allowOsc52Clipboard = false;
    bool localProxyEnabled = false;
    ProxyType localProxyType = ProxyType::Http;
    QString localProxyHost = QStringLiteral("127.0.0.1");
    int localProxyPort = 17891;
    QString localProxyNoProxy = QStringLiteral("localhost,127.0.0.1,::1");
};

enum class SftpSortField {
    Name = 0,
    Size = 1,
    Modified = 2,
};

inline QString sftpSortFieldToString(SftpSortField field)
{
    switch (field) {
    case SftpSortField::Size:
        return QStringLiteral("size");
    case SftpSortField::Modified:
        return QStringLiteral("modified");
    case SftpSortField::Name:
    default:
        return QStringLiteral("name");
    }
}

inline SftpSortField sftpSortFieldFromString(const QString &value)
{
    const QString normalized = value.trimmed().toLower();
    if (normalized == QLatin1String("size"))
        return SftpSortField::Size;
    if (normalized == QLatin1String("modified"))
        return SftpSortField::Modified;
    return SftpSortField::Name;
}

struct SftpSettings {
    SftpSortField sortField = SftpSortField::Name;
    bool sortAscending = true;
    bool directoriesFirst = true;
    int searchMaxDirectories = 2000;
    int searchMaxEntries = 100000;
    int searchMaxResults = 2000;
    QStringList bookmarks;
};

constexpr int kSftpSearchDirectoriesLimit = 100000;
constexpr int kSftpSearchEntriesLimit = 1000000;
constexpr int kSftpSearchResultsLimit = 100000;
constexpr int kSftpBookmarksLimit = 32;

struct SshSettings {
    int connectTimeout = 10;
    bool keepAlive = true;
};

struct VaultSettings {
    int autoLockMinutes = 15;       // 0 disables idle auto-lock
    int clipboardClearSeconds = 30; // 0 disables auto-clear after copying a secret
    bool showStatusBarIndicator = true;
};

struct SessionSettings {
    bool restoreOnStartup = true;
    bool autoReconnectSsh = true;
    bool autoReconnectOnDisconnect = true;
    int reconnectAttempts = 3;
    int reconnectInterval = 2;
};

constexpr int kHostTreeWidthDefault = 260;
constexpr int kHostTreeWidthMin = 200;
constexpr int kHostTreeWidthMax = 480;
constexpr int kMaxCollapsedProfileGroups = 128;

struct WindowSettings {
    bool hasGeometry = false;
    int x = 0;
    int y = 0;
    int width = 1180;
    int height = 760;
    bool maximized = false;
    bool hostTreeOpen = false;
    int hostTreeWidth = kHostTreeWidthDefault;
    QStringList collapsedProfileGroups;
};

enum class SshAuthMethod {
    Auto = 0,
    Password = 1,
    PublicKey = 2,
    Agent = 3,
    KeyboardInteractive = 4,
};

inline QString sshAuthMethodToString(SshAuthMethod method)
{
    switch (method) {
    case SshAuthMethod::Password:
        return QStringLiteral("password");
    case SshAuthMethod::PublicKey:
        return QStringLiteral("publickey");
    case SshAuthMethod::Agent:
        return QStringLiteral("agent");
    case SshAuthMethod::KeyboardInteractive:
        return QStringLiteral("keyboard-interactive");
    case SshAuthMethod::Auto:
    default:
        return QStringLiteral("auto");
    }
}

inline SshAuthMethod sshAuthMethodFromString(const QString &value)
{
    const QString normalized = value.trimmed().toLower();
    if (normalized == QLatin1String("password"))
        return SshAuthMethod::Password;
    if (normalized == QLatin1String("publickey"))
        return SshAuthMethod::PublicKey;
    if (normalized == QLatin1String("agent"))
        return SshAuthMethod::Agent;
    if (normalized == QLatin1String("keyboard-interactive"))
        return SshAuthMethod::KeyboardInteractive;
    return SshAuthMethod::Auto;
}

/// Reusable SSH credential identity metadata (secrets live strictly in
/// CredentialVault under "identity:<id>:password" / "identity:<id>:passphrase").
struct CredentialIdentity {
    QString id;
    QString name;
    QString username;
    SshAuthMethod authMethod = SshAuthMethod::Auto;
    QString identityFile;
};

struct JumpHost {
    QString id;
    QString name;
    QString host;
    QString user;
    int port = 22;
    QString identityFile;
    // Built-in libssh2 backend only.
    SshAuthMethod authMethod = SshAuthMethod::Auto;
    QString credentialIdentityId;
};

enum class SshBackend {
    OpenSsh = 0,
    Builtin = 1,
};

inline QString sshBackendToString(SshBackend backend)
{
    switch (backend) {
    case SshBackend::Builtin:
        return QStringLiteral("builtin");
    case SshBackend::OpenSsh:
    default:
        return QStringLiteral("openssh");
    }
}

inline SshBackend sshBackendFromString(const QString &value)
{
    return value.trimmed().toLower() == QLatin1String("builtin")
        ? SshBackend::Builtin
        : SshBackend::OpenSsh;
}

struct SshProfile {
    QString id;
    QString name;
    // Optional connection grouping label; empty means ungrouped.
    QString group;
    QString host;
    QString user;
    int port = 22;
    QString identityFile;
    QString extraArgs;
    // In-memory / Quick Connect: optional command passed after the SSH target.
    // Empty opens the normal interactive shell.
    QString remoteCommand;
    QStringList jumpHostIds;
    // System ssh (supports ProxyJump) or built-in libssh2 + vault.
    SshBackend backend = SshBackend::OpenSsh;
    // Built-in libssh2 backend only.
    SshAuthMethod authMethod = SshAuthMethod::Auto;
    // Optional SOCKS5 / HTTP CONNECT proxy applied to the first hop.
    ProxyConfig proxy;
    // Optional reusable CredentialIdentity ID for built-in SSH vault lookup.
    QString credentialIdentityId;
};

/// An OpenSSH forwarding configured independently of a terminal.  The type is
/// local (-L), remote (-R), or dynamic SOCKS (-D).  listenAddress is the bind
/// address on the local/remote side; targetHost/targetPort are unused by
/// dynamic tunnels.
enum class TunnelType {
    Local = 0,
    Remote = 1,
    Dynamic = 2,
    Unknown = 3,
};

inline QString tunnelTypeToString(TunnelType type)
{
    switch (type) {
    case TunnelType::Local:
        return QStringLiteral("local");
    case TunnelType::Remote:
        return QStringLiteral("remote");
    case TunnelType::Dynamic:
        return QStringLiteral("dynamic");
    case TunnelType::Unknown:
        return QString();
    }
    return QString();
}

inline TunnelType tunnelTypeFromString(const QString &value)
{
    const QString normalized = value.trimmed().toLower();
    if (normalized == QLatin1String("local"))
        return TunnelType::Local;
    if (normalized == QLatin1String("remote"))
        return TunnelType::Remote;
    if (normalized == QLatin1String("dynamic"))
        return TunnelType::Dynamic;
    return TunnelType::Unknown;
}

struct SshTunnel {
    QString id;
    QString name;
    QString profileId;
    TunnelType type = TunnelType::Local;
    QString listenAddress;
    int listenPort = 0;
    QString targetHost;
    int targetPort = 0;
    QString socksUsername;
    bool autoStart = false;
};

/// Describes which backend a pane should run. Local shells use a special request
/// with isLocal == true. SSH requests reference a profile by its stable id so a
/// later reconnect picks up edits to that profile.
struct SessionRequest {
    bool isLocal = true;
    // Keep the actual local environment across splits, reconnects and restore.
    QString wslDistribution;
    QString profileId;
    // Optional absolute remote directory for an interactive SSH session.
    // The launcher runs a `cd` once the shell is ready and keeps it across
    // reconnect/restore.  Empty uses the profile/shell default.
    QString remoteDirectory;
    // Per-pane temporary proxy override (not persisted to config.json).
    bool hasProxyOverride = false;
    ProxyConfig proxyOverride;

    static SessionRequest local(const QString &distribution = {})
    {
        SessionRequest r;
        r.wslDistribution = distribution;
        r.isLocal = true;
        return r;
    }

    static SessionRequest ssh(const QString &profileId)
    {
        SessionRequest r;
        r.isLocal = false;
        r.profileId = profileId;
        return r;
    }

    bool operator==(const SessionRequest &other) const
    {
        const bool sameProxy = hasProxyOverride == other.hasProxyOverride
            && (!hasProxyOverride
                || (proxyOverride.type == other.proxyOverride.type
                    && proxyOverride.host == other.proxyOverride.host
                    && proxyOverride.port == other.proxyOverride.port
                    && proxyOverride.authEnabled == other.proxyOverride.authEnabled
                    && proxyOverride.username == other.proxyOverride.username));
        return isLocal == other.isLocal && sameProxy
            && (isLocal ? wslDistribution == other.wslDistribution
                        : (profileId == other.profileId
                    && remoteDirectory == other.remoteDirectory));
    }
    bool operator!=(const SessionRequest &other) const { return !(*this == other); }
};

/// Validates the optional remote launch directory before it can be sent to a
/// shell as initial input.  Only absolute paths without line breaks are
/// accepted so the generated `cd` command remains a single shell line.
inline bool isValidSessionRemoteDirectory(const QString &path)
{
    if (path.isEmpty() || !path.startsWith(QLatin1Char('/')))
        return false;
    for (const QChar ch : path) {
        if (ch == QLatin1Char('\n') || ch == QLatin1Char('\r') || ch == QChar(0))
            return false;
    }
    return true;
}

inline QString shellSingleQuoted(const QString &value)
{
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QStringLiteral("'") + escaped + QStringLiteral("'");
}

inline QString remoteCdCommand(const QString &path)
{
    return QStringLiteral("cd %1\n").arg(shellSingleQuoted(path));
}

/// Recursive saved split tree. A leaf has isSplit == false and request set; a
/// split node has isSplit == true, orientation/children/sizes set. Horizontal
/// orientation means side-by-side panes (a vertical divider), vertical means
/// top/bottom panes (a horizontal divider).
struct SessionNodeState {
    bool isSplit = false;
    Qt::Orientation orientation = Qt::Horizontal;
    QVector<int> sizes;
    SessionRequest request;
    QVector<SessionNodeState> children;
};

struct SessionTabState {
    SessionNodeState root;
    QString customTitle;
};

struct SessionLayoutState {
    QVector<SessionTabState> tabs;
    int activeTab = 0;
};

/// Description of one built-in SSH hop (jump host or final target).
struct BuiltinSshHop {
    QString id;
    QString name;
    QString host;
    QString user;
    QString identityFile;
    SshAuthMethod authMethod = SshAuthMethod::Auto;
    QString credentialIdentityId;
    int port = 22;
};

struct BuiltinSshPlan {
    QVector<BuiltinSshHop> jumps;
    BuiltinSshHop target;
    ProxyConfig proxy;
    QString knownHostsPath;
    int connectTimeout = 10;
    bool keepAlive = true;
    /// Request a remote PTY for the final shell. Disable only for diagnostics
    /// or tests where the SSH server cannot allocate a pty.
    bool requestPty = true;
};

enum class LaunchBackend {
    Process = 0,     // local PTY program: default shell or system ssh
    BuiltinSsh = 1,  // in-process libssh2 client with vault/prompt credentials
};

struct AppConfigData {
    int version = 3;
    AppearanceSettings appearance;
    TerminalSettings terminal;
    SftpSettings sftp;
    SshSettings ssh;
    VaultSettings vault;
    SessionSettings session;
    WindowSettings window;
    SessionLayoutState savedSession;
    QVector<CredentialIdentity> credentialIdentities;
    QVector<JumpHost> jumpHosts;
    QVector<SshProfile> profiles;
    QStringList recentProfileIds;
    QVector<SshTunnel> tunnels;
    QMap<QString, ShortcutState> shortcuts;
};

/// A fully resolved command for a PTY session.
struct LaunchSpec {
    LaunchBackend backend = LaunchBackend::Process;
    QString program;
    QStringList args;
    QMap<QString, QString> environment;
    QString workingDirectory;

    // Presentation metadata
    QString displayName;     // profile name or "本地终端"
    QString detail;          // e.g. root@example.com or shell basename
    bool isLocal = true;
    QStringList jumpHostNames;
    SessionRequest request;
    BuiltinSshPlan builtinSsh;
    // Queued by TerminalView once an SSH session becomes usable.  Used by
    // "open terminal at remote directory" without changing the saved profile.
    QString initialInput;

    // Snapshot of the SSH endpoint used to create this launch.  The SFTP
    // sidebar must use the same snapshot as the running terminal so editing
    // the configurable profile cannot make the two sides point at different
    // hosts.
    bool hasSshSnapshot = false;
    SshProfile sshProfile;
    QVector<JumpHost> sshJumpHosts;
    SshSettings sshSettings;
    // The per-terminal OpenSSH ControlPath.  The SFTP entry point reuses this
    // exact path so its client can attach to this terminal's shared session.
    QString sshControlPath;

    // Keeps ephemeral files (generated ssh_config) alive while the session runs.
    std::vector<std::shared_ptr<QFile>> keepAliveFiles;
};

} // namespace zetty
