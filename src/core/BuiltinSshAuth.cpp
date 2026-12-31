#include "core/BuiltinSshInternal.h"

#include "core/ConfigStore.h"
#include "core/KnownHostsStore.h"
#include "core/Libssh2RaII.h"
#include "core/SecureMemory.h"
#include "core/SshKeyboardInteractive.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>

#include <cstdlib>
#include <cstring>
#include <utility>
#include <QCoreApplication>

namespace zetty {

using namespace builtin_ssh;

bool BuiltinSshWorker::verifyHostKey(int index, LIBSSH2_SESSION *session, QString *error)
{
    const BuiltinSshHop &hop = hopAt(index);
    size_t keyLen = 0;
    int keyType = 0;
    const char *key = libssh2_session_hostkey(session, &keyLen, &keyType);
    Q_UNUSED(keyType);
    if (!key || keyLen == 0) {
        if (error)
            *error = sessionError(session, QCoreApplication::translate("zetty", "无法获取远程主机密钥"));
        return false;
    }
    QByteArray keyBlob(key, static_cast<int>(keyLen));
    const QString keyTypeName = hostKeyTypeName(key, keyLen);
    const QString fingerprint = hostKeyFingerprint(key, keyLen);
    const QString hopLabel = hopTitle(index);
    const QString hostLine = hop.port == 22
        ? hop.host
        : QStringLiteral("[%1]:%2").arg(hop.host).arg(hop.port);

    Libssh2KnownHostsPtr knownHosts(libssh2_knownhost_init(session));
    if (!knownHosts) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法初始化 known_hosts 校验");
        return false;
    }
    int check = LIBSSH2_KNOWNHOST_CHECK_NOTFOUND;
    const QString path = plan_.knownHostsPath;
    if (!path.isEmpty() && QFileInfo::exists(path)) {
#ifdef Q_OS_WIN
        // Use Qt for Unicode paths and normalize CRLF before parsing each key.
        QFile file(path);
        bool loaded = file.open(QIODevice::ReadOnly | QIODevice::Text);
        while (loaded && !file.atEnd()) {
            const QByteArray line = file.readLine();
            loaded = !line.isEmpty()
                && libssh2_knownhost_readline(knownHosts.get(), line.constData(), line.size(),
                                              LIBSSH2_KNOWNHOST_FILE_OPENSSH) >= 0;
        }
        loaded = loaded && file.error() == QFileDevice::NoError;
#else
        const QByteArray pathBytes = QFile::encodeName(path);
        const bool loaded = libssh2_knownhost_readfile(knownHosts.get(), pathBytes.constData(),
                                                       LIBSSH2_KNOWNHOST_FILE_OPENSSH) >= 0;
#endif
        if (!loaded) {
            if (error) {
                *error = QCoreApplication::translate("zetty",
                    "无法读取 known_hosts 文件 %1，已拒绝在未校验主机密钥的情况下连接")
                             .arg(path);
            }
            return false;
        }
    }
    const QByteArray hostBytes = hop.host.toUtf8();
    check = libssh2_knownhost_checkp(
        knownHosts.get(), hostBytes.constData(), hop.port, key, keyLen,
        LIBSSH2_KNOWNHOST_TYPE_PLAIN | LIBSSH2_KNOWNHOST_KEYENC_RAW, nullptr);
    knownHosts.reset();

    if (check == LIBSSH2_KNOWNHOST_CHECK_MATCH)
        return true;
    if (check == LIBSSH2_KNOWNHOST_CHECK_MISMATCH) {
        if (error) {
            *error = QCoreApplication::translate("zetty",
                "主机 %1 的密钥与 known_hosts 中的记录不匹配，可能存在中间人攻击。"
                "已拒绝连接；如确认主机密钥确实变更，请手动更新 %2")
                .arg(hostLine, plan_.knownHostsPath);
        }
        return false;
    }
    if (check != LIBSSH2_KNOWNHOST_CHECK_NOTFOUND) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法校验 %1 的主机密钥（known_hosts 检查失败）").arg(hostLine);
        return false;
    }

    SshPromptRequest request;
    request.type = SshPromptRequest::Type::HostKeyUnknown;
    request.hopTitle = hopLabel;
    request.host = hop.host;
    request.port = hop.port;
    request.user = hop.user;
    request.keyTypeName = keyTypeName;
    request.fingerprint = fingerprint;
    request.knownHostsPath = plan_.knownHostsPath;
    const SshPromptResponse response = ask(request);
    if (!response.accepted) {
        if (error)
            *error = QCoreApplication::translate("zetty", "已拒绝 %1 的未知主机密钥，连接已取消").arg(hostLine);
        return false;
    }
    if (response.remember) {
        if (!appendKnownHost(hop, keyTypeName, keyBlob, error))
            return false;
    }
    return true;
}

bool BuiltinSshWorker::appendKnownHost(const BuiltinSshHop &hop, const QString &keyType,
                                       const QByteArray &keyBlob, QString *error)
{
    return KnownHostsStore::appendEntry(plan_.knownHostsPath, hop.host, hop.port,
                                        keyType, keyBlob, error);
}

BuiltinSshWorker::AuthResult BuiltinSshWorker::tryAgent(int index, LIBSSH2_SESSION *session)
{
    Q_UNUSED(index);
#ifndef Q_OS_WIN
    if (qgetenv("SSH_AUTH_SOCK").isEmpty())
        return {AuthStatus::Unavailable, QCoreApplication::translate("zetty", "SSH_AUTH_SOCK 未设置")};
#endif
    Libssh2AgentPtr agent(libssh2_agent_init(session));
    if (!agent)
        return {AuthStatus::Failed, sessionError(session, QCoreApplication::translate("zetty", "无法初始化 ssh-agent"))};
    if (libssh2_agent_connect(agent.get()) != 0)
        return {AuthStatus::Failed, QCoreApplication::translate("zetty", "无法连接 ssh-agent（请确认 ssh-agent 正在运行）")};
    const auto disconnectAgent = qScopeGuard([&agent]() {
        libssh2_agent_disconnect(agent.get());
    });
    if (libssh2_agent_list_identities(agent.get()) != 0)
        return {AuthStatus::Failed, QCoreApplication::translate("zetty", "无法读取 ssh-agent 中的密钥列表")};
    struct libssh2_agent_publickey *identity = nullptr;
    struct libssh2_agent_publickey *previous = nullptr;
    bool anyIdentity = false;
    bool success = false;
    for (;;) {
        const int rc = libssh2_agent_get_identity(agent.get(), &identity, previous);
        if (rc == 1)
            break;
        if (rc < 0)
            break;
        anyIdentity = true;
        if (libssh2_agent_userauth(agent.get(), hopAt(index).user.toUtf8().constData(), identity) == 0) {
            success = true;
            break;
        }
        previous = identity;
    }
    if (success)
        return {AuthStatus::Ok, QString()};
    if (!anyIdentity)
        return {AuthStatus::Failed, QCoreApplication::translate("zetty", "ssh-agent 中没有可用密钥")};
    return {AuthStatus::Failed, QCoreApplication::translate("zetty", "ssh-agent 中的密钥均未通过认证")};
}

BuiltinSshWorker::AuthResult BuiltinSshWorker::tryPublicKey(int index, LIBSSH2_SESSION *session)
{
    const BuiltinSshHop &hop = hopAt(index);
    if (hop.identityFile.trimmed().isEmpty())
        return {AuthStatus::Unavailable, QCoreApplication::translate("zetty", "未配置私钥文件")};
    const QString privatePath = ConfigStore::expandHome(hop.identityFile.trimmed());
    const QString publicPath = privatePath + QStringLiteral(".pub");
    if (!QFileInfo::exists(privatePath))
        return {AuthStatus::Failed, QCoreApplication::translate("zetty", "私钥文件不存在：%1").arg(privatePath)};
    if (!QFileInfo::exists(publicPath))
        return {AuthStatus::Failed, QCoreApplication::translate("zetty", "找不到公钥文件 %1（内置 SSH 需要同名的 .pub 文件）").arg(publicPath)};

    QString passphrase;
    StringCleanser passphraseCleanser(&passphrase);
    if (keyFileLooksEncrypted(privatePath)) {
        SshPromptRequest request;
        request.type = SshPromptRequest::Type::Passphrase;
        request.vaultKey = hopVaultKey(index, CredentialVaultKey::Kind::Passphrase);
        request.fallbackVaultKey =
            hopFallbackVaultKey(index, CredentialVaultKey::Kind::Passphrase);
        request.hopTitle = hopTitle(index);
        request.host = hop.host;
        request.port = hop.port;
        request.user = hop.user;
        request.identityFile = privatePath;
        SshPromptResponse response = ask(request);
        if (!response.accepted) {
            cleanseString(&response.secret);
            return {AuthStatus::Aborted, QCoreApplication::translate("zetty", "用户取消输入密钥口令")};
        }
        passphrase = std::move(response.secret);
    }

    const QByteArray user = hop.user.toUtf8();
    QByteArray pass = passphrase.toUtf8();
    ByteArrayCleanser passCleanser(&pass);
#ifdef Q_OS_WIN
    QFile publicKey(publicPath);
    QFile privateKey(privatePath);
    if (!publicKey.open(QIODevice::ReadOnly) || !privateKey.open(QIODevice::ReadOnly))
        return {AuthStatus::Failed, QCoreApplication::translate("zetty", "无法读取密钥文件：%1").arg(privatePath)};
    const QByteArray pub = publicKey.readAll();
    QByteArray priv = privateKey.readAll();
    ByteArrayCleanser privateKeyCleanser(&priv);
    const int rc = libssh2_userauth_publickey_frommemory(
        session, user.constData(), user.size(), pub.constData(), pub.size(),
        priv.constData(), priv.size(), pass.isEmpty() ? nullptr : pass.constData());
#else
    const QByteArray pub = QFile::encodeName(publicPath);
    const QByteArray priv = QFile::encodeName(privatePath);
    const int rc = libssh2_userauth_publickey_fromfile_ex(
        session, user.constData(), static_cast<unsigned int>(user.size()),
        pub.constData(), priv.constData(), pass.isEmpty() ? nullptr : pass.constData());
#endif
    if (rc == 0)
        return {AuthStatus::Ok, QString()};
    return {AuthStatus::Failed,
            sessionError(session, QCoreApplication::translate("zetty", "公钥认证失败（%1）").arg(privatePath))};
}

BuiltinSshWorker::AuthResult BuiltinSshWorker::tryPassword(int index, LIBSSH2_SESSION *session)
{
    const BuiltinSshHop &hop = hopAt(index);
    SshPromptRequest request;
    request.type = SshPromptRequest::Type::Password;
    request.vaultKey = hopVaultKey(index, CredentialVaultKey::Kind::Password);
    request.fallbackVaultKey =
        hopFallbackVaultKey(index, CredentialVaultKey::Kind::Password);
    request.hopTitle = hopTitle(index);
    request.host = hop.host;
    request.port = hop.port;
    request.user = hop.user;
    SshPromptResponse response = ask(request);
    if (!response.accepted) {
        cleanseString(&response.secret);
        return {AuthStatus::Aborted, QCoreApplication::translate("zetty", "用户取消输入密码")};
    }
    const QByteArray user = hop.user.toUtf8();
    QByteArray password = response.secret.toUtf8();
    ByteArrayCleanser passwordCleanser(&password);
    cleanseString(&response.secret);
    const int rc = libssh2_userauth_password_ex(
        session, user.constData(), static_cast<unsigned int>(user.size()),
        password.constData(), static_cast<unsigned int>(password.size()), nullptr);
    if (rc == 0)
        return {AuthStatus::Ok, QString()};
    return {AuthStatus::Failed, sessionError(session, QCoreApplication::translate("zetty", "密码认证失败"))};
}

BuiltinSshWorker::AuthResult BuiltinSshWorker::tryKeyboardInteractive(
    int index, LIBSSH2_SESSION *session)
{
    const BuiltinSshHop &hop = hopAt(index);
    if (session_->cancelled.load())
        return {AuthStatus::Aborted, QCoreApplication::translate("zetty", "连接已取消")};

    keyboardInteractiveAborted_ = false;
    keyboardInteractiveAbortReason_.clear();
    keyboardInteractiveRounds_ = 0;
    keyboardInteractiveNode_ = index;
    *libssh2_session_abstract(session) = this;

    const QByteArray user = hop.user.toUtf8();
    const int rc = libssh2_userauth_keyboard_interactive_ex(
        session, user.constData(), static_cast<unsigned int>(user.size()),
        &BuiltinSshWorker::keyboardInteractiveCallback);
    keyboardInteractiveNode_ = -1;
    if (keyboardInteractiveAborted_) {
        return {AuthStatus::Aborted,
                keyboardInteractiveAbortReason_.isEmpty()
                    ? QCoreApplication::translate("zetty", "用户取消键盘交互验证")
                    : keyboardInteractiveAbortReason_};
    }
    if (rc == 0)
        return {AuthStatus::Ok, QString()};
    return {AuthStatus::Failed,
            sessionError(session, QCoreApplication::translate("zetty", "键盘交互认证失败"))};
}

void BuiltinSshWorker::keyboardInteractiveCallback(
    const char *name, int nameLength, const char *instruction, int instructionLength,
    int numPrompts, const LIBSSH2_USERAUTH_KBDINT_PROMPT *prompts,
    LIBSSH2_USERAUTH_KBDINT_RESPONSE *responses, void **abstract)
{
    Q_UNUSED(name);
    Q_UNUSED(nameLength);
    BuiltinSshWorker *self =
        abstract ? static_cast<BuiltinSshWorker *>(*abstract) : nullptr;
    if (!self || !responses || numPrompts < 0)
        return;
    self->handleKeyboardInteractive(instruction, instructionLength, numPrompts,
                                    prompts, responses);
}

void BuiltinSshWorker::handleKeyboardInteractive(
    const char *instruction, int instructionLength, int numPrompts,
    const LIBSSH2_USERAUTH_KBDINT_PROMPT *prompts,
    LIBSSH2_USERAUTH_KBDINT_RESPONSE *responses)
{
    auto setResponse = [&](int index, const QByteArray &bytes) -> bool {
        if (index < 0 || index >= numPrompts)
            return false;
        const size_t size = static_cast<size_t>(bytes.size());
        char *text = static_cast<char *>(std::malloc(size + 1));
        if (!text)
            return false;
        if (size > 0)
            std::memcpy(text, bytes.constData(), size);
        text[size] = '\0';
        responses[index].text = text;
        responses[index].length = static_cast<unsigned int>(size);
        return true;
    };
    auto fillEmpty = [&](int from) {
        for (int i = from; i < numPrompts; ++i) {
            if (!responses[i].text)
                setResponse(i, QByteArray());
        }
    };
    for (int i = 0; i < numPrompts; ++i) {
        responses[i].text = nullptr;
        responses[i].length = 0;
    }

    if (keyboardInteractiveAborted_ || session_->cancelled.load()
        || keyboardInteractiveNode_ < 0) {
        if (!keyboardInteractiveAborted_ && session_->cancelled.load())
            keyboardInteractiveAbortReason_ = QCoreApplication::translate("zetty", "连接已取消");
        keyboardInteractiveAborted_ = true;
        fillEmpty(0);
        return;
    }
    if (numPrompts > 8) {
        keyboardInteractiveAborted_ = true;
        keyboardInteractiveAbortReason_ =
            QCoreApplication::translate("zetty", "服务器请求的键盘交互验证项目数量无效（%1 项）").arg(numPrompts);
        fillEmpty(0);
        return;
    }
    if (++keyboardInteractiveRounds_ > 16) {
        keyboardInteractiveAborted_ = true;
        keyboardInteractiveAbortReason_ =
            QCoreApplication::translate("zetty", "服务器要求过多轮键盘交互验证");
        fillEmpty(0);
        return;
    }
    if (numPrompts == 0)
        return;

    const int nodeIndex = keyboardInteractiveNode_;
    const BuiltinSshHop &hop = hopAt(nodeIndex);
    auto limitedText = [](const char *text, int length) {
        if (!text || length <= 0)
            return QString();
        return QString::fromUtf8(text, qMin(length, 4096));
    };

    SshKeyboardInteractiveRound round;
    round.instruction = limitedText(instruction, instructionLength);
    round.prompts.reserve(numPrompts);
    for (int i = 0; i < numPrompts; ++i) {
        SshKeyboardInteractivePrompt prompt;
        if (prompts) {
            if (prompts[i].text) {
                const unsigned int length = qMin<unsigned int>(prompts[i].length, 4096);
                prompt.text = QString::fromUtf8(
                    reinterpret_cast<const char *>(prompts[i].text), static_cast<int>(length));
            }
            prompt.echo = prompts[i].echo != 0;
        }
        round.prompts.append(prompt);
    }

    SshPromptRequest base;
    base.type = SshPromptRequest::Type::KeyboardInteractive;
    base.hopTitle = hopTitle(nodeIndex);
    base.host = hop.host;
    base.port = hop.port;
    base.user = hop.user;
    SshKeyboardInteractiveResult result =
        collectKeyboardInteractiveResponses(
            round, base,
            [this](const SshPromptRequest &request) { return ask(request); });
    if (!result.accepted || result.responses.size() != numPrompts) {
        keyboardInteractiveAborted_ = true;
        keyboardInteractiveAbortReason_ = result.error.isEmpty()
            ? QCoreApplication::translate("zetty", "用户取消键盘交互验证")
            : result.error;
        for (QString &secret : result.responses)
            cleanseString(&secret);
        result.responses.clear();
        fillEmpty(0);
        return;
    }
    for (int i = 0; i < numPrompts; ++i) {
        QByteArray bytes = result.responses.at(i).toUtf8();
        ByteArrayCleanser bytesCleanser(&bytes);
        if (!setResponse(i, bytes)) {
            keyboardInteractiveAborted_ = true;
            keyboardInteractiveAbortReason_ =
                QCoreApplication::translate("zetty", "无法分配键盘交互验证响应");
            for (QString &secret : result.responses)
                cleanseString(&secret);
            result.responses.clear();
            fillEmpty(i + 1);
            return;
        }
    }
    for (QString &secret : result.responses)
        cleanseString(&secret);
    result.responses.clear();
}

bool BuiltinSshWorker::authenticateNode(int index, LIBSSH2_SESSION *session, QString *error)
{
    const BuiltinSshHop &hop = hopAt(index);
    if (hop.user.trimmed().isEmpty()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "%1 未填写用户名").arg(hopTitle(index));
        return false;
    }
    const SshAuthMethod method = hop.authMethod;
    const QString title = hopTitle(index);
    QStringList attempts;

    auto abortWith = [&](const QString &message) {
        if (error)
            *error = message;
        return false;
    };

    if (method == SshAuthMethod::Agent) {
        const AuthResult r = tryAgent(index, session);
        if (r.status == AuthStatus::Ok)
            return true;
        return abortWith(QCoreApplication::translate("zetty", "%1 认证失败：%2").arg(title, r.message));
    }
    if (method == SshAuthMethod::PublicKey) {
        const AuthResult r = tryPublicKey(index, session);
        if (r.status == AuthStatus::Ok)
            return true;
        return abortWith(QCoreApplication::translate("zetty", "%1 认证失败：%2").arg(title, r.message));
    }
    if (method == SshAuthMethod::Password) {
        const AuthResult r = tryPassword(index, session);
        if (r.status == AuthStatus::Ok)
            return true;
        return abortWith(QCoreApplication::translate("zetty", "%1 认证失败：%2").arg(title, r.message));
    }
    if (method == SshAuthMethod::KeyboardInteractive) {
        const AuthResult r = tryKeyboardInteractive(index, session);
        if (r.status == AuthStatus::Ok)
            return true;
        return abortWith(QCoreApplication::translate("zetty", "%1 认证失败：%2").arg(title, r.message));
    }

    // auto: agent, key file, then password and/or keyboard-interactive.
    QStringList attemptedMethods;
#ifndef Q_OS_WIN
    if (!qgetenv("SSH_AUTH_SOCK").isEmpty())
#endif
    {
        const AuthResult r = tryAgent(index, session);
        if (r.status == AuthStatus::Ok)
            return true;
        if (r.status == AuthStatus::Aborted)
            return abortWith(QCoreApplication::translate("zetty", "%1 认证已取消：%2").arg(title, r.message));
        attempts.append(r.message);
        attemptedMethods.append(QStringLiteral("ssh-agent"));
    }
    if (!hop.identityFile.trimmed().isEmpty()) {
        const AuthResult r = tryPublicKey(index, session);
        if (r.status == AuthStatus::Ok)
            return true;
        if (r.status == AuthStatus::Aborted)
            return abortWith(QCoreApplication::translate("zetty", "%1 认证已取消：%2").arg(title, r.message));
        attempts.append(r.message);
        attemptedMethods.append(QCoreApplication::translate("zetty", "公钥"));
    }

    const QByteArray user = hop.user.toUtf8();
    const char *methodList =
        libssh2_userauth_list(session, user.constData(),
                              static_cast<unsigned int>(user.size()));
    if (!methodList && libssh2_userauth_authenticated(session))
        return true;
    QStringList advertised;
    if (methodList) {
        for (const QString &raw :
             QString::fromLatin1(methodList).split(QLatin1Char(','))) {
            const QString value = raw.trimmed().toLower();
            if (!value.isEmpty())
                advertised.append(value);
        }
    }
    const bool haveMethodList = methodList != nullptr;
    const bool tryPasswordMethod =
        !haveMethodList || advertised.contains(QStringLiteral("password"));
    const bool tryKeyboardMethod =
        !haveMethodList || advertised.contains(QStringLiteral("keyboard-interactive"));

    if (tryPasswordMethod) {
        const AuthResult r = tryPassword(index, session);
        if (r.status == AuthStatus::Ok)
            return true;
        if (r.status == AuthStatus::Aborted)
            return abortWith(QCoreApplication::translate("zetty", "%1 认证已取消：%2").arg(title, r.message));
        attempts.append(r.message);
        attemptedMethods.append(QCoreApplication::translate("zetty", "密码"));
    }
    if (tryKeyboardMethod) {
        const AuthResult r = tryKeyboardInteractive(index, session);
        if (r.status == AuthStatus::Ok)
            return true;
        if (r.status == AuthStatus::Aborted)
            return abortWith(QCoreApplication::translate("zetty", "%1 认证已取消：%2").arg(title, r.message));
        attempts.append(r.message);
        attemptedMethods.append(QCoreApplication::translate("zetty", "键盘交互"));
    }
    if (error) {
        if (attemptedMethods.isEmpty()) {
            *error = QCoreApplication::translate("zetty",
                         "%1 认证失败：服务器提供的认证方式（%2）中没有可用的自动认证选项")
                         .arg(title,
                              advertised.isEmpty() ? QCoreApplication::translate("zetty", "未知")
                                                   : advertised.join(QStringLiteral("、")));
        } else {
            *error = QCoreApplication::translate("zetty", "%1 认证失败（自动认证已尝试 %2）：%3")
                         .arg(title, attemptedMethods.join(QStringLiteral("、")),
                              attempts.isEmpty() ? QCoreApplication::translate("zetty", "无详细信息")
                                                 : attempts.join(QStringLiteral("；")));
        }
    }
    return false;
}


} // namespace zetty
