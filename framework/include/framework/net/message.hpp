#pragma once

#include <map>
#include <string>
#include <string_view>

#include "framework/core/result.hpp"

namespace fw {

// 请求追踪 ID 的标准头：框架为每次客户端调用自动注入（见 FRAMEWORK.md 4.6）。
// 用途：超时/取消后服务端结果未知，凭此 ID 到服务端日志/对账查询真实结果。
// 注意：业务幂等键应放在业务字段里，不要复用这个头。
inline constexpr const char* kRequestIdHeader = "X-Request-Id";

// 传输无关的请求消息。
// 任何通信方式（HTTP/TCP/命名管道/共享内存/进程内调用）最终都归结为这四样东西：
//   method  - 动作（GET/POST/... 或自定义动词）
//   path    - 资源定位（REST 风格路径，非 HTTP 传输同样适用）
//   headers - 元数据（鉴权 token、追踪 id、内容类型等）
//   body    - 载荷（UTF-8 文本，通常是 JSON）
struct Request {
    std::string method;
    std::string path;
    std::map<std::string, std::string> headers;
    std::string body;

    std::string_view header(std::string_view name) const;
    void set_header(std::string_view name, std::string value);
};

// 传输无关的响应消息。
// status 在 HTTP 下是 HTTP 状态码，在其他传输下只是语义等价的整数，
// 业务层始终以 body 里的 ApiEnvelope.code 为最终判据。
struct Response {
    int status{200};
    std::string body;
    std::map<std::string, std::string> headers;

    static Response json(int status, std::string body);
    static Response text(int status, std::string body);
};

} // namespace fw
