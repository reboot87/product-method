// 客户端与真实服务端端到端测试。
//
// 1) 真实客户端 App（Null 渲染/音频）连真实服务端，完成登录、移动、断线重连；
// 2) 真实 game-client 进程连内存中的真实服务端，验证进程级启动与主链路。

#include <SDL.h>

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <thread>

#include "framework/core/process.hpp"
#include "game/apps/game_server.hpp"
#include "game_client/apps/game_client_app.hpp"

#include "test_framework.hpp"

using namespace game::apps;
using namespace game::client;

namespace {

class ServerFixture {
public:
    explicit ServerFixture(ServerConfig config) : server_(std::move(config)) {
        auto started = server_.start();
        started_ok_ = started.ok();
        if (!started_ok_) {
            error_ = started.error().message;
            return;
        }
        thread_ = std::thread([this] { server_.run(); });
    }

    ~ServerFixture() {
        server_.stop();
        if (thread_.joinable()) thread_.join();
    }

    bool ok() const { return started_ok_; }
    const std::string& error() const { return error_; }
    GameServer& server() { return server_; }
    std::string endpoint() const { return server_.endpoint(); }

private:
    GameServer server_;
    std::thread thread_;
    bool started_ok_{false};
    std::string error_;
};

std::string locate_config_directory() {
    namespace fs = std::filesystem;
    fs::path current = fs::current_path();
    for (int i = 0; i < 8; ++i) {
        const fs::path candidate = current / "config" / "game";
        if (fs::exists(candidate / "classes.json")) return candidate.string();
        if (!current.has_parent_path() || current.parent_path() == current) break;
        current = current.parent_path();
    }
    return {};
}

ServerConfig make_server_config(const std::string& endpoint = "tcp://127.0.0.1:0") {
    ServerConfig config;
    config.listen_endpoint = endpoint;
    config.config_directory = locate_config_directory();
    config.database_path = ":memory:";
    config.ticks_per_second = 120;
    return config;
}

GameClientAppConfig make_client_config(const std::string& endpoint,
                                       const std::string& account) {
    GameClientAppConfig config;
    config.headless = true;
    config.session.endpoint = endpoint;
    config.session.account = account;
    config.session.token = "integration_token";
    config.session.reconnect_base_delay = std::chrono::milliseconds(10);
    config.session.reconnect_max_delay = std::chrono::milliseconds(100);
    return config;
}

void pump_until(GameClientApp& app, const std::function<bool()>& predicate, int max_frames = 5000) {
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < max_frames && !predicate(); ++i) {
        app.pump_once(std::chrono::steady_clock::now(), 0.01);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (std::chrono::steady_clock::now() - start > std::chrono::seconds(20)) break;
    }
}

} // namespace

TEST(game_client_e2e_login_and_authoritative_move) {
    ServerFixture server(make_server_config());
    ASSERT_TRUE(server.ok());

    GameClientApp app(make_client_config(server.endpoint(), "client_e2e_move"));
    auto started = app.initialize();
    ASSERT_TRUE(started.ok());

    pump_until(app, [&app] {
        return app.session().authenticated() && app.world().has_local_player();
    });
    ASSERT_TRUE(app.session().authenticated());
    ASSERT_TRUE(app.world().has_local_player());

    const auto player_id = app.world().local_player_id();
    app.request_move_to(20.0, 20.0);

    // 走路过程可见：渲染坐标出现过严格位于起点与终点之间的中间值。
    bool saw_intermediate = false;
    pump_until(app, [&app, player_id, &saw_intermediate] {
        const EntityState* local = app.world().find_entity(player_id);
        if (local == nullptr) return false;
        if (local->render_x > 0.1 && local->render_x < 19.9) saw_intermediate = true;
        return local->authoritative_x == 20.0 && local->authoritative_y == 20.0;
    });
    const EntityState* local = app.world().find_entity(player_id);
    ASSERT_TRUE(local != nullptr);
    ASSERT_EQ(local->authoritative_x, 20.0);
    ASSERT_EQ(local->authoritative_y, 20.0);
    ASSERT_TRUE(saw_intermediate);
    app.shutdown();
}

TEST(game_client_e2e_reconnects_and_restores_login) {
    ServerConfig first_config = make_server_config();
    auto first = std::make_unique<ServerFixture>(first_config);
    ASSERT_TRUE(first->ok());
    const std::string endpoint = first->endpoint();

    GameClientApp app(make_client_config(endpoint, "client_e2e_reconnect"));
    auto started = app.initialize();
    ASSERT_TRUE(started.ok());
    pump_until(app, [&app] {
        return app.session().authenticated() && app.world().has_local_player();
    });
    ASSERT_TRUE(app.session().authenticated());
    const auto attempts_before = app.session().reconnect_attempts();

    first.reset();
    pump_until(app, [&app, attempts_before] {
        return app.session().state() == ConnectionState::Reconnecting &&
               app.session().reconnect_attempts() > attempts_before;
    });
    const auto attempts_during_reconnect = app.session().reconnect_attempts();
    ASSERT_TRUE(attempts_during_reconnect > attempts_before);

    auto second = std::make_unique<ServerFixture>(make_server_config(endpoint));
    ASSERT_TRUE(second->ok());
    pump_until(app, [&app] {
        return app.session().authenticated() && app.world().has_local_player();
    });
    ASSERT_TRUE(app.session().authenticated());
    app.shutdown();
}

TEST(game_client_process_selftest_against_real_server) {
    SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
    SDL_setenv("SDL_AUDIODRIVER", "dummy", 1);

    ServerFixture server(make_server_config());
    ASSERT_TRUE(server.ok());
    const auto handled_before = server.server().handled_messages();

#ifndef GAME_CLIENT_EXECUTABLE
#error "GAME_CLIENT_EXECUTABLE 未由 CMake 注入"
#endif
    const std::string command = std::string("\"") + GAME_CLIENT_EXECUTABLE +
                                "\" --headless --self-test --frames 1200 --endpoint " +
                                server.endpoint() +
                                " --account process_client --token process_token";
    auto spawned = fw::spawn_stdio_process(command);
    ASSERT_TRUE(spawned.ok());
    ASSERT_TRUE(spawned.value().process->wait_for(60000));

    // 客户端进程必须至少完成握手、登录与移动三条服务端可观测消息。
    ASSERT_TRUE(server.server().handled_messages() >= handled_before + 3);
    SDL_Quit();
}
