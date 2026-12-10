// SDL2 游戏客户端入口。
//
// 用法：
//   game-client [--endpoint tcp://127.0.0.1:7777] [--account hero] [--token dev]
//               [--font <path.ttf>] [--width 1024] [--height 640]
//               [--headless] [--no-audio] [--self-test] [--frames N]
//
// --headless + --self-test 供 CI 用真实客户端进程连接真实服务端做冒烟验证。

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

#include "framework/core/signals.hpp"
#include "game_client/apps/game_client_app.hpp"
#include "game_client/constants.hpp"

namespace {

std::string argument_value(int argc, char** argv, const std::string& name,
                           const std::string& fallback) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (name == argv[i]) return argv[i + 1];
    }
    return fallback;
}

bool has_flag(int argc, char** argv, const std::string& name) {
    for (int i = 1; i < argc; ++i) {
        if (name == argv[i]) return true;
    }
    return false;
}

int int_argument(int argc, char** argv, const std::string& name, int fallback) {
    const std::string value = argument_value(argc, argv, name, std::to_string(fallback));
    try {
        return std::stoi(value);
    } catch (...) {
        return fallback;
    }
}

std::string locate_font(const std::string& explicit_path) {
    if (!explicit_path.empty()) return explicit_path;
    namespace fs = std::filesystem;
    // 优先使用中文字体：事件日志、错误提示、聊天内容都可能是中文。
    // DejaVu 不含 CJK 字形，回退到它时中文会变成方块。
    const fs::path preferred = fs::path("assets") / "fonts" / "NotoSansSC-Subset.otf";
    const fs::path fallback = fs::path("assets") / "fonts" / "DejaVuSans.ttf";
    fs::path current = fs::current_path();
    for (int i = 0; i < 8; ++i) {
        for (const auto& relative : {preferred, fallback}) {
            const fs::path candidate = current / relative;
            if (fs::exists(candidate)) return candidate.string();
        }
        if (!current.has_parent_path() || current.parent_path() == current) break;
        current = current.parent_path();
    }
    return preferred.string();
}

void usage() {
    std::printf(
        "用法: game-client [--endpoint tcp://host:port] [--account NAME] [--token TOKEN]\n"
        "                  [--font PATH] [--width N] [--height N]\n"
        "                  [--headless] [--no-audio] [--self-test] [--frames N]\n");
}

} // namespace

int main(int argc, char** argv) {
    // 客户端也会 send 心跳/移动请求；服务端断开时默认 SIGPIPE 会杀掉客户端。
    fw::ignore_sigpipe();

    if (has_flag(argc, argv, "--help") || has_flag(argc, argv, "-h")) {
        usage();
        return 0;
    }

    game::client::GameClientAppConfig config;
    config.session.endpoint = argument_value(argc, argv, "--endpoint", config.session.endpoint);
    config.session.account = argument_value(argc, argv, "--account", config.session.account);
    config.session.token = argument_value(argc, argv, "--token", config.session.token);
    if (config.session.account.empty()) config.session.account = "sdl_client";
    if (config.session.token.empty()) config.session.token = "dev_token";

    config.headless = has_flag(argc, argv, "--headless");
    config.no_audio = has_flag(argc, argv, "--no-audio") || config.headless;
    config.self_test = has_flag(argc, argv, "--self-test");
    config.frame_limit = int_argument(argc, argv, "--frames", 0);
    if (config.self_test && config.frame_limit <= 0) {
        config.frame_limit = game::client::kSelfTestFrameLimit;
    }

    config.renderer.width = int_argument(argc, argv, "--width", config.renderer.width);
    config.renderer.height = int_argument(argc, argv, "--height", config.renderer.height);
    config.renderer.font_path =
        locate_font(argument_value(argc, argv, "--font", std::string()));

    game::client::GameClientApp app(config);
    auto started = app.initialize();
    if (!started.ok()) {
        std::fprintf(stderr, "客户端启动失败: %s\n", started.error().message.c_str());
        return 1;
    }
    std::printf("SDL2 客户端已启动，连接 %s\n", config.session.endpoint.c_str());
    std::fflush(stdout);

    app.run();
    const int code = app.exit_code();
    app.shutdown();
    if (config.self_test) {
        std::printf("SELFTEST_%s\n", code == 0 ? "OK" : "FAILED");
    }
    return code;
}
