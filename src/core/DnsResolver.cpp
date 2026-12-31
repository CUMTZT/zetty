#include "core/DnsResolver.h"

#include <QByteArray>
#include <QElapsedTimer>


#include <chrono>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <QCoreApplication>

namespace zetty {

namespace {

constexpr int kMaxConcurrentDnsLookups = 16;
std::atomic<int> g_activeDnsLookups{0};

struct LookupSlot {
    bool armed = false;
    ~LookupSlot()
    {
        if (armed)
            g_activeDnsLookups.fetch_sub(1, std::memory_order_relaxed);
    }
};

bool appendResolved(struct addrinfo *raw, std::vector<ResolvedAddress> *addresses)
{
    bool added = false;
    if (!addresses)
        return false;
    for (struct addrinfo *ai = raw; ai; ai = ai->ai_next) {
        if (!ai->ai_addr || ai->ai_addrlen > sizeof(sockaddr_storage))
            continue;
        ResolvedAddress entry;
        entry.family = ai->ai_family;
        entry.socktype = ai->ai_socktype;
        entry.protocol = ai->ai_protocol;
        entry.length = static_cast<SocketLength>(ai->ai_addrlen);
        std::memcpy(&entry.address, ai->ai_addr, ai->ai_addrlen);
        addresses->push_back(entry);
        added = true;
    }
    return added;
}

struct LookupState {
    std::mutex mutex;
    std::condition_variable condition;
    bool done = false;
    int gaiError = 0;
    std::vector<ResolvedAddress> addresses;
};

} // namespace

bool resolveHostAddresses(const QString &host, int port, int timeoutMs,
                          const std::atomic<bool> &cancel,
                          std::vector<ResolvedAddress> *addresses,
                          QString *error)
{
    if (error)
        error->clear();
    if (addresses)
        addresses->clear();
    if (!addresses) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法解析主机 %1：内部错误").arg(host);
        return false;
    }
    if (cancel.load()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "解析主机 %1 已取消").arg(host);
        return false;
    }

    const QByteArray hostBytes = host.toUtf8();
    if (!ensureSocketRuntime()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "网络初始化失败");
        return false;
    }
    const QByteArray portBytes = QByteArray::number(port);
    struct addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    // Numeric literals avoid helper-thread overhead entirely.
    struct addrinfo *numericResults = nullptr;
    hints.ai_flags = AI_NUMERICHOST;
    if (::getaddrinfo(hostBytes.constData(), portBytes.constData(), &hints,
                      &numericResults) == 0) {
        struct NumericGuard {
            struct addrinfo *info;
            ~NumericGuard() { ::freeaddrinfo(info); }
        } guard{numericResults};
        appendResolved(numericResults, addresses);
        if (!addresses->empty())
            return true;
        if (error)
            *error = QCoreApplication::translate("zetty", "无法解析主机 %1：没有可用地址").arg(host);
        return false;
    }

    hints.ai_flags = 0;
    std::shared_ptr<LookupState> state;
    std::shared_ptr<LookupSlot> slot;
    try {
        state = std::make_shared<LookupState>();
        slot = std::make_shared<LookupSlot>();
    } catch (...) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法解析主机 %1：内部错误").arg(host);
        return false;
    }
    if (g_activeDnsLookups.fetch_add(1, std::memory_order_relaxed)
        >= kMaxConcurrentDnsLookups) {
        g_activeDnsLookups.fetch_sub(1, std::memory_order_relaxed);
        if (error) {
            *error = QCoreApplication::translate("zetty", "无法解析主机 %1：DNS 解析并发已达上限（%2）")
                         .arg(host)
                         .arg(kMaxConcurrentDnsLookups);
        }
        return false;
    }
    slot->armed = true;

    const std::string hostName = hostBytes.toStdString();
    const std::string portName = portBytes.toStdString();
    try {
        std::thread worker([state, slot, hostName, portName, hints]() mutable {
            (void)slot;
            int gai = 0;
            std::vector<ResolvedAddress> resolved;
            try {
                struct addrinfo *raw = nullptr;
                gai = ::getaddrinfo(hostName.c_str(), portName.c_str(), &hints, &raw);
                if (gai == 0) {
                    struct AddrInfoGuard {
                        struct addrinfo *info;
                        ~AddrInfoGuard() { ::freeaddrinfo(info); }
                    } guard{raw};
                    appendResolved(raw, &resolved);
                }
            } catch (...) {
                gai = EAI_MEMORY;
            }
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                state->gaiError = gai;
                state->addresses = std::move(resolved);
                state->done = true;
            }
            state->condition.notify_all();
        });
        worker.detach();
    } catch (const std::system_error &) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法解析主机 %1：无法启动解析线程").arg(host);
        return false;
    } catch (...) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法解析主机 %1：内部错误").arg(host);
        return false;
    }

    const qint64 timeout = timeoutMs > 0 ? timeoutMs : 15000;
    QElapsedTimer elapsed;
    elapsed.start();
    std::unique_lock<std::mutex> lock(state->mutex);
    while (!state->done) {
        if (cancel.load()) {
            if (error)
                *error = QCoreApplication::translate("zetty", "解析主机 %1 已取消").arg(host);
            return false;
        }
        const qint64 remaining = timeout - elapsed.elapsed();
        if (remaining <= 0) {
            if (error) {
                const qint64 timeoutSeconds = qMax<qint64>(1, (timeout + 999) / 1000);
                *error = QCoreApplication::translate("zetty", "无法解析主机 %1：解析超时（%2 秒）")
                             .arg(host)
                             .arg(timeoutSeconds);
            }
            return false;
        }
        state->condition.wait_for(
            lock, std::chrono::milliseconds(qMin<qint64>(remaining, 100)));
    }
    if (cancel.load()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "解析主机 %1 已取消").arg(host);
        return false;
    }
    if (state->gaiError != 0) {
        if (error) {
            *error = QCoreApplication::translate("zetty", "无法解析主机 %1：%2")
                         .arg(host, addressErrorText(state->gaiError));
        }
        return false;
    }
    if (state->addresses.empty()) {
        if (error)
            *error = QCoreApplication::translate("zetty", "无法解析主机 %1：没有可用地址").arg(host);
        return false;
    }
    *addresses = std::move(state->addresses);
    return true;
}

} // namespace zetty
