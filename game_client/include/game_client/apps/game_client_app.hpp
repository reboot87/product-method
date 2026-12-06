#pragma once

// 客户端组合根：把会话、场景、输入、渲染、音频组装到一个 render loop。
//
// 所有外部 IO 都通过接口注入，App 本身可在无显示器/CI 环境下用 NullRenderer
// 与 NullAudio 跑确定性帧循环；生产入口使用 SDL2 + SDL_mixer 实现。

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "framework/core/result.hpp"
#include "game_client/audio/audio_system.hpp"
#include "game_client/input/input_state.hpp"
#include "game_client/net/game_session.hpp"
#include "game_client/render/renderer.hpp"
#include "game_client/scene/camera.hpp"
#include "game_client/scene/world_state.hpp"

namespace game::client {

struct GameClientAppConfig {
    GameSessionConfig session;
    RendererConfig renderer;
    bool headless{false};
    bool no_audio{false};
    bool self_test{false};
    std::int64_t frame_limit{0};
};

class GameClientApp {
public:
    using RendererFactory = std::function<std::unique_ptr<IRenderer>()>;
    using AudioFactory = std::function<std::unique_ptr<IAudio>()>;
    using SessionFactory = GameSession::SessionFactory;

    explicit GameClientApp(GameClientAppConfig config, RendererFactory renderer_factory = {},
                           AudioFactory audio_factory = {}, SessionFactory session_factory = {});
    ~GameClientApp();

    GameClientApp(const GameClientApp&) = delete;
    GameClientApp& operator=(const GameClientApp&) = delete;

    fw::Result<void> initialize();
    void shutdown();
    void run();

    // 单帧驱动：测试可精确控制时间；生产 run() 按目标帧率调用。
    void pump_once(std::chrono::steady_clock::time_point now, double dt_seconds);

    bool should_exit() const noexcept { return exit_; }
    int exit_code() const noexcept { return exit_code_; }
    std::uint64_t frame_count() const noexcept { return frame_count_; }

    // 供自动化测试与脚本化操作使用的意图入口，与普通输入走同一条协议路径。
    void request_move_to(double x, double y);
    void request_skill(int slot);
    void request_chat(const std::string& text);

    WorldState& world() { return world_; }
    const WorldState& world() const { return world_; }
    Camera& camera() { return camera_; }
    GameSession& session() { return *session_; }
    IRenderer& renderer() { return *renderer_; }

private:
    void process_events();
    void consume_messages();
    void process_input(const InputSnapshot& input, double dt_seconds);
    void update_connection_text();
    void send_move_to(double x, double y);
    void send_skill(int slot);
    void send_chat(const std::string& text);
    std::uint64_t nearest_target() const;

    GameClientAppConfig config_;
    RendererFactory renderer_factory_;
    AudioFactory audio_factory_;
    SessionFactory session_factory_;
    std::unique_ptr<IRenderer> renderer_;
    std::unique_ptr<IAudio> audio_;
    std::unique_ptr<GameSession> session_;
    InputState input_;
    WorldState world_;
    Camera camera_;
    std::chrono::steady_clock::time_point last_move_intent_{};
    ConnectionState last_connection_state_{ConnectionState::Offline};
    std::uint64_t frame_count_{0};
    bool initialized_{false};
    bool exit_{false};
    bool self_test_logged_in_{false};
    bool self_test_moved_{false};
    int exit_code_{0};
};

} // namespace game::client
