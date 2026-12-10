// 游戏服务端入口。
//
// 用法：
//   game-server [--listen tcp://127.0.0.1:8080] [--config <目录>] [--db <路径>]
//               [--ops tcp://0.0.0.0:9090] [--config-file <文件>]
//
// 配置优先级（高到低）：命令行 > APP_* 环境变量 > 配置文件 > 代码默认值。
// 这样 Docker 镜像内不含环境特定配置，运维通过环境变量注入即可。
// 环境变量映射（配置键点号转下划线并全大写）：
//   server.game_listen_endpoint   -> APP_SERVER_GAME_LISTEN_ENDPOINT
//   server.game_config_directory  -> APP_SERVER_GAME_CONFIG_DIRECTORY
//   server.game_database_path     -> APP_SERVER_GAME_DATABASE_PATH
//   server.game_ops_endpoint      -> APP_SERVER_GAME_OPS_ENDPOINT

#include <cstdio>
#include <cstdlib>
#include <csignal>
#include <string>

#include "framework/core/config.hpp"
#include "framework/core/signals.hpp"
#include "game/apps/game_server.hpp"

namespace {

// signal handler 里只做 async-signal-safe 的操作：置 sig_atomic_t 标志。
// 真正的停机（关连接、drain、落库）由主循环检测到标志后执行。
volatile sig_atomic_t g_stop_requested = 0;

void handleSignal(int) { g_stop_requested = 1; }

std::string argumentValue(int argc, char** argv, const std::string& name,
                          const std::string& fallback) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (name == argv[i]) {
            return argv[i + 1];
        }
    }
    return fallback;
}

// 命令行显式给出的参数优先；否则取环境变量/配置文件解析出的值。
std::string choose(const std::string& cli_value, const fw::Config& config,
                   const std::string& key, const std::string& fallback) {
    if (!cli_value.empty()) return cli_value;
    return config.get(key, fallback);
}

} // namespace

int main(int argc, char** argv) {
    // 客户端异常断开后 send() 会触发 SIGPIPE；默认动作是杀死服务端进程。
    // 忽略该信号，靠 send() 返回错误来走正常的断线清理路径。
    fw::ignore_sigpipe();
    // 外部化配置：默认读 config/app.conf，可通过 --config-file 覆盖。
    // 环境变量优先于文件内容（APP_ 前缀，framework::Config 提供）。
    const std::string config_file =
        argumentValue(argc, argv, "--config-file", "config/app.conf");
    fw::Config config;
    config.load_file(config_file);
    // 这些键不在 config/app.conf 中，且键名自身含下划线，必须显式注册，
    // 否则 APP_ 反推会把下划线误当成点号（server.game_listen_endpoint 变成
    // server.game.listen.endpoint），环境变量被静默忽略。
    config.load_environment({
        "server.game_listen_endpoint",
        "server.game_config_directory",
        "server.game_database_path",
        "server.game_ops_endpoint",
    });

    game::apps::ServerConfig server_config;
    server_config.listen_endpoint =
        choose(argumentValue(argc, argv, "--listen", ""), config,
               "server.game_listen_endpoint", server_config.listen_endpoint);
    server_config.config_directory =
        choose(argumentValue(argc, argv, "--config", ""), config,
               "server.game_config_directory", server_config.config_directory);
    server_config.database_path =
        choose(argumentValue(argc, argv, "--db", ""), config,
               "server.game_database_path", server_config.database_path);
    server_config.ops_endpoint =
        choose(argumentValue(argc, argv, "--ops", ""), config,
               "server.game_ops_endpoint", server_config.ops_endpoint);

    game::apps::GameServer server(server_config);
    auto started = server.start();
    if (!started.ok()) {
        std::fprintf(stderr, "服务端启动失败: %s\n", started.error().message.c_str());
        return 1;
    }

    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);

    std::printf("游戏服务端已启动\n");
    std::printf("  监听端点: %s\n", server.endpoint().c_str());
    std::printf("  配置目录: %s\n", server_config.config_directory.c_str());
    std::printf("  存档路径: %s\n", server_config.database_path.c_str());
    if (!server_config.ops_endpoint.empty()) {
        std::printf("  运维端点: %s (/healthz /readyz /metrics)\n",
                    server_config.ops_endpoint.c_str());
    }
    std::fflush(stdout);

    // signal handler 只置标志；stop() 在这里（普通控制流）执行，保证优雅停机。
    server.run([] { return g_stop_requested != 0; });

    std::printf("游戏服务端已停止\n");
    return 0;
}
