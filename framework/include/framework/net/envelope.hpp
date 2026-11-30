#pragma once

#include <string>
#include <utility>

#include "framework/core/result.hpp"
#include "framework/serial/json.hpp"

namespace fw {

// 统一 API 信封：所有 HTTP 响应都包成 {code, message, data}。
// code = 0 表示成功，非 0 对应 ErrorCode；客户端统一按此解包。
struct ApiEnvelope {
    int code{0};
    std::string message;
    Json data;

    static ApiEnvelope success(Json data = Json(nullptr)) {
        return ApiEnvelope{0, "ok", std::move(data)};
    }

    static ApiEnvelope failure(ErrorCode code, std::string message) {
        return ApiEnvelope{static_cast<int>(code), std::move(message), Json(nullptr)};
    }

    Json to_json() const {
        Json obj;
        obj["code"] = code;
        obj["message"] = message;
        obj["data"] = data;
        return obj;
    }

    static Result<ApiEnvelope> parse(const Json& json) {
        if (!json.is_object() || !json.has("code")) {
            return make_error(ErrorCode::ProtocolError, "响应缺少 code 字段");
        }
        ApiEnvelope envelope;
        envelope.code = json.at("code").as_int(-1);
        envelope.message = json.at("message").as_string();
        envelope.data = json.at("data");
        return envelope;
    }

    bool ok() const noexcept { return code == 0; }
};

} // namespace fw
