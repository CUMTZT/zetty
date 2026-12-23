#include "core/BuiltinSshInternal.h"

#include "core/PosixError.h"
#include "core/SecureMemory.h"
#include "core/UnixFd.h"

#include <QElapsedTimer>

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace zerminal {

using namespace builtin_ssh;

namespace {

bool resolveTunnelTarget(const QString &host, int port,
                         std::vector<TunnelAddress> *addresses)
{
    if (!addresses)
        return false;
    addresses->clear();
    const QByteArray hostBytes = host.toUtf8();
    const QByteArray portBytes = QByteArray::number(port);
    struct addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    struct addrinfo *rawResults = nullptr;
    if (::getaddrinfo(hostBytes.constData(), portBytes.constData(), &hints, &rawResults) != 0)
        return false;
    for (struct addrinfo *ai = rawResults; ai; ai = ai->ai_next) {
        if (!ai->ai_addr || ai->ai_addrlen > sizeof(sockaddr_storage))
            continue;
        TunnelAddress entry;
        entry.family = ai->ai_family;
        entry.socktype = ai->ai_socktype;
        entry.protocol = ai->ai_protocol;
        entry.length = static_cast<socklen_t>(ai->ai_addrlen);
        std::memcpy(&entry.address, ai->ai_addr, ai->ai_addrlen);
        addresses->push_back(entry);
    }
    ::freeaddrinfo(rawResults);
    return !addresses->empty();
}

} // namespace

void BuiltinSshWorker::startTunnel(BuiltinSshPlan plan, SshTunnel tunnel)
{
    plan_ = plan;
    tunnel_ = tunnel;
    tunnel_.type = tunnel_.type.trimmed().toLower();
    socksAuthEnabled_ = tunnel_.type == QLatin1String("dynamic")
        && !tunnel_.socksUsername.trimmed().isEmpty();
    socksUsername_ = socksAuthEnabled_ ? tunnel_.socksUsername.trimmed() : QString();
    socksPassword_.clear();
    if (socksAuthEnabled_ && socksUsername_.toUtf8().size() > 255) {
        finish(255, false, QStringLiteral("SOCKS5 用户名不能超过 255 字节"));
        return;
    }
    keepAlive_ = plan.keepAlive;

    if (session_->cancelled.load()) {
        finish(255, false, QStringLiteral("连接已取消"));
        return;
    }
    QString error;
    if (!connectAll(&error)) {
        finish(255, false, error);
        return;
    }
    if (session_->cancelled.load()) {
        finish(255, false, QStringLiteral("连接已取消"));
        return;
    }
    if (socksAuthEnabled_) {
        SshPromptRequest request;
        request.type = SshPromptRequest::SocksPassword;
        request.vaultKey =
            QStringLiteral("tunnel:%1:socks-password").arg(tunnel_.id);
        request.hopTitle = tunnel_.name.trimmed().isEmpty()
            ? QStringLiteral("SOCKS5 动态隧道")
            : QStringLiteral("SOCKS5 动态隧道 · %1").arg(tunnel_.name.trimmed());
        request.host = tunnel_.listenAddress.trimmed().isEmpty()
            ? QStringLiteral("127.0.0.1") : tunnel_.listenAddress.trimmed();
        request.port = tunnel_.listenPort;
        request.user = socksUsername_;
        SshPromptResponse response = ask(request);
        StringCleanser responseCleanser(&response.secret);
        if (!response.accepted) {
            finish(255, false, QStringLiteral("用户取消输入 SOCKS5 密码"));
            return;
        }
        if (response.secret.isEmpty()) {
            finish(255, false, QStringLiteral("SOCKS5 密码不能为空"));
            return;
        }
        if (response.secret.toUtf8().size() > 255) {
            finish(255, false, QStringLiteral("SOCKS5 密码不能超过 255 字节"));
            return;
        }
        socksPassword_ = response.secret;
    }
    emitConnectionProgress(nodeCount() - 1, SshConnectionStage::Tunnel,
                           SshConnectionState::Running, QStringLiteral("启动隧道"));
    if (!setupTunnelForwarding(&error)) {
        emitConnectionProgress(nodeCount() - 1, SshConnectionStage::Tunnel,
                               SshConnectionState::Failed, error);
        finish(255, false, error);
        return;
    }
    emitConnectionProgress(nodeCount() - 1, SshConnectionStage::Tunnel,
                           SshConnectionState::Succeeded);
    emitConnectionProgress(nodeCount() - 1, SshConnectionStage::Ready,
                           SshConnectionState::Succeeded);
    emit connected();

    QString loopError;
    if (!runTunnelLoop(&loopError)) {
        if (session_->cancelled.load())
            finish(0, false, QStringLiteral("隧道已关闭"));
        else
            finish(255, false, loopError.isEmpty() ? QStringLiteral("隧道连接已断开")
                                                   : loopError);
        return;
    }
    finish(0, false, QStringLiteral("隧道已关闭"));
}

bool BuiltinSshWorker::setupTunnelForwarding(QString *error)
{
    if (!finalSession_ || finalFd_ < 0) {
        if (error)
            *error = QStringLiteral("内部错误：没有可用的 SSH 会话");
        return false;
    }
    if (tunnel_.type == QLatin1String("remote")) {
        const QString bindAddress = tunnel_.listenAddress.trimmed();
        const QByteArray bindHost = bindAddress.isEmpty()
            ? QByteArrayLiteral("localhost")
            : bindAddress.toUtf8();
        libssh2_session_set_blocking(finalSession_, 1);
        tunnelForwardListener_ = libssh2_channel_forward_listen_ex(
            finalSession_, bindHost.constData(), tunnel_.listenPort, nullptr, 16);
        const int lastError =
            tunnelForwardListener_ ? 0 : libssh2_session_last_errno(finalSession_);
        libssh2_session_set_blocking(finalSession_, 0);
        if (!tunnelForwardListener_) {
            if (error) {
                if (lastError == LIBSSH2_ERROR_REQUEST_DENIED) {
                    *error = QStringLiteral("远端端口 %1 可能已被占用或不被允许转发")
                                 .arg(tunnel_.listenPort);
                } else {
                    *error = sessionError(
                        finalSession_,
                        QStringLiteral("无法在远端监听端口 %1").arg(tunnel_.listenPort));
                }
            }
            return false;
        }
        if (!resolveTunnelTarget(tunnel_.targetHost, tunnel_.targetPort,
                                 &tunnelTargetAddresses_)) {
            if (error) {
                *error = QStringLiteral("无法解析本地转发目标 %1:%2")
                             .arg(tunnel_.targetHost)
                             .arg(tunnel_.targetPort);
            }
            return false;
        }
        return true;
    }
    if (tunnel_.type != QLatin1String("local") && tunnel_.type != QLatin1String("dynamic")) {
        if (error)
            *error = QStringLiteral("未知的隧道类型：%1").arg(tunnel_.type);
        return false;
    }

    int errorCode = 0;
    const int fd = createTunnelListener(tunnel_.listenAddress, tunnel_.listenPort,
                                        &errorCode, error);
    if (fd < 0)
        return false;
    if (!session_->watchSocket(fd)) {
        ::close(fd);
        if (error)
            *error = QStringLiteral("连接已取消");
        return false;
    }
    tunnelListenFd_ = fd;
    return true;
}

bool BuiltinSshWorker::runTunnelLoop(QString *error)
{
    if (!finalSession_ || finalFd_ < 0) {
        if (error)
            *error = QStringLiteral("内部错误：没有可用的 SSH 会话");
        return false;
    }
    setNonBlocking(finalFd_, true);
    libssh2_session_set_blocking(finalSession_, 0);
    tunnelFatalError_.clear();
    if (keepAlive_) {
        libssh2_keepalive_config(finalSession_, 1, kKeepAliveIntervalSeconds);
        keepAliveTimer_.start();
    }

    while (!session_->cancelled.load()) {
        pumpTunnel();
        if (!tunnelFatalError_.isEmpty()) {
            if (error)
                *error = tunnelFatalError_;
            return false;
        }
        if (session_->cancelled.load())
            break;

        if (keepAlive_ && keepAliveTimer_.elapsed() >= 15000) {
            int secondsToNext = kKeepAliveIntervalSeconds;
            if (libssh2_keepalive_send(finalSession_, &secondsToNext)
                == LIBSSH2_ERROR_EAGAIN) {
                noteTunnelBlockDirections();
            }
            keepAliveTimer_.restart();
        }

        std::vector<struct pollfd> fds;
        int finalIndex = -1;
        int listenIndex = -1;
        short finalEvents = 0;
        if (tunnelBlockDirections_ & LIBSSH2_SESSION_BLOCK_INBOUND)
            finalEvents |= POLLIN;
        if (tunnelBlockDirections_ & LIBSSH2_SESSION_BLOCK_OUTBOUND)
            finalEvents |= POLLOUT;
        bool hasActiveChannelOpen = false;
        for (const TunnelClient &client : tunnelClients_) {
            if (client.channelOpenActive) {
                hasActiveChannelOpen = true;
                break;
            }
        }
        if (tunnelForwardListener_ || hasActiveChannelOpen)
            finalEvents |= POLLIN;
        if (finalFd_ >= 0) {
            struct pollfd pfd;
            pfd.fd = finalFd_;
            pfd.events = finalEvents;
            pfd.revents = 0;
            finalIndex = static_cast<int>(fds.size());
            fds.push_back(pfd);
        }
        if (tunnelListenFd_ >= 0) {
            struct pollfd pfd;
            pfd.fd = tunnelListenFd_;
            pfd.events = POLLIN;
            pfd.revents = 0;
            listenIndex = static_cast<int>(fds.size());
            fds.push_back(pfd);
        }
        for (const TunnelClient &client : tunnelClients_) {
            if (client.fd < 0)
                continue;
            short events = 0;
            if (client.channelOpenRequested) {
                // Register the fd with no requested events so POLLHUP still
                // wakes the loop if the local peer disconnects while queued.
                events = 0;
#ifdef POLLRDHUP
                if (!client.localReadClosed)
                    events |= POLLRDHUP;
#endif
            } else if (client.localConnectPending) {
                events = POLLOUT;
            } else {
                const bool handshake = client.socksStage == Socks5Stage::Greeting
                    || client.socksStage == Socks5Stage::Auth
                    || client.socksStage == Socks5Stage::Request;
                if (!client.localReadClosed) {
                    if (handshake && client.handshake.size() < kMaxSocksHandshake) {
                        events |= POLLIN;
                    } else if (client.channel
                               && client.toRemote.size() < static_cast<int>(kMaxTunnelBuffer)) {
                        events |= POLLIN;
                    }
                }
                if (!client.toClient.isEmpty())
                    events |= POLLOUT;
            }
            if (events == 0 && !client.channelOpenRequested)
                continue;
            struct pollfd pfd;
            pfd.fd = client.fd;
            pfd.events = events;
            pfd.revents = 0;
            fds.push_back(pfd);
        }
        if (finalIndex < 0) {
            if (error)
                *error = QStringLiteral("内部错误：SSH 会话套接字已关闭");
            return false;
        }

        const int rc = ::poll(fds.data(), static_cast<nfds_t>(fds.size()),
                              kTunnelPollIntervalMs);
        if (rc < 0) {
            if (errno == EINTR)
                continue;
            if (session_->cancelled.load())
                break;
            if (error) {
                *error = QStringLiteral("隧道网络轮询失败：%1")
                             .arg(posixErrorString(errno));
            }
            return false;
        }
        if (session_->cancelled.load())
            break;
        if (fds[static_cast<size_t>(finalIndex)].revents
            & (POLLERR | POLLHUP | POLLNVAL)) {
            if (error)
                *error = QStringLiteral("SSH 隧道连接已断开");
            return false;
        }
        if (listenIndex >= 0
            && (fds[static_cast<size_t>(listenIndex)].revents
                & (POLLERR | POLLHUP | POLLNVAL))) {
            if (error)
                *error = QStringLiteral("本地隧道监听已失效");
            return false;
        }
    }
    return true;
}

void BuiltinSshWorker::noteTunnelBlockDirections()
{
    if (!finalSession_)
        return;
    const int directions = libssh2_session_block_directions(finalSession_);
    tunnelBlockDirections_ |=
        directions & (LIBSSH2_SESSION_BLOCK_INBOUND | LIBSSH2_SESSION_BLOCK_OUTBOUND);
}

BuiltinSshWorker::TunnelOpenState BuiltinSshWorker::pumpTunnelChannelOpen(
    TunnelClient &client)
{
    if (!finalSession_ || session_->cancelled.load())
        return TunnelOpenState::Failed;
    LIBSSH2_CHANNEL *channel = libssh2_channel_direct_tcpip_ex(
        finalSession_, client.channelHost.constData(), client.channelPort,
        "127.0.0.1", 0);
    if (channel) {
        client.channel = channel;
        client.channelHost.clear();
        return TunnelOpenState::Opened;
    }
    if (libssh2_session_last_errno(finalSession_) == LIBSSH2_ERROR_EAGAIN) {
        noteTunnelBlockDirections();
        return TunnelOpenState::Pending;
    }
    client.channelHost.clear();
    return TunnelOpenState::Failed;
}

void BuiltinSshWorker::dispatchTunnelChannelOpens()
{
    if (!finalSession_ || session_->cancelled.load())
        return;
    const qint64 timeoutMs = plan_.connectTimeout > 0
        ? static_cast<qint64>(plan_.connectTimeout) * 1000
        : 15000;
    for (;;) {
        TunnelClient *active = nullptr;
        for (TunnelClient &client : tunnelClients_) {
            if (client.channelOpenActive) {
                active = &client;
                break;
            }
        }
        if (!active) {
            for (TunnelClient &client : tunnelClients_) {
                if (client.fatal || client.channelOpenActive
                    || !client.channelOpenRequested) {
                    continue;
                }
                client.channelOpenActive = true;
                client.channelOpenTimer.start();
                active = &client;
                break;
            }
            if (!active)
                return;
        }
        if (active->fatal) {
            active->channelOpenActive = false;
            active->channelOpenRequested = false;
            continue;
        }
        if (active->channelOpenTimer.elapsed() >= timeoutMs) {
            tunnelFatalError_ = QStringLiteral("建立隧道转发通道超时");
            return;
        }
        const TunnelOpenState state = pumpTunnelChannelOpen(*active);
        if (state == TunnelOpenState::Pending)
            return;
        active->channelOpenActive = false;
        active->channelOpenRequested = false;
        if (state == TunnelOpenState::Opened) {
            if (active->channelOpenCanceled || active->fatal
                || session_->cancelled.load()) {
                LIBSSH2_CHANNEL *channel = active->channel;
                active->channel = nullptr;
                if (channel && finalSession_) {
                    libssh2_session_set_blocking(finalSession_, 1);
                    libssh2_channel_free(channel);
                    libssh2_session_set_blocking(finalSession_, 0);
                }
                active->channelOpenCanceled = false;
                active->channelReplyToSocks = false;
                active->fatal = true;
            } else {
                finishTunnelChannelOpen(*active);
            }
        } else if (active->channelOpenCanceled) {
            active->channelOpenCanceled = false;
            active->channelReplyToSocks = false;
            active->channelHost.clear();
            active->fatal = true;
        } else {
            failTunnelChannelOpen(*active);
        }
    }
}

void BuiltinSshWorker::beginTunnelChannelOpen(TunnelClient &client,
                                              const QByteArray &host, int port,
                                              bool replyToSocks)
{
    client.channelHost = host;
    client.channelPort = port;
    client.channelReplyToSocks = replyToSocks;
    client.channelOpenRequested = true;
    client.channelOpenActive = false;
    client.channelOpenCanceled = false;
}

void BuiltinSshWorker::finishTunnelChannelOpen(TunnelClient &client)
{
    client.channelHost.clear();
    client.channelOpenRequested = false;
    client.channelOpenActive = false;
    client.channelOpenCanceled = false;
    if (!client.channelReplyToSocks)
        return;
    client.channelReplyToSocks = false;
    client.toClient.append(socks5Reply(0x00));
    client.socksStage = Socks5Stage::Connected;
    client.toRemote.append(client.handshake);
    client.handshake.clear();
}

void BuiltinSshWorker::failTunnelChannelOpen(TunnelClient &client)
{
    client.channelHost.clear();
    client.channelOpenRequested = false;
    client.channelOpenActive = false;
    client.channelOpenCanceled = false;
    if (client.channelReplyToSocks) {
        client.channelReplyToSocks = false;
        client.toClient.append(socks5Reply(0x01));
        client.socksFailed = true;
        client.socksStage = Socks5Stage::Failed;
        client.localReadClosed = true;
    } else {
        client.fatal = true;
    }
}

bool BuiltinSshWorker::startTunnelLocalConnect(TunnelClient &client)
{
    if (tunnelTargetAddresses_.empty()) {
        client.fatal = true;
        return false;
    }
    client.nextTunnelAddress = 0;
    client.connectTimer.invalidate();
    client.localConnectPending = true;
    pumpTunnelLocalConnect(client);
    return !client.fatal;
}

void BuiltinSshWorker::pumpTunnelLocalConnect(TunnelClient &client)
{
    if (!client.localConnectPending)
        return;
    const qint64 timeoutMs = plan_.connectTimeout > 0
        ? static_cast<qint64>(plan_.connectTimeout) * 1000
        : 15000;
    if (client.fd >= 0) {
        struct pollfd pfd;
        pfd.fd = client.fd;
        pfd.events = POLLOUT;
        pfd.revents = 0;
        const int pr = ::poll(&pfd, 1, 0);
        if (pr > 0) {
            int soError = 0;
            socklen_t soLength = sizeof(soError);
            const bool connected =
                ::getsockopt(client.fd, SOL_SOCKET, SO_ERROR, &soError, &soLength) == 0
                && soError == 0;
            if (connected) {
                client.localConnectPending = false;
                return;
            }
            session_->closeSocket(client.fd);
            client.fd = -1;
            client.connectTimer.invalidate();
        } else if (pr < 0 && errno != EINTR) {
            session_->closeSocket(client.fd);
            client.fd = -1;
            client.connectTimer.invalidate();
        } else if (client.connectTimer.isValid()
                   && client.connectTimer.elapsed() >= timeoutMs) {
            session_->closeSocket(client.fd);
            client.fd = -1;
            client.connectTimer.invalidate();
        } else {
            return;
        }
    }

    while (client.nextTunnelAddress < static_cast<int>(tunnelTargetAddresses_.size())) {
        const TunnelAddress &address =
            tunnelTargetAddresses_[static_cast<size_t>(client.nextTunnelAddress++)];
        const int fd = createSocket(address.family, address.socktype, address.protocol);
        if (fd < 0)
            continue;
        if (!setNonBlocking(fd, true)) {
            ::close(fd);
            continue;
        }
        const int rc = ::connect(
            fd, reinterpret_cast<const struct sockaddr *>(&address.address),
            address.length);
        if (rc == 0) {
            if (!session_->watchSocket(fd)) {
                ::close(fd);
                client.fatal = true;
                return;
            }
            client.fd = fd;
            client.localConnectPending = false;
            return;
        }
        if (errno == EINPROGRESS || errno == EWOULDBLOCK) {
            if (!session_->watchSocket(fd)) {
                ::close(fd);
                client.fatal = true;
                return;
            }
            client.fd = fd;
            client.connectTimer.start();
            return;
        }
        ::close(fd);
    }
    client.localConnectPending = false;
    client.fatal = true;
}

void BuiltinSshWorker::processTunnelSocks(TunnelClient &client)
{
    Socks5Config config;
    config.authEnabled = socksAuthEnabled_;
    config.username = socksUsername_;
    config.password = socksPassword_;
    for (;;) {
        if (client.socksFailed)
            return;
        QByteArray replies;
        const Socks5Result result = advanceSocks5(
            &client.socksStage, &client.handshake, &replies, config);
        client.toClient.append(replies);
        if (result.step == Socks5Step::NeedMoreData)
            return;
        if (result.step == Socks5Step::Continue)
            continue;
        if (result.step == Socks5Step::Failed) {
            client.socksFailed = true;
            client.localReadClosed = true;
            return;
        }
        beginTunnelChannelOpen(client, result.target.host.toUtf8(),
                               result.target.port, true);
        return;
    }
}

void BuiltinSshWorker::releaseTunnelClient(TunnelClient &client)
{
    if (client.channel) {
        if (finalSession_) {
            libssh2_session_set_blocking(finalSession_, 1);
            libssh2_channel_free(client.channel);
            libssh2_session_set_blocking(finalSession_, 0);
        }
        client.channel = nullptr;
    }
    if (client.fd >= 0) {
        session_->closeSocket(client.fd);
        client.fd = -1;
    }
}

void BuiltinSshWorker::dropFinishedTunnelClients()
{
    for (auto it = tunnelClients_.begin(); it != tunnelClients_.end();) {
        bool done = it->fatal;
        if (it->channel && it->remoteReadClosed && it->toClient.isEmpty())
            done = true;
        if (!it->channel && it->socksFailed && it->toClient.isEmpty())
            done = true;
        if (done) {
            releaseTunnelClient(*it);
            it = tunnelClients_.erase(it);
        } else {
            ++it;
        }
    }
}

void BuiltinSshWorker::pumpTunnel()
{
    if (!finalSession_)
        return;
    tunnelBlockDirections_ = 0;
    const bool dynamic = tunnel_.type == QLatin1String("dynamic");

    if (tunnelListenFd_ >= 0) {
        for (;;) {
            UniqueFd fd(acceptSocket(tunnelListenFd_));
            if (!fd.isValid()) {
                if (errno == EINTR)
                    continue;
                break;
            }
            if (tunnelClients_.size() >= static_cast<size_t>(kMaxTunnelClients)
                || session_->cancelled.load()) {
                continue;
            }
            if (!setNonBlocking(fd.get(), true) || !session_->watchSocket(fd.get())) {
                continue;
            }
            TunnelClient client;
            client.fd = fd.release();
            if (dynamic) {
                client.socksStage = Socks5Stage::Greeting;
            } else {
                beginTunnelChannelOpen(client, tunnel_.targetHost.toUtf8(),
                                       tunnel_.targetPort, false);
                if (client.fatal) {
                    releaseTunnelClient(client);
                    continue;
                }
            }
            tunnelClients_.push_back(std::move(client));
        }
    }

    if (tunnelForwardListener_) {
        for (;;) {
            LIBSSH2_CHANNEL *channel =
                libssh2_channel_forward_accept(tunnelForwardListener_);
            if (!channel) {
                if (libssh2_session_last_errno(finalSession_)
                    == LIBSSH2_ERROR_EAGAIN) {
                    noteTunnelBlockDirections();
                }
                break;
            }
            if (tunnelClients_.size() >= static_cast<size_t>(kMaxTunnelClients)
                || session_->cancelled.load()) {
                TunnelClient temp;
                temp.channel = channel;
                releaseTunnelClient(temp);
                continue;
            }
            TunnelClient client;
            client.channel = channel;
            client.socksStage = Socks5Stage::None;
            if (!startTunnelLocalConnect(client)) {
                releaseTunnelClient(client);
                continue;
            }
            tunnelClients_.push_back(std::move(client));
        }
    }

    dispatchTunnelChannelOpens();
    if (!tunnelFatalError_.isEmpty())
        return;

    for (TunnelClient &client : tunnelClients_) {
        if (client.fatal)
            continue;
        if (client.channelOpenRequested) {
            if (client.fd >= 0 && !client.channelOpenCanceled) {
                struct pollfd localPoll;
                localPoll.fd = client.fd;
                localPoll.events = 0;
                localPoll.revents = 0;
                const int pollResult = ::poll(&localPoll, 1, 0);
                const bool hardPollError = pollResult > 0
                    && (localPoll.revents & (POLLERR | POLLHUP | POLLNVAL));
                bool hardRecvError = false;
                if (!client.localReadClosed) {
                    char peek = 0;
                    ssize_t peeked = 0;
                    do {
                        peeked = ::recv(client.fd, &peek, 1, MSG_PEEK);
                    } while (peeked < 0 && errno == EINTR);
                    if (peeked == 0) {
                        // A client may half-close its write side immediately
                        // after sending the request; keep the fd open for the
                        // SOCKS/forwarded reply.
                        client.localReadClosed = true;
                    } else if (peeked < 0 && errno != EAGAIN
                               && errno != EWOULDBLOCK) {
                        hardRecvError = true;
                    }
                }
                if (hardPollError || hardRecvError) {
                    session_->closeSocket(client.fd);
                    client.fd = -1;
                    client.localReadClosed = true;
                    if (client.channelOpenActive) {
                        client.channelOpenCanceled = true;
                    } else {
                        client.channelOpenRequested = false;
                        client.channelHost.clear();
                        client.channelReplyToSocks = false;
                        client.fatal = true;
                    }
                }
            }
            if (client.channelOpenRequested)
                continue;
        }
        if (client.fd < 0)
            continue;
        if (client.localConnectPending) {
            pumpTunnelLocalConnect(client);
            if (client.localConnectPending || client.fatal)
                continue;
            if (client.fd < 0)
                continue;
        }

        if (client.socksStage == Socks5Stage::Greeting
            || client.socksStage == Socks5Stage::Auth
            || client.socksStage == Socks5Stage::Request) {
            if (!client.localReadClosed) {
                char buffer[4096];
                while (client.handshake.size() < kMaxSocksHandshake) {
                    const ssize_t received = ::recv(client.fd, buffer, sizeof(buffer), 0);
                    if (received > 0) {
                        client.handshake.append(buffer, static_cast<int>(received));
                        if (client.handshake.size() >= kMaxSocksHandshake)
                            break;
                        continue;
                    }
                    if (received == 0) {
                        client.localReadClosed = true;
                        break;
                    }
                    if (errno == EINTR)
                        continue;
                    if (errno == EAGAIN || errno == EWOULDBLOCK)
                        break;
                    client.localReadClosed = true;
                    break;
                }
            }
            processTunnelSocks(client);
            if (!client.channelOpenRequested && client.channel == nullptr
                && !client.socksFailed
                && (client.localReadClosed
                    || client.handshake.size() >= kMaxSocksHandshake)) {
                client.socksFailed = true;
                client.socksStage = Socks5Stage::Failed;
                client.localReadClosed = true;
            }
        }

        if (client.channel) {
            if (!client.remoteReadClosed
                && client.toClient.size() < static_cast<int>(kMaxTunnelBuffer)) {
                char buffer[32768];
                while (client.toClient.size() < static_cast<int>(kMaxTunnelBuffer)) {
                    const ssize_t received = libssh2_channel_read(
                        client.channel, buffer, sizeof(buffer));
                    if (received > 0) {
                        client.toClient.append(buffer, static_cast<int>(received));
                        if (client.toClient.size() >= static_cast<int>(kMaxTunnelBuffer))
                            break;
                        continue;
                    }
                    if (received == 0) {
                        if (libssh2_channel_eof(client.channel))
                            client.remoteReadClosed = true;
                        else
                            noteTunnelBlockDirections();
                        break;
                    }
                    if (received == LIBSSH2_ERROR_EAGAIN) {
                        noteTunnelBlockDirections();
                        break;
                    }
                    if (libssh2_channel_eof(client.channel))
                        client.remoteReadClosed = true;
                    else
                        client.fatal = true;
                    break;
                }
            }

            while (!client.toClient.isEmpty()) {
                const ssize_t sent = ::send(client.fd, client.toClient.constData(),
                                            static_cast<size_t>(client.toClient.size()),
                                            kSendFlags);
                if (sent > 0) {
                    client.toClient.consume(static_cast<int>(sent));
                    continue;
                }
                if (sent < 0 && errno == EINTR)
                    continue;
                if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                    break;
                client.fatal = true;
                break;
            }

            if (!client.localReadClosed
                && client.toRemote.size() < static_cast<int>(kMaxTunnelBuffer)) {
                char buffer[32768];
                while (client.toRemote.size() < static_cast<int>(kMaxTunnelBuffer)) {
                    const ssize_t received = ::recv(client.fd, buffer, sizeof(buffer), 0);
                    if (received > 0) {
                        client.toRemote.append(buffer, static_cast<int>(received));
                        if (client.toRemote.size() >= static_cast<int>(kMaxTunnelBuffer))
                            break;
                        continue;
                    }
                    if (received == 0) {
                        client.localReadClosed = true;
                        break;
                    }
                    if (errno == EINTR)
                        continue;
                    if (errno == EAGAIN || errno == EWOULDBLOCK)
                        break;
                    client.localReadClosed = true;
                    break;
                }
            }

            if (client.fatal)
                continue;

            while (!client.toRemote.isEmpty()) {
                const ssize_t sent = libssh2_channel_write(
                    client.channel, client.toRemote.constData(),
                    static_cast<size_t>(client.toRemote.size()));
                if (sent > 0) {
                    client.toRemote.consume(static_cast<int>(sent));
                    continue;
                }
                if (sent == LIBSSH2_ERROR_EAGAIN) {
                    noteTunnelBlockDirections();
                    break;
                }
                client.fatal = true;
                break;
            }

            if (client.localReadClosed && client.toRemote.isEmpty()
                && !client.remoteWriteClosed) {
                const int rc = libssh2_channel_send_eof(client.channel);
                if (rc == LIBSSH2_ERROR_EAGAIN)
                    noteTunnelBlockDirections();
                else
                    client.remoteWriteClosed = true;
            }
        } else {
            while (!client.toClient.isEmpty()) {
                const ssize_t sent = ::send(client.fd, client.toClient.constData(),
                                            static_cast<size_t>(client.toClient.size()),
                                            kSendFlags);
                if (sent > 0) {
                    client.toClient.consume(static_cast<int>(sent));
                    continue;
                }
                if (sent < 0 && errno == EINTR)
                    continue;
                if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                    break;
                client.fatal = true;
                break;
            }
        }
    }
    dispatchTunnelChannelOpens();
    if (!tunnelFatalError_.isEmpty())
        return;
    dropFinishedTunnelClients();
}

void BuiltinSshWorker::cleanupTunnel()
{
    if (finalSession_)
        libssh2_session_set_blocking(finalSession_, 1);
    for (TunnelClient &client : tunnelClients_) {
        if (client.channel) {
            if (finalSession_)
                libssh2_channel_free(client.channel);
            client.channel = nullptr;
        }
        if (client.fd >= 0) {
            session_->closeSocket(client.fd);
            client.fd = -1;
        }
    }
    tunnelClients_.clear();
    if (tunnelForwardListener_) {
        if (finalSession_)
            libssh2_channel_forward_cancel(tunnelForwardListener_);
        tunnelForwardListener_ = nullptr;
    }
    if (tunnelListenFd_ >= 0) {
        session_->closeSocket(tunnelListenFd_);
        tunnelListenFd_ = -1;
    }
    tunnelTargetAddresses_.clear();
    tunnelBlockDirections_ = 0;
    tunnelFatalError_.clear();
    cleanseString(&socksPassword_);
    cleanseString(&socksUsername_);
    socksAuthEnabled_ = false;
}


} // namespace zerminal
