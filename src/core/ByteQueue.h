#pragma once

#include <QByteArray>
#include <QtGlobal>

namespace zerminal {

/// FIFO byte queue backed by a power-of-two ring buffer.  Consumption advances
/// the head in O(1) and appends copy into the ring; no front compaction or
/// `QByteArray::remove(0, n)` is performed.  Callers that need a contiguous
/// span read `contiguousData()` / `contiguousSize()` and consume after a
/// partial write.
class ByteQueue {
public:
    static constexpr int kRetainedCapacity = 64 * 1024;

    explicit ByteQueue(int initialCapacity = 4096);

    void clear();
    /// Releases oversized storage once the queue is empty while keeping small
    /// hot-path buffers allocated for the next input burst.
    void shrinkIfEmpty();
    /// Wipes storage before releasing it; use for queues that may hold secrets.
    void clearAndCleanse();

    bool isEmpty() const { return size_ == 0; }
    int size() const { return size_; }
    int capacity() const { return capacity_; }

    void append(const QByteArray &bytes);
    void append(const char *data, int length);
    /// Removes up to `bytes` from the front and returns the number consumed.
    int consume(int bytes);

    /// First contiguous readable span; empty queue returns nullptr/0.
    const char *contiguousData() const;
    int contiguousSize() const;

    /// Copies up to `maxBytes` from the front without consuming.
    QByteArray prefix(int maxBytes) const;
    QByteArray copyRange(int offset, int length) const;

private:
    void appendRaw(const char *data, int length);
    void ensureCapacity(int required);

    QByteArray buffer_;
    int capacity_ = 0;
    int head_ = 0;
    int size_ = 0;
};

} // namespace zerminal
