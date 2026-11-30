#pragma once

#include "app/application/use_case.hpp"
#include "app/infrastructure/auth.hpp"
#include "app/infrastructure/http_server.hpp"
#include "app/infrastructure/router.hpp"

namespace app::interfaces {

// HTTP 控制器：把路由请求映射到用例，把 Result 映射成 HTTP 状态码。
// 这里是"技术细节"和"业务用例"之间的唯一转换点。
class HttpController {
public:
    HttpController(app::application::TaskUseCases& use_cases,
                   const app::infrastructure::BearerAuth& auth)
        : use_cases_(use_cases), auth_(auth) {}

    void register_routes(app::infrastructure::Router& router);

private:
    app::infrastructure::HttpResponse list(const app::infrastructure::RouteContext& ctx);
    app::infrastructure::HttpResponse create(const app::infrastructure::RouteContext& ctx);
    app::infrastructure::HttpResponse complete(const app::infrastructure::RouteContext& ctx);

    static std::string extract_title(const std::string& body);

    app::application::TaskUseCases& use_cases_;
    const app::infrastructure::BearerAuth& auth_;
};

} // namespace app::interfaces
