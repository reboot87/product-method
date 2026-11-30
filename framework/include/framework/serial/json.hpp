#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "framework/core/result.hpp"

namespace fw {

// 零依赖 JSON 值类型。用 std::variant 表达六种 JSON 类型，
// 解析与序列化都自实现，离线可编译、协议完全自控。
class Json {
public:
    using Array = std::vector<Json>;
    using Object = std::map<std::string, Json>;

    enum class Type { Null, Bool, Number, String, Array, Object };

    Json() : data_(nullptr) {}
    Json(std::nullptr_t) {}
    Json(bool v) : data_(v) {}
    Json(int v) : data_(static_cast<double>(v)) {}
    Json(std::uint64_t v) : data_(static_cast<double>(v)) {}
    Json(double v) : data_(v) {}
    Json(std::string v) : data_(std::move(v)) {}
    Json(const char* v) : data_(std::string(v)) {}
    Json(Array v) : data_(std::move(v)) {}
    Json(Object v) : data_(std::move(v)) {}

    Type type() const noexcept {
        return static_cast<Type>(data_.index());
    }

    bool is_null() const noexcept { return type() == Type::Null; }
    bool is_bool() const noexcept { return type() == Type::Bool; }
    bool is_number() const noexcept { return type() == Type::Number; }
    bool is_string() const noexcept { return type() == Type::String; }
    bool is_array() const noexcept { return type() == Type::Array; }
    bool is_object() const noexcept { return type() == Type::Object; }

    bool as_bool(bool fallback = false) const {
        return type() == Type::Bool ? std::get<bool>(data_) : fallback;
    }
    double as_double(double fallback = 0.0) const {
        return type() == Type::Number ? std::get<double>(data_) : fallback;
    }
    int as_int(int fallback = 0) const {
        return type() == Type::Number ? static_cast<int>(std::get<double>(data_)) : fallback;
    }
    std::uint64_t as_uint(std::uint64_t fallback = 0) const {
        return type() == Type::Number ? static_cast<std::uint64_t>(std::get<double>(data_)) : fallback;
    }
    std::string as_string(std::string fallback = {}) const {
        return type() == Type::String ? std::get<std::string>(data_) : std::move(fallback);
    }
    const Array& as_array() const {
        static const Array empty{};
        return type() == Type::Array ? std::get<Array>(data_) : empty;
    }
    const Object& as_object() const {
        static const Object empty{};
        return type() == Type::Object ? std::get<Object>(data_) : empty;
    }

    // object 读写
    Json& operator[](std::string_view key);
    const Json& at(std::string_view key) const;
    bool has(std::string_view key) const;

    // array 追加
    void push_back(Json value);

    // 解析与序列化
    static Result<Json> parse(std::string_view text);
    std::string dump() const;
    std::string dump_pretty(std::size_t indent = 0) const;

private:
    std::variant<std::nullptr_t, bool, double, std::string, Array, Object> data_;
};

} // namespace fw
