#pragma once

#include <libssh2.h>
#include <libssh2_sftp.h>
#include <openssl/evp.h>

#ifdef Q_OS_UNIX
#include <netdb.h>
#endif

#include <memory>

namespace zerminal {

struct Libssh2SessionDeleter {
    void operator()(LIBSSH2_SESSION *session) const noexcept
    {
        if (session)
            libssh2_session_free(session);
    }
};

struct Libssh2ChannelDeleter {
    void operator()(LIBSSH2_CHANNEL *channel) const noexcept
    {
        if (channel)
            libssh2_channel_free(channel);
    }
};

struct Libssh2SftpDeleter {
    void operator()(LIBSSH2_SFTP *sftp) const noexcept
    {
        if (sftp)
            libssh2_sftp_shutdown(sftp);
    }
};

struct Libssh2SftpHandleDeleter {
    void operator()(LIBSSH2_SFTP_HANDLE *handle) const noexcept
    {
        if (handle)
            libssh2_sftp_close_handle(handle);
    }
};

struct Libssh2AgentDeleter {
    void operator()(LIBSSH2_AGENT *agent) const noexcept
    {
        if (agent)
            libssh2_agent_free(agent);
    }
};

struct Libssh2KnownHostsDeleter {
    void operator()(LIBSSH2_KNOWNHOSTS *hosts) const noexcept
    {
        if (hosts)
            libssh2_knownhost_free(hosts);
    }
};

struct Libssh2ListenerDeleter {
    void operator()(LIBSSH2_LISTENER *listener) const noexcept
    {
        if (listener)
            libssh2_channel_forward_cancel(listener);
    }
};

struct EvpCipherCtxDeleter {
    void operator()(EVP_CIPHER_CTX *ctx) const noexcept
    {
        if (ctx)
            EVP_CIPHER_CTX_free(ctx);
    }
};

#ifdef Q_OS_UNIX
struct AddrInfoDeleter {
    void operator()(struct addrinfo *info) const noexcept
    {
        if (info)
            ::freeaddrinfo(info);
    }
};
using AddrInfoPtr = std::unique_ptr<struct addrinfo, AddrInfoDeleter>;
#endif

using Libssh2SessionPtr = std::unique_ptr<LIBSSH2_SESSION, Libssh2SessionDeleter>;
using Libssh2ChannelPtr = std::unique_ptr<LIBSSH2_CHANNEL, Libssh2ChannelDeleter>;
using Libssh2SftpPtr = std::unique_ptr<LIBSSH2_SFTP, Libssh2SftpDeleter>;
using Libssh2SftpHandlePtr = std::unique_ptr<LIBSSH2_SFTP_HANDLE, Libssh2SftpHandleDeleter>;
using Libssh2AgentPtr = std::unique_ptr<LIBSSH2_AGENT, Libssh2AgentDeleter>;
using Libssh2KnownHostsPtr = std::unique_ptr<LIBSSH2_KNOWNHOSTS, Libssh2KnownHostsDeleter>;
using Libssh2ListenerPtr = std::unique_ptr<LIBSSH2_LISTENER, Libssh2ListenerDeleter>;
using EvpCipherCtxPtr = std::unique_ptr<EVP_CIPHER_CTX, EvpCipherCtxDeleter>;

} // namespace zerminal
