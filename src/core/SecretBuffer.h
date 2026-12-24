#pragma once

#include <QByteArray>

namespace zerminal {

/// Move-only owning byte buffer for secrets.  Copying is disabled and the
/// destructor/clear() wipes the exclusive storage with OPENSSL_cleanse.
class SecretBuffer {
public:
    SecretBuffer() = default;
    explicit SecretBuffer(const QByteArray &bytes);
    ~SecretBuffer();

    SecretBuffer(const SecretBuffer &) = delete;
    SecretBuffer &operator=(const SecretBuffer &) = delete;

    SecretBuffer(SecretBuffer &&other) noexcept;
    SecretBuffer &operator=(SecretBuffer &&other) noexcept;

    /// Copies the bytes into an independent allocation before storing them.
    void assign(const QByteArray &bytes);
    void assign(const char *data, int size);
    void clear();

    bool isEmpty() const { return data_.isEmpty(); }
    int size() const { return data_.size(); }
    const char *constData() const { return data_.constData(); }
    char *data() { return data_.data(); }
    /// Securely shrinks or grows the buffer, wiping discarded bytes.
    void resize(int size);

private:
    QByteArray data_;
};

} // namespace zerminal
