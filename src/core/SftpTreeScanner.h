#pragma once

#include <deque>
#include <utility>

namespace zerminal {

/// Shared FIFO work queue for SFTP tree traversals.  Pop advances/dequeues in
/// O(1) instead of shifting a growing QVector/QStringList on every directory.
template <typename T>
class SftpBfsQueue {
public:
    void clear() { items_.clear(); }

    template <typename Container>
    void assign(const Container &values)
    {
        items_.clear();
        for (const T &value : values)
            items_.push_back(value);
    }

    bool isEmpty() const { return items_.empty(); }
    int size() const { return static_cast<int>(items_.size()); }

    void append(const T &value) { items_.push_back(value); }
    void append(T &&value) { items_.push_back(std::move(value)); }

    T takeNext()
    {
        if (items_.empty())
            return T();
        T value = std::move(items_.front());
        items_.pop_front();
        return value;
    }

private:
    std::deque<T> items_;
};

} // namespace zerminal
