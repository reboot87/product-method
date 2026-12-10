#include <string>
#include <string_view>
#include <vector>

#include "app/application/use_case.hpp"
#include "app/infrastructure/auth.hpp"
#include "app/infrastructure/memory_repository.hpp"
#include "app/infrastructure/router.hpp"
#include "app/interfaces/http_controller.hpp"
#include "app/shared/config.hpp"
#include "app/shared/log.hpp"
#include "framework/core/signals.hpp"
#include "framework/net/transport.hpp"

namespace {

std::vector<std::string> split_list(std::string_view text) {
    std::vector<std::string> items;
    std::size_t start = 0;
    while (start < text.size()) {
        const auto comma = text.find(',', start);
        const auto end = comma == std::string_view::npos ? text.size() : comma;
        const auto part = text.substr(start, end - start);
        const auto first = part.find_first_not_of(" \t");
        if (first != std::string_view::npos) {
            const auto last = part.find_last_not_of(" \t");
            items.emplace_back(part.substr(first, last - first + 1));
        }
        if (comma == std::string_view::npos) break;
        start = comma + 1;
    }
    return items;
}

} // namespace

// 组合根：读取配置 -> 装配业务 -> 按配置挂载任意传输 -> 阻塞等待。
// 传输方式完全由配置决定，业务代码（controller / 用例 / 领域）不感知。
int main() {
    using namespace app;

    // 原生 TCP 后端向已断开的客户端写响应会触发 SIGPIPE，默认动作是杀进程。
    fw::ignore_sigpipe();

    shared::Config config;
    config.load_file("config/app.conf");
    config.load_environment();

    const auto token = config.get("auth.token", "dev-token");

    infrastructure::InMemoryTaskRepository repo;
    application::TaskUseCases use_cases(repo);
    infrastructure::BearerAuth auth(token);
    interfaces::HttpController controller(use_cases, auth);

    infrastructure::Router router;
    controller.register_routes(router);

    fw::Server server([&router](const fw::Request& request) {
        shared::log_info("server", request.method + " " + request.path);
        return router.dispatch(request);
    });

    auto endpoint_list = config.get("server.endpoints", "");
    if (endpoint_list.empty()) {
        // 兼容旧配置：server.host + server.port 默认走 HTTP
        endpoint_list = "http://" + config.get("server.host", "127.0.0.1") + ":" +
                        std::to_string(config.get_int("server.port", 8080));
    }

    for (const auto& endpoint : split_list(endpoint_list)) {
        std::string error;
        if (!server.listen(endpoint, &error)) {
            shared::log_error("server", "监听 " + endpoint + " 失败: " + error);
            return 1;
        }
    }

    shared::log_info("server", "服务就绪，已挂载 " +
                                   std::to_string(server.transport_count()) + " 种传输");
    server.wait();
    return 0;
}
