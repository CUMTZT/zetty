#include "core/SecretBuffer.h"

#include "core/SecureMemory.h"

#include <openssl/crypto.h>

#include <cstring>
#include <utility>

namespace zerminal {

SecretBuffer::SecretBuffer(const QByteArray &bytes)
{
    assign(bytes);
}

SecretBuffer::~SecretBuffer()
{
    clear();
}

SecretBuffer::SecretBuffer(SecretBuffer &&other) noexcept
    : data_(std::move(other.data_))
{
    other.data_.clear();
}

SecretBuffer &SecretBuffer::operator=(SecretBuffer &&other) noexcept
{
    if (this != &other) {
        clear();
        data_ = std::move(other.data_);
        other.data_.clear();
    }
    return *this;
}

void SecretBuffer::assign(const QByteArray &bytes)
{
    if (&bytes == &data_)
        return;
    assign(bytes.constData(), bytes.size());
}

void SecretBuffer::assign(const char *data, int size)
{
    if (!data || size <= 0) {
        clear();
        return;
    }
    // Copy before clearing so self-assignment from internal pointers/slices is
    // safe.  The new allocation is independent from any caller-owned buffer.
    QByteArray copy(data, size);
    clear();
    data_ = std::move(copy);
}

void SecretBuffer::resize(int size)
{
    if (size <= 0) {
        clear();
        return;
    }
    const int oldSize = data_.size();
    if (size == oldSize)
        return;
    if (size < oldSize) {
        char *bytes = data_.data();
        if (bytes)
            OPENSSL_cleanse(bytes + size, static_cast<size_t>(oldSize - size));
        data_.resize(size);
        return;
    }
    QByteArray expanded(size, '\0');
    if (oldSize > 0)
        std::memcpy(expanded.data(), data_.constData(), static_cast<size_t>(oldSize));
    clear();
    data_ = std::move(expanded);
}

void SecretBuffer::clear()
{
    cleanseByteArray(&data_);
}

} // namespace zerminal
