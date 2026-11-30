#include "app/interfaces/http_controller.hpp"

#include "framework/net/envelope.hpp"
#include "framework/serial/json.hpp"

namespace app::interfaces {

using app::infrastructure::HttpResponse;
using app::infrastructure::RouteContext;
using app::shared::ErrorCode;
using fw::ApiEnvelope;
using fw::Json;

namespace {
HttpResponse envelope(int http_status, const ApiEnvelope& envelope) {
    return HttpResponse::json(http_status, envelope.to_json().dump());
}

HttpResponse fail(int http_status, ErrorCode code, const std::string& message) {
    return envelope(http_status, ApiEnvelope::failure(code, message));
}

int http_status_for(ErrorCode code) {
    switch (code) {
        case ErrorCode::NotFound:       return 404;
        case ErrorCode::AlreadyExists:  return 409;
        case ErrorCode::InvalidArgument: return 400;
        case ErrorCode::Unauthorized:   return 401;
        case ErrorCode::Forbidden:      return 403;
        default:                        return 500;
    }
}

Json task_to_json(const app::application::TaskResponse& item) {
    Json obj;
    obj["id"] = static_cast<std::uint64_t>(item.id);
    obj["title"] = item.title;
    obj["status"] = item.status;
    return obj;
}
} // namespace

void HttpController::register_routes(app::infrastructure::Router& router) {
    router.add("GET", "/api/tasks", [this](const RouteContext& ctx) { return list(ctx); });
    router.add("POST", "/api/tasks", [this](const RouteContext& ctx) { return create(ctx); });
    router.add("POST", "/api/tasks/{id}/done", [this](const RouteContext& ctx) { return complete(ctx); });
    router.add("GET", "/health", [](const RouteContext&) {
        Json health;
        health["status"] = "ok";
        return envelope(200, ApiEnvelope::success(std::move(health)));
    });
}

HttpResponse HttpController::list(const RouteContext& ctx) {
    if (!auth_.check(ctx.request)) {
        return fail(401, ErrorCode::Unauthorized, "缺少有效的 Bearer token");
    }
    auto result = use_cases_.list_tasks();
    Json::Array items;
    for (const auto& item : result.value().items) {
        items.push_back(task_to_json(item));
    }
    Json data;
    data["items"] = std::move(items);
    return envelope(200, ApiEnvelope::success(std::move(data)));
}

HttpResponse HttpController::create(const RouteContext& ctx) {
    if (!auth_.check(ctx.request)) {
        return fail(401, ErrorCode::Unauthorized, "缺少有效的 Bearer token");
    }
    auto parsed = Json::parse(ctx.request.body);
    if (!parsed.ok() || !parsed.value().has("title")) {
        return fail(400, ErrorCode::InvalidArgument, "请求体必须是含 title 的 JSON");
    }

    auto result = use_cases_.create_task({parsed.value().at("title").as_string()});
    if (!result.ok()) {
        return fail(http_status_for(result.error().code), result.error().code,
                    result.error().message);
    }
    return envelope(201, ApiEnvelope::success(task_to_json(result.value())));
}

HttpResponse HttpController::complete(const RouteContext& ctx) {
    if (!auth_.check(ctx.request)) {
        return fail(401, ErrorCode::Unauthorized, "缺少有效的 Bearer token");
    }
    const auto it = ctx.params.find("id");
    if (it == ctx.params.end()) {
        return fail(400, ErrorCode::InvalidArgument, "缺少任务 id");
    }
    try {
        auto result = use_cases_.complete_task(std::stoull(it->second));
        if (!result.ok()) {
            return fail(http_status_for(result.error().code), result.error().code,
                        result.error().message);
        }
        Json data;
        data["id"] = static_cast<std::uint64_t>(result.value().id);
        data["status"] = result.value().status;
        return envelope(200, ApiEnvelope::success(std::move(data)));
    } catch (...) {
        return fail(400, ErrorCode::InvalidArgument, "id 必须是数字");
    }
}

std::string HttpController::extract_title(const std::string& body) {
    auto parsed = Json::parse(body);
    return parsed.ok() ? parsed.value().at("title").as_string() : std::string{};
}

} // namespace app::interfaces
