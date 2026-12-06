#include "game/server/ops_endpoints.hpp"

#include "game/server/constants.hpp"

namespace game::server {

namespace {

// 端点路径。
constexpr const char* kHealthPath = "/healthz";
constexpr const char* kReadyPath = "/readyz";
constexpr const char* kMetricsPath = "/metrics";

} // namespace

std::string OpsEndpoints::healthBody() {
    // 存活只说明进程没死。用最简内容：探针要的是快与稳定。
    return "ok\n";
}

std::string OpsEndpoints::readyBody(bool ready) {
    return ready ? "ready\n" : "not ready\n";
}

fw::Response OpsEndpoints::handle(const fw::Request& request) const {
    if (request.method != "GET" && request.method != "HEAD") {
        return fw::Response::json(game::server::kHttpMethodNotAllowed,
                                   "{\"error\":\"method not allowed\"}");
    }

    if (request.path == kHealthPath) {
        // 存活探针不检查任何依赖：依赖挂了重启进程也没用。
        return fw::Response::text(game::server::kHttpOk, healthBody());
    }

    if (request.path == kReadyPath) {
        // 就绪探针：不能接流量时返回 503，编排系统据此摘流量。
        const bool ready = ready_;
        return fw::Response::text(ready ? game::server::kHttpOk
                                    : game::server::kHttpServiceUnavailable,
                                readyBody(ready));
    }

    if (request.path == kMetricsPath) {
        const std::string body =
            metrics_ != nullptr ? metrics_->render_metrics() : std::string();
        fw::Response response = fw::Response::text(game::server::kHttpOk, body);
        response.headers["Content-Type"] = "text/plain; version=0.0.4; charset=utf-8";
        return response;
    }

    return fw::Response::json(game::server::kHttpNotFound,
                               "{\"error\":\"not found\"}");
}

} // namespace game::server
