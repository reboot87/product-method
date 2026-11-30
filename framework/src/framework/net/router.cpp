#include "framework/net/router.hpp"

namespace fw {

std::vector<std::string> Router::split(std::string_view path) {
    std::vector<std::string> segments;
    std::size_t start = 1;
    while (start < path.size()) {
        const auto slash = path.find('/', start);
        const auto end = slash == std::string_view::npos ? path.size() : slash;
        if (end > start) segments.emplace_back(path.substr(start, end - start));
        start = end + 1;
    }
    return segments;
}

void Router::add(std::string_view method, std::string_view pattern, RouteHandler handler) {
    routes_.push_back(Route{std::string(method), split(pattern), std::move(handler)});
}

HttpResponse Router::dispatch(const HttpRequest& request) const {
    const auto path_segments = split(request.path);
    for (const auto& route : routes_) {
        if (route.method != request.method || route.segments.size() != path_segments.size()) {
            continue;
        }
        RouteContext context{request, {}};
        bool matched = true;
        for (std::size_t i = 0; i < route.segments.size(); ++i) {
            const auto& pattern = route.segments[i];
            if (pattern.size() > 2 && pattern.front() == '{' && pattern.back() == '}') {
                context.params[pattern.substr(1, pattern.size() - 2)] = path_segments[i];
            } else if (pattern != path_segments[i]) {
                matched = false;
                break;
            }
        }
        if (matched) return route.handler(context);
    }
    return not_found();
}

HttpResponse Router::not_found() {
    return HttpResponse::json(404, R"({"code":404,"message":"route not found","data":null})");
}

} // namespace fw
