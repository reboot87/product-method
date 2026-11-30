#include "framework/sdk/api_client.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <random>
#include <utility>

#include "framework/net/http.hpp"

namespace fw {
namespace {

// 每次调用生成唯一请求 ID：超时/取消后服务端结果未知（可能已入库），
// 凭此 ID 可到服务端日志/对账查询真实结果（FRAMEWORK.md 4.6）。
std::string next_request_id() {
    static std::atomic<std::uint64_t> counter{0};
    static const std::uint64_t seed = [] {
        try {
            return static_cast<std::uint64_t>(std::random_device{}());
        } catch (...) {
            return std::uint64_t{0};
        }
    }();
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();
    char buffer[48];
    std::snprintf(buffer, sizeof(buffer), "%llx-%llx-%llx",
                  static_cast<unsigned long long>(now_ms),
                  static_cast<unsigned long long>(seed),
                  static_cast<unsigned long long>(counter.fetch_add(1)));
    return buffer;
}

// 超时/取消的错误消息统一附带请求 ID（FRAMEWORK.md 4.6）：
//   * Timeout：传输层消息已区分"未送达（可安全重试）/已送达（结果未知）"；
//     SDK 补充请求 ID，供对账查询真实结果。
//   * Cancelled：按 4.5 阶段边界，取消只在请求发出前生效——结果确定，
//     服务端未执行（不存在"取消后结果未知"的形态）。
// 响应体 → 信封：同步/异步管线共用（异步在 reactor 完成线程执行）。
Result<ApiEnvelope> parse_envelope(std::string_view body) {
    auto json = Json::parse(body);
    if (!json.ok()) {
        return make_error(ErrorCode::ProtocolError,
                          "响应不是合法 JSON: " + json.error().message);
    }
    return ApiEnvelope::parse(json.value());
}

Error annotate_unknown_outcome(Error error, const Request& request) {
    if (error.code != ErrorCode::Timeout && error.code != ErrorCode::Cancelled) {
        return error;
    }
    const auto id = request.header("x-request-id");
    if (error.code == ErrorCode::Cancelled) {
        error.message += "（请求 ID: " + std::string(id) + "；请求未发出，服务端未执行）";
    } else {
        error.message += "（请求 ID: " + std::string(id) +
                         "；可凭此到服务端对账确认真实结果）";
    }
    return error;
}

} // namespace

ApiClient::ApiClient(std::unique_ptr<IClientTransport> transport, std::string token)
    : transport_(std::move(transport)),
      token_(std::move(token)),
      endpoint_(transport_ ? transport_->endpoint() : std::string{}) {}

ApiClient::ApiClient(std::string host, std::uint16_t port, std::string token)
    : ApiClient(std::make_unique<HttpClient>(std::move(host), port), std::move(token)) {}

Result<std::unique_ptr<ApiClient>> ApiClient::from_endpoint(std::string_view uri,
                                                            std::string token) {
    auto transport = make_client_transport(uri);
    if (!transport.ok()) return transport.error();
    return std::make_unique<ApiClient>(std::move(transport.value()), std::move(token));
}

Request ApiClient::build_request(std::string_view method, std::string_view path,
                                 const Json& body) const {
    Request request;
    request.method = std::string(method);
    request.path = std::string(path);
    request.body = body.is_null() ? "" : body.dump();
    request.set_header("Content-Type", "application/json; charset=utf-8");
    request.set_header("Authorization", "Bearer " + token_);
    request.set_header("Accept", "application/json");
    request.set_header(kRequestIdHeader, next_request_id());
    return request;
}

Result<ApiEnvelope> ApiClient::run(const std::shared_ptr<IClientTransport>& transport,
                                   const Request& request, const CallContext& ctx) {
    if (!transport) {
        return make_error(ErrorCode::Internal, "ApiClient 未配置传输层");
    }

    // ===== 取消窗口 1/2：排队阶段（FRAMEWORK.md 4.5 第 9 条）=====
    // 异步任务在线程池队列中等待时被取消，或发起前已取消：
    // 请求不出门，直接短路。
    if (ctx.cancel && ctx.cancel->is_cancelled()) {
        return annotate_unknown_outcome(
            make_error(ErrorCode::Cancelled, "调用已取消（请求未发出，服务端未执行）"),
            request);
    }

    // 传输层只负责把消息送到对端并执行超时/取消契约（4.5 节）；
    // 业务错误码统一由信封里的 code 表达（2.4 节）。
    // 取消窗口 2/2 是传输层内的连接+发送阶段；请求送达后取消无效，
    // 传输层只会返回响应、Timeout 或网络错误——此处不再做事后归一化。
    auto response = transport->send(request, ctx);
    if (!response.ok()) {
        return annotate_unknown_outcome(response.error(), request);
    }
    return parse_envelope(response.value().body);
}

Result<ApiEnvelope> ApiClient::call(std::string_view method, std::string_view path,
                                    const Json& body, const CallContext& ctx) {
    return run(transport_, build_request(method, path, body), ctx);
}

Pending<Result<ApiEnvelope>> ApiClient::call_async(std::string_view method,
                                                   std::string_view path,
                                                   const Json& body,
                                                   const CallContext& ctx) {
    auto pending = std::make_shared<Pending<Result<ApiEnvelope>>>();
    auto target = std::make_shared<Pending<Result<ApiEnvelope>>>(pending->fork());
    const auto request = build_request(method, path, body);
    auto transport = transport_;

    // 事件驱动：请求交给传输的共享 reactor，完成回调由 reactor 线程执行；
    // 本对象析构不影响在途请求（2.5 生命周期规则）。
    // 排队阶段取消短路仍在本线程完成（4.5 第 9 条）。
    if (ctx.cancel && ctx.cancel->is_cancelled()) {
        target->set_value(annotate_unknown_outcome(
            make_error(ErrorCode::Cancelled, "调用已取消（请求未发出，服务端未执行）"),
            request));
        return std::move(*pending);
    }
    transport->send_async(request, ctx, [target, request](Result<Response> response) mutable {
        Result<ApiEnvelope> result =
            response.ok() ? parse_envelope(response.value().body) : response.error();
        if (!result.ok()) {
            result = annotate_unknown_outcome(result.error(), request);
        }
        target->set_value(std::move(result));
    });
    return std::move(*pending);
}

void ApiClient::call_with(std::string_view method, std::string_view path,
                          const Json& body, const CallContext& ctx,
                          EnvelopeCallback on_done) {
    const auto request = build_request(method, path, body);
    auto transport = transport_;
    if (ctx.cancel && ctx.cancel->is_cancelled()) {
        on_done(annotate_unknown_outcome(
            make_error(ErrorCode::Cancelled, "调用已取消（请求未发出，服务端未执行）"),
            request));
        return;
    }
    // 回调在 reactor 完成线程执行（4.4 线程安全契约：不得阻塞、不得等待其他任务）。
    transport->send_async(request, ctx, [request, on_done](Result<Response> response) mutable {
        Result<ApiEnvelope> result =
            response.ok() ? parse_envelope(response.value().body) : response.error();
        if (!result.ok()) {
            result = annotate_unknown_outcome(result.error(), request);
        }
        on_done(std::move(result));
    });
}

void ApiClient::call_with(std::string_view method, std::string_view path,
                          const Json& body, EnvelopeCallback on_done) {
    call_with(method, path, body, CallContext{}, std::move(on_done));
}

Result<Json> ApiClient::get(std::string_view path, const CallContext& ctx) {
    auto envelope = call("GET", path, Json(nullptr), ctx);
    if (!envelope.ok()) return envelope.error();
    if (!envelope.value().ok()) {
        return make_error(static_cast<ErrorCode>(envelope.value().code),
                          envelope.value().message);
    }
    return envelope.value().data;
}

Result<Json> ApiClient::post(std::string_view path, const Json& body, const CallContext& ctx) {
    auto envelope = call("POST", path, body, ctx);
    if (!envelope.ok()) return envelope.error();
    if (!envelope.value().ok()) {
        return make_error(static_cast<ErrorCode>(envelope.value().code),
                          envelope.value().message);
    }
    return envelope.value().data;
}

Result<Json> ApiClient::del(std::string_view path, const CallContext& ctx) {
    auto envelope = call("DELETE", path, Json(nullptr), ctx);
    if (!envelope.ok()) return envelope.error();
    if (!envelope.value().ok()) {
        return make_error(static_cast<ErrorCode>(envelope.value().code),
                          envelope.value().message);
    }
    return envelope.value().data;
}

namespace {

// 同步/异步共用的信封→Result<Json> 映射
Result<Json> envelope_to_json(Result<ApiEnvelope> envelope) {
    if (!envelope.ok()) return envelope.error();
    if (!envelope.value().ok()) {
        return make_error(static_cast<ErrorCode>(envelope.value().code),
                          envelope.value().message);
    }
    return envelope.value().data;
}

} // namespace

Pending<Result<Json>> ApiClient::json_task(std::string_view method,
                                           std::string_view path,
                                           const Json& body,
                                           const CallContext& ctx) {
    // 单任务管线：请求→reactor 收发→解包→映射一次完成，不占任何池线程。
    // Pending 句柄交给 reactor 完成回调；调用方拿到共享状态的另一个句柄。
    auto pending = std::make_shared<Pending<Result<Json>>>();
    auto target = std::make_shared<Pending<Result<Json>>>(pending->fork());
    const auto request = build_request(method, path, body);
    auto transport = transport_;

    if (ctx.cancel && ctx.cancel->is_cancelled()) {
        target->set_value(annotate_unknown_outcome(
            make_error(ErrorCode::Cancelled, "调用已取消（请求未发出，服务端未执行）"),
            request));
        return std::move(*pending);
    }
    transport->send_async(request, ctx, [target, request](Result<Response> response) mutable {
        Result<ApiEnvelope> envelope =
            response.ok() ? parse_envelope(response.value().body) : response.error();
        Result<Json> result = envelope.ok()
                                  ? envelope_to_json(std::move(envelope))
                                  : Result<Json>(envelope.error());
        if (!result.ok()) {
            result = annotate_unknown_outcome(result.error(), request);
        }
        target->set_value(std::move(result));
    });
    return std::move(*pending);
}

Pending<Result<Json>> ApiClient::get_async(std::string_view path, const CallContext& ctx) {
    return json_task("GET", path, Json(nullptr), ctx);
}

Pending<Result<Json>> ApiClient::post_async(std::string_view path, const Json& body,
                                                const CallContext& ctx) {
    return json_task("POST", path, body, ctx);
}

Pending<Result<Json>> ApiClient::del_async(std::string_view path, const CallContext& ctx) {
    return json_task("DELETE", path, Json(nullptr), ctx);
}

} // namespace fw
