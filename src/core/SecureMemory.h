#pragma once

#include <QByteArray>
#include <QString>

#include <openssl/crypto.h>

#include <cstddef>

namespace zerminal {

/// Best-effort in-place cleanse for a QByteArray.  Only the exclusive buffer is
/// wiped: detaching a shared buffer would leave the original copy untouched
/// and create a second allocation, so shared data is simply released.
inline void cleanseByteArray(QByteArray *bytes)
{
    if (!bytes)
        return;
    if (!bytes->isEmpty() && bytes->isDetached())
        OPENSSL_cleanse(bytes->data(), static_cast<size_t>(bytes->size()));
    bytes->clear();
}

/// Best-effort in-place cleanse for a QString.  Qt implicitly shares strings
/// and QLineEdit keeps its own internal buffer, so callers should still clear
/// widgets/containers holding secrets as part of the same operation.
inline void cleanseString(QString *text)
{
    if (!text)
        return;
    if (!text->isEmpty() && text->isDetached())
        OPENSSL_cleanse(text->data(), static_cast<size_t>(text->size()) * sizeof(QChar));
    text->clear();
}

struct ByteArrayCleanser {
    QByteArray *target = nullptr;

    explicit ByteArrayCleanser(QByteArray *value = nullptr)
        : target(value)
    {
    }

    ~ByteArrayCleanser() { cleanseByteArray(target); }

    ByteArrayCleanser(const ByteArrayCleanser &) = delete;
    ByteArrayCleanser &operator=(const ByteArrayCleanser &) = delete;
};

struct StringCleanser {
    QString *target = nullptr;

    explicit StringCleanser(QString *value = nullptr)
        : target(value)
    {
    }

    ~StringCleanser() { cleanseString(target); }

    StringCleanser(const StringCleanser &) = delete;
    StringCleanser &operator=(const StringCleanser &) = delete;
};

} // namespace zerminal
