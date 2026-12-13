// SDL2 客户端单元与契约测试。
//
// 覆盖：协议载荷契约、消息队列、预测/和解、AOI、UI 聚合、输入映射、
// 会话握手/登录/重连、SDL 渲染与 SDL_mixer 真实初始化、无头帧循环。

#include <SDL.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "game/protocol/protocol.hpp"
#include "game_client/apps/game_client_app.hpp"
#include "game_client/audio/audio_system.hpp"
#include "game_client/net/game_session.hpp"
#include "game_client/render/renderer.hpp"
#include "game_client/scene/world_state.hpp"

#include "test_framework.hpp"

using namespace game::client;
using fw::Json;

namespace {

std::string locate_font() {
    namespace fs = std::filesystem;
    const fs::path relative = fs::path("assets") / "fonts" / "DejaVuSans.ttf";
    fs::path current = fs::current_path();
    for (int i = 0; i < 8; ++i) {
        const fs::path candidate = current / relative;
        if (fs::exists(candidate)) return candidate.string();
        if (!current.has_parent_path() || current.parent_path() == current) break;
        current = current.parent_path();
    }
    return {};
}

Json object() { return Json::Object{}; }

Json hello_payload() {
    Json payload = object();
    payload["version_major"] = Json(1.0);
    payload["version_minor"] = Json(0.0);
    payload["client_build"] = Json(std::string("unit"));
    return payload;
}

Json login_payload() {
    Json payload = object();
    payload["account"] = Json(std::string("unit"));
    payload["token"] = Json(std::string("token"));
    return payload;
}

class FakeSession final : public fw::ISession {
public:
    fw::Result<void> connect(std::string_view, PushHandler on_push,
                             CloseHandler on_close) override {
        on_push_ = std::move(on_push);
        on_close_ = std::move(on_close);
        connected_.store(true);
        return {};
    }

    fw::Result<void> send(fw::SessionMessage message) override {
        if (!connected_.load()) {
            return fw::make_error(fw::ErrorCode::NetworkError, "fake closed");
        }
        sent.push_back(std::move(message));
        return {};
    }

    void close() override { connected_.store(false); }

    bool connected() const noexcept override { return connected_.load(); }

    void deliver(fw::SessionMessage message) {
        if (on_push_) on_push_(std::move(message));
    }

    void simulate_close(std::string reason) {
        connected_.store(false);
        if (on_close_) on_close_(std::move(reason));
    }

    std::vector<fw::SessionMessage> sent;

private:
    PushHandler on_push_;
    CloseHandler on_close_;
    std::atomic<bool> connected_{false};
};

} // namespace

TEST(client_outbound_payloads_match_protocol_schema) {
    Json move = object();
    move["target_x"] = Json(10.0);
    move["target_y"] = Json(20.0);
    Json cast = object();
    cast["skill_id"] = Json(1.0);
    cast["target_entity_id"] = Json(1001.0);
    Json chat = object();
    chat["channel"] = Json(std::string("world"));
    chat["text"] = Json(std::string("hello"));

    const std::pair<const char*, Json> cases[] = {
        {"session.hello", hello_payload()},
        {"session.login", login_payload()},
        {"move.request", move},
        {"combat.cast_request", cast},
        {"chat.send", chat},
    };
    for (const auto& entry : cases) {
        const auto type = game::protocol::messageTypeFromName(entry.first);
        ASSERT_TRUE(type.has_value());
        auto validated = game::protocol::validateMessagePayload(*type, entry.second);
        ASSERT_TRUE(validated.ok());
    }

    Json extra = hello_payload();
    extra["not_declared"] = Json(1.0);
    auto rejected = game::protocol::validateMessagePayload(
        game::protocol::MessageType::SessionHello, extra);
    ASSERT_TRUE(!rejected.ok());
}

TEST(client_message_queue_drops_oldest_and_preserves_order) {
    MessageQueue queue(2);
    queue.push(fw::SessionMessage{"a", 1, object()});
    queue.push(fw::SessionMessage{"b", 2, object()});
    queue.push(fw::SessionMessage{"c", 3, object()});
    ASSERT_EQ(queue.size(), 2u);

    std::vector<fw::SessionMessage> out;
    ASSERT_TRUE(queue.drain(&out));
    ASSERT_EQ(out.size(), 2u);
    ASSERT_EQ(out[0].type, std::string("b"));
    ASSERT_EQ(out[1].type, std::string("c"));
    ASSERT_TRUE(!queue.drain(&out));
}

TEST(client_world_predicts_and_reconciles_movement) {
    WorldState world;
    Json login = object();
    login["player_id"] = Json(1.0);
    login["account"] = Json(std::string("unit"));
    login["class_id"] = Json(0.0);
    login["level"] = Json(1.0);
    login["x"] = Json(0.0);
    login["y"] = Json(0.0);
    world.apply_message(fw::SessionMessage{"session.login_result", 0, login});

    world.set_move_target(100.0, 0.0);
    world.note_move_sent(10);
    const auto now = std::chrono::steady_clock::now();
    world.update(now, 0.1);
    const EntityState* local = world.find_entity(1);
    ASSERT_TRUE(local != nullptr);
    ASSERT_TRUE(local->render_x > 0.0);
    ASSERT_TRUE(local->render_x < 100.0);

    // 服务端逐帧推送"当前进度点"（与实际推进节奏一致的小步）。
    // 小幅偏差不覆盖本地目标，角色继续朝终点走，而不是在进度点停住。
    Json update = object();
    update["entity_id"] = Json(1.0);
    update["x"] = Json(4.0);
    update["y"] = Json(0.0);
    update["tick"] = Json(5.0);
    world.apply_message(fw::SessionMessage{"move.update", 0, update});
    ASSERT_EQ(world.pending_moves().size(), 0u);
    ASSERT_EQ(world.find_entity(1)->target_x, 100.0);
    ASSERT_TRUE(world.find_entity(1)->render_x < 100.0);
    world.update(now, 0.1);
    ASSERT_TRUE(world.find_entity(1)->render_x > 2.0);

    // 大幅偏差必须吸附到权威坐标，防止预测漂移失控。
    Json correction = object();
    correction["entity_id"] = Json(1.0);
    correction["x"] = Json(-50.0);
    correction["y"] = Json(0.0);
    correction["tick"] = Json(6.0);
    world.apply_message(fw::SessionMessage{"move.update", 0, correction});
    ASSERT_EQ(world.find_entity(1)->render_x, -50.0);
    ASSERT_EQ(world.find_entity(1)->target_x, -50.0);
}

TEST(client_world_aoi_enter_and_leave) {
    WorldState world;
    Json enter = object();
    Json ids = Json::Array{};
    ids.push_back(Json(2.0));
    enter["entity_ids"] = ids;
    world.apply_message(fw::SessionMessage{"aoi.enter", 0, enter});
    ASSERT_EQ(world.visible_ids().size(), 1u);
    ASSERT_TRUE(world.find_entity(2) != nullptr);

    Json leave = object();
    leave["entity_ids"] = ids;
    world.apply_message(fw::SessionMessage{"aoi.leave", 0, leave});
    ASSERT_EQ(world.visible_ids().size(), 0u);
    ASSERT_TRUE(world.find_entity(2) == nullptr);
}

TEST(client_world_aggregates_ui_messages) {
    WorldState world;
    Json damage = object();
    damage["source_id"] = Json(1001.0);
    damage["target_id"] = Json(1002.0);
    damage["damage"] = Json(42.0);
    damage["critical"] = Json(true);
    world.apply_message(fw::SessionMessage{"combat.damage", 0, damage});
    ASSERT_EQ(world.floating_texts().size(), 1u);

    Json inventory = object();
    Json items = Json::Array{};
    items.push_back(Json(7.0));
    inventory["item_ids"] = items;
    inventory["silver"] = Json(123.0);
    inventory["capacity"] = Json(20.0);
    world.apply_message(fw::SessionMessage{"item.inventory_snapshot", 0, inventory});
    ASSERT_EQ(world.ui().silver, 123);
    ASSERT_EQ(world.ui().inventory_count, 1u);

    Json quest = object();
    quest["quest_id"] = Json(9.0);
    quest["objective_index"] = Json(0.0);
    quest["current"] = Json(2.0);
    quest["required"] = Json(5.0);
    world.apply_message(fw::SessionMessage{"quest.progress", 0, quest});
    ASSERT_EQ(world.ui().quests.size(), 1u);
    ASSERT_EQ(world.ui().quests[0].current, 2);

    Json chat = object();
    chat["channel"] = Json(std::string("world"));
    chat["sender_name"] = Json(std::string("hero"));
    chat["text"] = Json(std::string("hi"));
    world.apply_message(fw::SessionMessage{"chat.broadcast", 0, chat});
    ASSERT_EQ(world.ui().chat.size(), 1u);
    ASSERT_EQ(world.ui().chat[0].text, std::string("hi"));

    Json war = object();
    war["wei_score"] = Json(1.0);
    war["shu_score"] = Json(2.0);
    war["wu_score"] = Json(3.0);
    war["phase"] = Json(std::string("battle"));
    war["tick"] = Json(10.0);
    world.apply_message(fw::SessionMessage{"war.score_snapshot", 0, war});
    ASSERT_TRUE(!world.ui().event_log.empty());
}

TEST(client_world_consumes_war_result) {
    WorldState world;
    Json result = object();
    result["winner"] = Json(std::string("wei"));
    result["duration_ms"] = Json(3500.0);
    result["personal_contribution"] = Json(12.0);
    world.apply_message(fw::SessionMessage{"war.result", 0, result});

    ASSERT_TRUE(world.ui().war_result.received);
    ASSERT_EQ(world.ui().war_result.winner, std::string("wei"));
    ASSERT_EQ(world.ui().war_result.duration_ms, 3500u);
    ASSERT_EQ(world.ui().war_result.personal_contribution, 12);
}

TEST(client_input_maps_keyboard_mouse_and_hotkeys) {
    InputState input;
    Camera camera;
    SDL_Event event{};
    event.type = SDL_KEYDOWN;
    event.key.keysym.sym = SDLK_d;
    input.on_event(event);
    InputSnapshot snapshot = input.snapshot(camera, 1024, 640);
    ASSERT_EQ(snapshot.move_x, 1.0);
    input.clear_frame_actions();

    event = SDL_Event{};
    event.type = SDL_MOUSEBUTTONDOWN;
    event.button.button = SDL_BUTTON_LEFT;
    event.button.state = SDL_PRESSED;
    event.button.x = 512;
    event.button.y = 320;
    input.on_event(event);
    snapshot = input.snapshot(camera, 1024, 640);
    ASSERT_TRUE(snapshot.has_world_target);
    ASSERT_EQ(snapshot.target_x, 0.0);
    ASSERT_EQ(snapshot.target_y, 0.0);
    input.clear_frame_actions();

    event = SDL_Event{};
    event.type = SDL_KEYDOWN;
    event.key.keysym.sym = SDLK_3;
    input.on_event(event);
    snapshot = input.snapshot(camera, 1024, 640);
    ASSERT_EQ(snapshot.skill_slot, 2);
}

TEST(client_session_handshakes_logins_and_restores_after_disconnect) {
    GameSessionConfig config;
    config.endpoint = "tcp://127.0.0.1:1";
    config.account = "unit";
    config.token = "token";
    config.reconnect_base_delay = std::chrono::milliseconds(0);
    config.reconnect_max_delay = std::chrono::milliseconds(0);

    std::vector<FakeSession*> created;
    auto factory = [&created](const fw::SessionConfig&) {
        auto fake = std::make_unique<FakeSession>();
        created.push_back(fake.get());
        return fake;
    };

    GameSession session(config, factory);
    ASSERT_TRUE(session.start().ok());
    ASSERT_EQ(created.size(), 1u);
    ASSERT_EQ(created[0]->sent.size(), 1u);
    ASSERT_EQ(created[0]->sent[0].type, std::string("session.hello"));

    Json hello_ok = object();
    hello_ok["version_major"] = Json(1.0);
    hello_ok["version_minor"] = Json(0.0);
    hello_ok["tick_rate"] = Json(60.0);
    created[0]->deliver(fw::SessionMessage{"session.hello_ok", 0, hello_ok});
    ASSERT_EQ(created[0]->sent.size(), 2u);
    ASSERT_EQ(created[0]->sent[1].type, std::string("session.login"));

    Json login_result = object();
    login_result["player_id"] = Json(1001.0);
    login_result["account"] = Json(std::string("unit"));
    created[0]->deliver(fw::SessionMessage{"session.login_result", 0, login_result});
    ASSERT_TRUE(session.authenticated());
    ASSERT_EQ(session.state(), ConnectionState::Online);

    created[0]->simulate_close("network dropped");
    ASSERT_EQ(session.state(), ConnectionState::Reconnecting);
    ASSERT_TRUE(!session.authenticated());

    session.update(std::chrono::steady_clock::now());
    ASSERT_EQ(created.size(), 2u);
    ASSERT_EQ(created[1]->sent.size(), 1u);
    ASSERT_EQ(created[1]->sent[0].type, std::string("session.hello"));
    created[1]->deliver(fw::SessionMessage{"session.hello_ok", 0, hello_ok});
    ASSERT_EQ(created[1]->sent.size(), 2u);
    ASSERT_EQ(created[1]->sent[1].type, std::string("session.login"));
    created[1]->deliver(fw::SessionMessage{"session.login_result", 0, login_result});
    ASSERT_TRUE(session.authenticated());
    session.stop();
}

TEST(client_sdl_renderer_renders_offscreen) {
    SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
    const std::string font = locate_font();
    ASSERT_TRUE(!font.empty());
    RendererConfig config;
    config.width = 320;
    config.height = 240;
    config.font_path = font;

    SdlRenderer renderer;
    auto started = renderer.init(config);
    ASSERT_TRUE(started.ok());
    WorldState world;
    Json login = object();
    login["player_id"] = Json(1.0);
    login["account"] = Json(std::string("render"));
    login["x"] = Json(4.0);
    login["y"] = Json(8.0);
    world.apply_message(fw::SessionMessage{"session.login_result", 0, login});
    Camera camera;
    camera.follow(4.0, 8.0);
    auto rendered = renderer.render(world, camera, world.ui());
    ASSERT_TRUE(rendered.ok());
    renderer.shutdown();
    SDL_Quit();
}

TEST(client_mixer_audio_initializes_and_plays_cues) {
    SDL_setenv("SDL_AUDIODRIVER", "dummy", 1);
    MixerAudio audio;
    auto started = audio.init();
    ASSERT_TRUE(started.ok());
    audio.play(AudioCue::Connected);
    audio.play(AudioCue::Damage);
    audio.shutdown();
    SDL_Quit();
}

TEST(client_app_pumps_headless_frames) {
    GameClientAppConfig config;
    config.headless = true;
    config.frame_limit = 10;
    config.session.endpoint = "tcp://127.0.0.1:1";

    auto app = std::make_unique<GameClientApp>(config);
    auto started = app->initialize();
    ASSERT_TRUE(started.ok());
    const auto now = std::chrono::steady_clock::now();
    for (int i = 0; i < 10; ++i) {
        app->pump_once(now, 0.01);
    }
    ASSERT_EQ(app->frame_count(), 10u);
    app->shutdown();
}

// ============ M5：权威怪物/掉落实体消费 ============

TEST(client_world_consumes_entity_snapshot_monsters_and_drops) {
    WorldState world;
    Json data = Json::Object{};
    data["entity_ids"] = Json::Array{Json(10.0), Json(11.0)};
    data["kinds"] = Json::Array{Json(1.0), Json(2.0)};
    data["template_ids"] = Json::Array{Json(1001.0), Json(2001.0)};
    data["xs"] = Json::Array{Json(3.0), Json(4.0)};
    data["ys"] = Json::Array{Json(5.0), Json(6.0)};
    data["hps"] = Json::Array{Json(8.0), Json(1.0)};
    data["max_hps"] = Json::Array{Json(12.0), Json(1.0)};
    fw::SessionMessage message;
    message.type = "entity.snapshot";
    message.data = data;
    world.apply_message(message);

    ASSERT_EQ(world.world_entities().size(), 2U);
    const auto& monster = world.world_entities()[0];
    ASSERT_EQ(monster.kind, 1U);
    ASSERT_EQ(monster.template_id, 1001U);
    ASSERT_EQ(monster.hp, 8);
    ASSERT_EQ(monster.max_hp, 12);
    const auto& drop = world.world_entities()[1];
    ASSERT_EQ(drop.kind, 2U);
    ASSERT_EQ(drop.template_id, 2001U);
}

TEST(client_world_entity_snapshot_replaces_whole_set) {
    WorldState world;
    Json initial = Json::Object{};
    initial["entity_ids"] = Json::Array{Json(10.0)};
    initial["kinds"] = Json::Array{Json(1.0)};
    initial["template_ids"] = Json::Array{Json(1001.0)};
    initial["xs"] = Json::Array{Json(3.0)};
    initial["ys"] = Json::Array{Json(3.0)};
    initial["hps"] = Json::Array{Json(12.0)};
    initial["max_hps"] = Json::Array{Json(12.0)};
    fw::SessionMessage m1;
    m1.type = "entity.snapshot";
    m1.data = initial;
    world.apply_message(m1);
    ASSERT_EQ(world.world_entities().size(), 1U);

    // 新快照为空集：怪物死亡后应从画面移除。
    Json empty = Json::Object{};
    empty["entity_ids"] = Json::Array{};
    empty["kinds"] = Json::Array{};
    empty["template_ids"] = Json::Array{};
    empty["xs"] = Json::Array{};
    empty["ys"] = Json::Array{};
    empty["hps"] = Json::Array{};
    empty["max_hps"] = Json::Array{};
    fw::SessionMessage m2;
    m2.type = "entity.snapshot";
    m2.data = empty;
    world.apply_message(m2);
    ASSERT_EQ(world.world_entities().size(), 0U);
}

TEST(client_world_consumes_map_snapshot) {
    WorldState world;
    ASSERT_TRUE(!world.has_map());

    Json data = Json::Object{};
    data["map_id"] = Json(1.0);
    data["name"] = Json("青石镇");
    data["columns"] = Json(20.0);
    data["rows"] = Json(20.0);
    data["spawn_x"] = Json(0.0);
    data["spawn_y"] = Json(0.0);
    data["rect_kinds"] = Json::Array{Json(4.0)};
    data["rect_xs"] = Json::Array{Json(5.0)};
    data["rect_ys"] = Json::Array{Json(0.0)};
    data["rect_ws"] = Json::Array{Json(1.0)};
    data["rect_hs"] = Json::Array{Json(10.0)};

    fw::SessionMessage message;
    message.type = "map.snapshot";
    message.data = data;
    world.apply_message(message);

    ASSERT_TRUE(world.has_map());
    ASSERT_EQ(world.map().name, std::string("青石镇"));
    ASSERT_TRUE(world.map().is_blocked(5, 3));
    ASSERT_TRUE(!world.map().is_blocked(6, 3));
}

TEST(client_world_tracks_authoritative_path) {
    WorldState world;
    Json data = Json::Object{};
    data["entity_id"] = Json(1000.0);
    data["tick"] = Json(7.0);
    data["xs"] = Json::Array{Json(0.0), Json(3.0), Json(3.0)};
    data["ys"] = Json::Array{Json(0.0), Json(0.0), Json(4.0)};
    data["status"] = Json("found");
    data["degraded"] = Json(false);

    fw::SessionMessage message;
    message.type = "move.path";
    message.data = data;
    world.apply_message(message);

    ASSERT_EQ(world.path().waypoints.size(), 3U);
    ASSERT_EQ(world.path().status, std::string("found"));
    ASSERT_TRUE(!world.path().degraded);
}

TEST(client_world_consumes_kill_reward_and_level) {
    WorldState world;
    Json data = Json::Object{};
    data["experience"] = Json(25.0);
    data["silver"] = Json(5.0);
    data["level"] = Json(2.0);
    fw::SessionMessage message;
    message.type = "combat.kill_reward";
    message.data = data;
    world.apply_message(message);
    ASSERT_EQ(world.ui().experience, 25);
    ASSERT_EQ(world.ui().silver, 5);
    ASSERT_EQ(world.ui().level, 2U);
}
