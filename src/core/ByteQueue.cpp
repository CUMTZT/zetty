#include "core/ByteQueue.h"

#include <openssl/crypto.h>

#include <cstring>
#include <utility>

namespace zerminal {

namespace {

constexpr int kMaxCapacity = 1 << 30;

int roundUpPowerOfTwo(int desired)
{
    const int bounded = qBound(1, desired, kMaxCapacity);
    int capacity = 1;
    while (capacity < bounded)
        capacity <<= 1;
    return capacity;
}

} // namespace

ByteQueue::ByteQueue(int initialCapacity)
{
    const int desired = qMax(1, initialCapacity);
    capacity_ = roundUpPowerOfTwo(desired);
    buffer_.resize(capacity_);
}

void ByteQueue::clear()
{
    buffer_.clear();
    capacity_ = 0;
    head_ = 0;
    size_ = 0;
}

void ByteQueue::shrinkIfEmpty()
{
    if (size_ == 0 && capacity_ > kRetainedCapacity)
        clear();
}

void ByteQueue::clearAndCleanse()
{
    if (capacity_ > 0 && !buffer_.isEmpty())
        OPENSSL_cleanse(buffer_.data(), static_cast<size_t>(buffer_.size()));
    clear();
}

void ByteQueue::ensureCapacity(int required)
{
    if (required <= capacity_)
        return;
    int newCapacity = capacity_ > 0 ? capacity_ : 4096;
    while (newCapacity < required)
        newCapacity <<= 1;
    QByteArray next(newCapacity, '\0');
    const int first = qMin(size_, capacity_ - head_);
    if (first > 0)
        std::memcpy(next.data(), buffer_.constData() + head_, static_cast<size_t>(first));
    if (size_ > first)
        std::memcpy(next.data() + first, buffer_.constData(),
                    static_cast<size_t>(size_ - first));
    if (capacity_ > 0 && !buffer_.isEmpty())
        OPENSSL_cleanse(buffer_.data(), static_cast<size_t>(buffer_.size()));
    buffer_ = std::move(next);
    capacity_ = newCapacity;
    head_ = 0;
}

void ByteQueue::append(const QByteArray &bytes)
{
    appendRaw(bytes.constData(), bytes.size());
}

void ByteQueue::append(const char *data, int length)
{
    appendRaw(data, length);
}

void ByteQueue::appendRaw(const char *data, int length)
{
    if (!data || length <= 0)
        return;
    if (length > kMaxCapacity - size_)
        return;
    if (capacity_ > 0) {
        const quintptr address = reinterpret_cast<quintptr>(data);
        const quintptr begin = reinterpret_cast<quintptr>(buffer_.constData());
        if (address >= begin && address < begin + static_cast<quintptr>(capacity_)) {
            const QByteArray copy(data, length);
            appendRaw(copy.constData(), copy.size());
            return;
        }
    }
    ensureCapacity(size_ + length);
    const int mask = capacity_ - 1;
    const int tail = (head_ + size_) & mask;
    const int first = qMin(length, capacity_ - tail);
    if (first > 0)
        std::memcpy(buffer_.data() + tail, data, static_cast<size_t>(first));
    const int second = length - first;
    if (second > 0)
        std::memcpy(buffer_.data(), data + first, static_cast<size_t>(second));
    size_ += length;
}

int ByteQueue::consume(int bytes)
{
    if (bytes <= 0 || size_ == 0)
        return 0;
    const int count = qMin(bytes, size_);
    head_ = (head_ + count) & (capacity_ - 1);
    size_ -= count;
    if (size_ == 0)
        head_ = 0;
    return count;
}

const char *ByteQueue::contiguousData() const
{
    return size_ > 0 ? buffer_.constData() + head_ : nullptr;
}

int ByteQueue::contiguousSize() const
{
    if (size_ <= 0)
        return 0;
    return qMin(size_, capacity_ - head_);
}

QByteArray ByteQueue::prefix(int maxBytes) const
{
    return copyRange(0, maxBytes);
}

QByteArray ByteQueue::copyRange(int offset, int length) const
{
    if (offset < 0 || length <= 0 || offset >= size_)
        return QByteArray();
    const int count = qMin(length, size_ - offset);
    const int start = (head_ + offset) & (capacity_ - 1);
    const int first = qMin(count, capacity_ - start);
    QByteArray result;
    result.resize(count);
    if (first > 0) {
        std::memcpy(result.data(), buffer_.constData() + start,
                    static_cast<size_t>(first));
    }
    if (count > first) {
        std::memcpy(result.data() + first, buffer_.constData(),
                    static_cast<size_t>(count - first));
    }
    return result;
}

} // namespace zerminal
