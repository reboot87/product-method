#include "game_client/apps/game_client_app.hpp"

#include <SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <thread>
#include <utility>

#include "game_client/constants.hpp"

namespace game::client {

namespace {

const char* connection_text(ConnectionState state) {
    switch (state) {
    case ConnectionState::Offline: return "OFFLINE";
    case ConnectionState::Connecting: return "CONNECTING...";
    case ConnectionState::Handshaking: return "HANDSHAKING...";
    case ConnectionState::Online: return "ONLINE";
    case ConnectionState::Reconnecting: return "RECONNECTING...";
    case ConnectionState::Failed: return "CONNECTION FAILED";
    }
    return "UNKNOWN";
}

} // namespace

GameClientApp::GameClientApp(GameClientAppConfig config, RendererFactory renderer_factory,
                             AudioFactory audio_factory, SessionFactory session_factory)
    : config_(std::move(config)),
      renderer_factory_(std::move(renderer_factory)),
      audio_factory_(std::move(audio_factory)),
      session_factory_(std::move(session_factory)) {}

GameClientApp::~GameClientApp() { shutdown(); }

fw::Result<void> GameClientApp::initialize() {
    if (initialized_) return {};
    if (SDL_Init(SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER) != 0) {
        return fw::make_error(fw::ErrorCode::Internal,
                              std::string("SDL 事件系统初始化失败: ") + SDL_GetError());
    }

    if (renderer_factory_) {
        renderer_ = renderer_factory_();
    } else if (config_.headless) {
        renderer_ = std::make_unique<NullRenderer>();
    } else {
        renderer_ = std::make_unique<SdlRenderer>();
    }
    if (!renderer_) return fw::make_error(fw::ErrorCode::Internal, "渲染器工厂返回空实例");
    auto rendered = renderer_->init(config_.renderer);
    if (!rendered.ok()) return rendered;

    if (audio_factory_) {
        audio_ = audio_factory_();
    } else if (config_.headless || config_.no_audio) {
        audio_ = std::make_unique<NullAudio>();
    } else {
        audio_ = std::make_unique<MixerAudio>();
    }
    if (!audio_) return fw::make_error(fw::ErrorCode::Internal, "音频工厂返回空实例");
    if (!config_.no_audio) {
        auto sounded = audio_->init();
        if (!sounded.ok()) return sounded;
    }

    session_ = std::make_unique<GameSession>(config_.session, session_factory_);
    auto connected = session_->start();
    if (!connected.ok()) return connected;
    initialized_ = true;
    world_.set_connection_text(connection_text(session_->state()));
    return {};
}

void GameClientApp::shutdown() {
    if (session_) session_->stop();
    if (audio_) audio_->shutdown();
    if (renderer_) renderer_->shutdown();
    session_.reset();
    audio_.reset();
    renderer_.reset();
    initialized_ = false;
    SDL_Quit();
}

void GameClientApp::run() {
    auto last = std::chrono::steady_clock::now();
    const auto frame_budget = std::chrono::microseconds(kRenderFrameBudgetUs);
    while (!exit_) {
        const auto now = std::chrono::steady_clock::now();
        const double dt =
            std::chrono::duration<double>(now - last).count();
        last = now;
        pump_once(now, dt);
        if (config_.frame_limit > 0 &&
            frame_count_ >= static_cast<std::uint64_t>(config_.frame_limit)) {
            if (config_.self_test && (!self_test_logged_in_ || !self_test_moved_)) {
                exit_code_ = 1;
            }
            exit_ = true;
            break;
        }
        const auto spent = std::chrono::steady_clock::now() - now;
        if (spent < frame_budget) {
            std::this_thread::sleep_for(frame_budget - spent);
        }
    }
}

void GameClientApp::pump_once(std::chrono::steady_clock::time_point now, double dt_seconds) {
    if (!initialized_ || exit_) return;
    process_events();
    session_->update(now);
    consume_messages();

    const InputSnapshot input =
        input_.snapshot(camera_, renderer_->width(), renderer_->height());
    input_.clear_frame_actions();
    process_input(input, dt_seconds);

    world_.update(now, dt_seconds);
    const EntityState* local = world_.find_entity(world_.local_player_id());
    if (local != nullptr) {
        camera_.follow(local->render_x, local->render_y);
    }
    update_connection_text();
    (void)renderer_->render(world_, camera_, world_.ui());
    ++frame_count_;

    if (config_.self_test && self_test_logged_in_ && self_test_moved_) {
        exit_code_ = 0;
        exit_ = true;
    }
}

void GameClientApp::request_move_to(double x, double y) { send_move_to(x, y); }

void GameClientApp::request_skill(int slot) { send_skill(slot); }

void GameClientApp::request_chat(const std::string& text) { send_chat(text); }

void GameClientApp::process_events() {
    SDL_Event event;
    while (SDL_PollEvent(&event) != 0) {
        input_.on_event(event);
    }
}

void GameClientApp::consume_messages() {
    std::vector<fw::SessionMessage> messages;
    if (!session_->drain(&messages)) return;
    for (const auto& message : messages) {
        world_.apply_message(message);
        if (message.type == "session.login_result") {
            self_test_logged_in_ = true;
            if (config_.self_test) {
                request_move_to(kSelfTestMoveX, kSelfTestMoveY);
            }
            last_connection_state_ = session_->state();
        } else if (message.type == "session.error") {
            world_.set_error_text(message.data.has("message")
                                      ? message.data.at("message").as_string()
                                      : std::string("服务端错误"));
        } else if (message.type == "move.update") {
            if (world_.has_local_player() &&
                message.data.has("entity_id") &&
                message.data.at("entity_id").as_uint() == world_.local_player_id()) {
                self_test_moved_ = true;
            }
            audio_->play(AudioCue::Move);
        } else if (message.type == "combat.damage") {
            audio_->play(AudioCue::Damage);
        } else if (message.type == "item.pickup_result") {
            audio_->play(AudioCue::Loot);
        } else if (message.type == "quest.complete") {
            audio_->play(AudioCue::QuestComplete);
        }
    }
}

void GameClientApp::process_input(const InputSnapshot& input, double dt_seconds) {
    if (input.quit) {
        exit_ = true;
        return;
    }
    if (input.toggle_inventory) world_.toggle_inventory();
    if (input.toggle_quest_tracker) world_.toggle_quest_tracker();
    if (input.send_chat) send_chat(input.chat_text);
    if (input.skill_slot >= 0) send_skill(input.skill_slot);

    if (!session_->authenticated()) return;
    if (input.has_world_target) {
        send_move_to(input.target_x, input.target_y);
        return;
    }
    if (input.move_x == 0.0 && input.move_y == 0.0) return;

    // 键盘方向键生成的是意图目标点，仍然走服务端权威移动协议。
    const auto now = std::chrono::steady_clock::now();
    const auto interval = std::chrono::milliseconds(kMoveIntentIntervalMs);
    if (now - last_move_intent_ < interval) return;
    last_move_intent_ = now;
    const EntityState* local = world_.find_entity(world_.local_player_id());
    if (local == nullptr) return;
    const double length = std::hypot(input.move_x, input.move_y);
    const double normalized_x = length > 0.0 ? input.move_x / length : 0.0;
    const double normalized_y = length > 0.0 ? input.move_y / length : 0.0;
    send_move_to(local->render_x + normalized_x * kKeyboardMoveStep,
                 local->render_y + normalized_y * kKeyboardMoveStep);
    (void)dt_seconds;
}

void GameClientApp::update_connection_text() {
    const ConnectionState state = session_->state();
    if (state != last_connection_state_) {
        if (state == ConnectionState::Online) {
            audio_->play(AudioCue::Connected);
        } else if (state == ConnectionState::Reconnecting ||
                   state == ConnectionState::Failed) {
            audio_->play(AudioCue::Disconnected);
        }
        last_connection_state_ = state;
    }
    world_.set_connection_text(connection_text(state));
}

void GameClientApp::send_move_to(double x, double y) {
    const std::uint64_t seq = session_->next_seq();
    fw::Json payload = fw::Json::Object{};
    payload["target_x"] = fw::Json(static_cast<double>(static_cast<std::int64_t>(x)));
    payload["target_y"] = fw::Json(static_cast<double>(static_cast<std::int64_t>(y)));
    if (!session_->send("move.request", std::move(payload)).ok()) return;
    world_.set_move_target(x, y);
    world_.note_move_sent(seq);
}

void GameClientApp::send_skill(int slot) {
    if (slot < 0 || slot >= kSkillSlotCount) return;
    const std::uint64_t target = nearest_target();
    if (target == 0) return;
    fw::Json payload = fw::Json::Object{};
    payload["skill_id"] = fw::Json(static_cast<double>(slot + 1));
    payload["target_entity_id"] = fw::Json(static_cast<double>(target));
    (void)session_->send("combat.cast_request", std::move(payload));
}

void GameClientApp::send_chat(const std::string& text) {
    fw::Json payload = fw::Json::Object{};
    payload["channel"] = fw::Json(std::string("world"));
    payload["text"] = fw::Json(text);
    (void)session_->send("chat.send", std::move(payload));
}

std::uint64_t GameClientApp::nearest_target() const {
    if (!world_.has_local_player()) return 0;
    const EntityState* local = world_.find_entity(world_.local_player_id());
    if (local == nullptr) return 0;
    std::uint64_t best = 0;
    double best_distance = 0.0;
    for (const auto id : world_.visible_ids()) {
        if (id == world_.local_player_id()) continue;
        const EntityState* entity = world_.find_entity(id);
        if (entity == nullptr) continue;
        const double d = std::hypot(entity->render_x - local->render_x,
                                    entity->render_y - local->render_y);
        if (best == 0 || d < best_distance) {
            best = id;
            best_distance = d;
        }
    }
    // 没有可见目标时仍允许施法请求，但目标设为自身，由服务端决定拒绝原因。
    return best == 0 ? world_.local_player_id() : best;
}

} // namespace game::client
