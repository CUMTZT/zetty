#pragma once

#include <utility>
#include <variant>

namespace zerminal {

/// Lightweight C++17 Result<T, E> compatible with both Qt 5 and Qt 6.
template <typename T, typename E>
class Result {
public:
    static Result ok(T value) { return Result(std::in_place_index<0>, std::move(value)); }
    static Result err(E error) { return Result(std::in_place_index<1>, std::move(error)); }

    bool isOk() const noexcept { return storage_.index() == 0; }
    bool isErr() const noexcept { return storage_.index() == 1; }
    explicit operator bool() const noexcept { return isOk(); }

    const T &value() const & { return std::get<0>(storage_); }
    T &value() & { return std::get<0>(storage_); }
    T &&value() && { return std::get<0>(std::move(storage_)); }

    const E &error() const & { return std::get<1>(storage_); }
    E &error() & { return std::get<1>(storage_); }
    E &&error() && { return std::get<1>(std::move(storage_)); }

private:
    template <size_t I, typename Arg>
    Result(std::in_place_index_t<I> index, Arg &&arg)
        : storage_(index, std::forward<Arg>(arg))
    {
    }

    std::variant<T, E> storage_;
};

template <typename E>
class Result<void, E> {
public:
    static Result ok() { return Result(true, E{}); }
    static Result err(E error) { return Result(false, std::move(error)); }

    bool isOk() const noexcept { return ok_; }
    bool isErr() const noexcept { return !ok_; }
    explicit operator bool() const noexcept { return ok_; }

    const E &error() const & { return error_; }
    E &error() & { return error_; }
    E &&error() && { return std::move(error_); }

private:
    Result(bool ok, E error)
        : ok_(ok)
        , error_(std::move(error))
    {
    }

    bool ok_ = false;
    E error_{};
};

} // namespace zerminal
