// 游戏服务端入口。
//
// 用法：
//   game-server [--listen tcp://127.0.0.1:8080] [--config <目录>] [--db <路径>]
//
// 默认值面向本地开发；生产部署用命令行参数或环境变量覆盖。

#include <cstdio>
#include <cstdlib>
#include <csignal>
#include <string>

#include "game/apps/game_server.hpp"

namespace {

game::apps::GameServer* g_server = nullptr;

void handleSignal(int) {
    // 信号处理里不做复杂操作：只置标志，由主循环退出并完成优雅停机。
    if (g_server != nullptr) {
        g_server->stop();
    }
}

std::string argumentValue(int argc, char** argv, const std::string& name,
                          const std::string& fallback) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (name == argv[i]) {
            return argv[i + 1];
        }
    }
    return fallback;
}

} // namespace

int main(int argc, char** argv) {
    game::apps::ServerConfig config;
    config.listen_endpoint = argumentValue(argc, argv, "--listen", config.listen_endpoint);
    config.config_directory = argumentValue(argc, argv, "--config", config.config_directory);
    config.database_path = argumentValue(argc, argv, "--db", config.database_path);
    // 运维端点（健康检查与指标）：可选。
    config.ops_endpoint = argumentValue(argc, argv, "--ops", config.ops_endpoint);

    game::apps::GameServer server(config);
    auto started = server.start();
    if (!started.ok()) {
        std::fprintf(stderr, "服务端启动失败: %s\n", started.error().message.c_str());
        return 1;
    }

    g_server = &server;
    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);

    std::printf("游戏服务端已启动\n");
    std::printf("  监听端点: %s\n", server.endpoint().c_str());
    std::printf("  配置目录: %s\n", config.config_directory.c_str());
    std::printf("  存档路径: %s\n", config.database_path.c_str());
    if (!config.ops_endpoint.empty()) {
        std::printf("  运维端点: %s (/healthz /readyz /metrics)\n",
                    config.ops_endpoint.c_str());
    }
    std::fflush(stdout);

    server.run();

    g_server = nullptr;
    std::printf("游戏服务端已停止\n");
    return 0;
}
