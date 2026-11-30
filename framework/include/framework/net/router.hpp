#pragma once

#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "framework/net/http.hpp"

namespace fw {

struct RouteContext {
    const HttpRequest& request;
    std::map<std::string, std::string> params;
};

using RouteHandler = std::function<HttpResponse(const RouteContext&)>;

// 路由器：method + path 模式（支持 {id} 参数）-> 处理函数。
class Router {
public:
    void add(std::string_view method, std::string_view pattern, RouteHandler handler);
    HttpResponse dispatch(const HttpRequest& request) const;

private:
    struct Route {
        std::string method;
        std::vector<std::string> segments;
        RouteHandler handler;
    };

    static std::vector<std::string> split(std::string_view path);
    static HttpResponse not_found();

    std::vector<Route> routes_;
};

} // namespace fw
