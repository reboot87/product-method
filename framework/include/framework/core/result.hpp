#pragma once

#include <ostream>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

namespace fw {

enum class ErrorCode {
    Ok = 0,
    InvalidArgument,
    NotFound,
    AlreadyExists,
    Unauthorized,
    Forbidden,
    Timeout,
    NetworkError,
    ProtocolError,
    Internal,
    Cancelled,  // 调用方主动取消（FRAMEWORK.md 4.5）；仅出现在客户端路径
};

struct Error {
    ErrorCode code{ErrorCode::Ok};
    std::string message;

    bool ok() const noexcept { return code == ErrorCode::Ok; }
};

inline Error make_error(ErrorCode code, std::string message) {
    return Error{code, std::move(message)};
}

// 错误码的流式输出：便于日志与测试断言直接打印错误码。
inline std::ostream& operator<<(std::ostream& out, ErrorCode code) {
    return out << static_cast<int>(code);
}

// 显式错误返回，不依赖异常控制流程。
// 与 std::expected 语义一致，但不要求 C++23。
template <class T>
class Result {
public:
    Result(T value) : storage_(std::in_place_index<0>, std::move(value)) {}
    Result(Error error) : storage_(std::in_place_index<1>, std::move(error)) {}

    bool ok() const noexcept { return storage_.index() == 0; }
    explicit operator bool() const noexcept { return ok(); }

    T& value() & { return std::get<0>(storage_); }
    const T& value() const& { return std::get<0>(storage_); }
    T&& value() && { return std::get<0>(std::move(storage_)); }

    Error& error() & { return std::get<1>(storage_); }
    const Error& error() const& { return std::get<1>(storage_); }

    T value_or(T fallback) const& { return ok() ? value() : std::move(fallback); }

private:
    std::variant<T, Error> storage_;
};

template <>
class Result<void> {
public:
    Result() = default;
    Result(Error error) : error_(std::move(error)) {}

    bool ok() const noexcept { return error_.ok(); }
    explicit operator bool() const noexcept { return ok(); }

    Error& error() & { return error_; }
    const Error& error() const& { return error_; }

private:
    Error error_;
};

} // namespace fw
