// 完整地图 + 服务端权威 A* 的「可视化验收」工具。
//
// 真实链路：进程内 GameServer + 真实 TCP 客户端会话 + 真实帧 -> WorldState
//         -> 真实 SdlRenderer 离屏渲染 -> PPM 截图。
// 验收内容：
//   1. 登录后收到 map.snapshot，画面显示服务端权威地图（墙体/河道/桥）；
//   2. 点击墙后的目标点，服务端返回 move.path，画面绘制 A* 规划折线；
//   3. 玩家沿路径绕过墙体，而不是直线穿墙（截图为证）；
//   4. 点击墙体本身被服务端拒绝，并显示明确错误。
//
// 用法：game-map-path-visual [输出目录] [字体路径]

#include <algorithm>
#include <cmath>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "framework/net/session.hpp"
#include "game/apps/game_server.hpp"
#include "game_client/render/renderer.hpp"
#include "game_client/scene/camera.hpp"
#include "game_client/scene/world_state.hpp"

using namespace game::apps;
using fw::Json;

namespace {

class Inbox {
public:
    void push(fw::SessionMessage m) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            messages_.push_back(std::move(m));
        }
        cv_.notify_all();
    }
    bool wait_for(const std::string& type, std::chrono::milliseconds timeout,
                  fw::SessionMessage* out) {
        std::unique_lock<std::mutex> lock(mutex_);
        const bool ok = cv_.wait_for(lock, timeout, [&] {
            for (const auto& m : messages_) if (m.type == type) return true;
            return false;
        });
        if (!ok) return false;
        for (auto it = messages_.begin(); it != messages_.end(); ++it) {
            if (it->type == type) {
                if (out) *out = *it;
                messages_.erase(it);
                return true;
            }
        }
        return false;
    }
    std::vector<fw::SessionMessage> drain() {
        std::lock_guard<std::mutex> lock(mutex_);
        auto copy = messages_;
        messages_.clear();
        return copy;
    }
private:
    std::mutex mutex_;
    std::condition_variable cv_;
    std::vector<fw::SessionMessage> messages_;
};

void send_frame(fw::ISession& session, const std::string& type, Json payload) {
    fw::SessionMessage m;
    m.type = type;
    m.seq = 1;
    m.data = std::move(payload);
    (void)session.send(std::move(m));
}

// 工具用真实 sleep 等待服务端推进；本地预测必须像游戏主循环那样按经过的
// 墙钟时间分帧调用 update()，否则 render 坐标不会沿 waypoint 前进，截图里
// 角色会停在原地（权威坐标正确但画面不走路）。
class SimClock {
public:
    void advance(game::client::WorldState& world) {
        const auto now = std::chrono::steady_clock::now();
        if (!started_) {
            last_ = now;
            started_ = true;
            return;
        }
        const double dt = std::chrono::duration<double>(now - last_).count();
        last_ = now;
        // 以 ~60Hz 分帧推进，单帧上限交给 WorldState::update 内部裁剪。
        const int frames = std::max(1, static_cast<int>(std::ceil(dt * 60.0)));
        for (int i = 0; i < frames; ++i) world.update(now, dt / frames);
    }
private:
    std::chrono::steady_clock::time_point last_{};
    bool started_{false};
};

void feed(game::client::WorldState& world, Inbox& inbox, SimClock& clock) {
    for (const auto& m : inbox.drain()) world.apply_message(m);
    clock.advance(world);
}

std::string locate_config() {
    namespace fs = std::filesystem;
    fs::path cur = fs::current_path();
    for (int i = 0; i < 6; ++i) {
        fs::path candidate = cur / "config" / "game";
        if (fs::exists(candidate / "classes.json") && fs::exists(candidate / "map.json")) {
            return candidate.string();
        }
        if (!cur.has_parent_path() || cur.parent_path() == cur) break;
        cur = cur.parent_path();
    }
    return {};
}

std::string locate_font(const std::string& explicit_path) {
    namespace fs = std::filesystem;
    if (!explicit_path.empty() && fs::exists(explicit_path)) return explicit_path;
    const fs::path preferred = fs::path("assets") / "fonts" / "NotoSansSC-Subset.otf";
    const fs::path fallback = fs::path("assets") / "fonts" / "DejaVuSans.ttf";
    fs::path cur = fs::current_path();
    for (int i = 0; i < 8; ++i) {
        for (const auto& rel : {preferred, fallback}) {
            const fs::path candidate = cur / rel;
            if (fs::exists(candidate)) return candidate.string();
        }
        if (!cur.has_parent_path() || cur.parent_path() == cur) break;
        cur = cur.parent_path();
    }
    return fallback.string();
}

} // namespace

int main(int argc, char** argv) {
    namespace fs = std::filesystem;
    const std::string out_dir = argc > 1 ? argv[1] : "docs/screenshots/map_visual";
    const std::string font = locate_font(argc > 2 ? argv[2] : "");
    const std::string config = locate_config();
    if (config.empty()) {
        std::fprintf(stderr, "找不到 config/game（含 map.json）\n");
        return 2;
    }
    fs::create_directories(out_dir);

    ServerConfig server_config;
    server_config.config_directory = config;
    server_config.database_path = ":memory:";
    GameServer server(server_config);
    auto started = server.start();
    if (!started.ok()) {
        std::fprintf(stderr, "服务端启动失败: %s\n", started.error().message.c_str());
        return 2;
    }
    std::thread runner([&server] { server.run(); });

    auto client = fw::make_tcp_session();
    Inbox inbox;
    SimClock clock;
    game::client::WorldState world;
    const bool connected = client->connect(server.endpoint(),
        [&](fw::SessionMessage m) { inbox.push(std::move(m)); },
        [](std::string) {}).ok();
    if (!connected) {
        std::fprintf(stderr, "客户端连接失败\n");
        server.stop(); runner.join();
        return 2;
    }

    Json login = Json::Object{};
    login["account"] = Json("pathfinder_demo");
    login["token"] = Json("pathfinder_demo_token");
    send_frame(*client, "session.login", login);
    fw::SessionMessage login_reply;
    bool ok = inbox.wait_for("session.login_result", std::chrono::seconds(8), &login_reply);
    if (ok) world.apply_message(login_reply);
    // 等 map.snapshot / 背包 / 实体快照等登录推送。
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    feed(world, inbox, clock);
    if (!ok || !world.has_map()) {
        std::fprintf(stderr, "登录或地图快照失败\n");
        client->close(); server.stop(); runner.join();
        return 2;
    }

    game::client::RendererConfig renderer_config;
    renderer_config.width = 1024;
    renderer_config.height = 640;
    renderer_config.font_path = font;
    renderer_config.offscreen = true;
    game::client::SdlRenderer renderer;
    auto inited = renderer.init(renderer_config);
    if (!inited.ok()) {
        std::fprintf(stderr, "渲染器初始化失败: %s\n", inited.error().message.c_str());
        client->close(); server.stop(); runner.join();
        return 2;
    }

    game::client::Camera camera;
    const auto* local = world.find_entity(world.local_player_id());
    if (local != nullptr) camera.follow(local->render_x, local->render_y);

    int shot_index = 0;
    auto shot = [&](const char* label) {
        feed(world, inbox, clock);
        (void)renderer.render(world, camera, world.ui());
        char name[128] = {0};
        std::snprintf(name, sizeof(name), "%02d_%s.ppm", ++shot_index, label);
        const std::string path = (fs::path(out_dir) / name).string();
        auto saved = renderer.save_ppm(path);
        if (!saved.ok()) {
            std::printf("截图失败 %s: %s\n", path.c_str(), saved.error().message.c_str());
            return false;
        }
        std::printf("[shot] %s | 路径点=%zu 坐标=(%.1f,%.1f)\n", name,
                    world.path().waypoints.size(), camera.x(), camera.y());
        return true;
    };

    bool pass = true;
    pass &= shot("authoritative_map");

    // 出生点在广场中心 (16,16)。墙 x=34..36：墙 A 覆盖 y=8..23，
    // 墙 B 覆盖 y=36..65，缺口在 y=24..35。目标 (40,16) 在墙右侧，
    // 直线 y=16 必穿墙 A，权威 A* 只能绕到缺口再折回。
    Json move = Json::Object{};
    move["target_x"] = Json(40.0);
    move["target_y"] = Json(16.0);
    send_frame(*client, "move.request", move);

    fw::SessionMessage path_msg;
    const bool got_path = inbox.wait_for("move.path", std::chrono::seconds(5), &path_msg);
    if (got_path) world.apply_message(path_msg);
    std::printf("[path] 收到权威路径=%s 点数=%zu 状态=%s\n",
                got_path ? "是" : "否", world.path().waypoints.size(),
                world.path().status.c_str());
    if (!got_path || world.path().waypoints.size() < 4) pass = false;
    if (got_path) {
        std::printf("[path] 载荷点数=%zu 首个=(%.1f,%.1f) 末个=(%.1f,%.1f)\n",
                    path_msg.data.at("xs").as_array().size(),
                    world.path().waypoints.front().first,
                    world.path().waypoints.front().second,
                    world.path().waypoints.back().first,
                    world.path().waypoints.back().second);
    }
    // 把相机移到墙与目标之间的观察点 (27,20)：让出生点、砖墙、绕行缺口
    // 与目标在同一屏内可见（出生点视口只到 x≈32，看不到 x=34 的墙；
    // y 下移到 20 才能把绕墙缺口 y=24..35 纳入视口）。
    camera.follow(27.0, 20.0);
    pass &= shot("planned_astar_route");

    // 逐帧推进，途中跟拍角色绕墙过程。
    for (int i = 0; i < 4; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(550));
        feed(world, inbox, clock);
        const auto* entity = world.find_entity(world.local_player_id());
        if (entity != nullptr) camera.follow(entity->render_x, entity->render_y);
        char label[64] = {0};
        std::snprintf(label, sizeof(label), "walking_detour_%d", i + 1);
        pass &= shot(label);
    }

    // 等待抵达目标。
    for (int i = 0; i < 30; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        feed(world, inbox, clock);
        const auto* entity = world.find_entity(world.local_player_id());
        if (entity != nullptr && entity->authoritative_x >= 39.5) break;
        if (i % 5 == 4 && entity != nullptr) {
            std::printf("[walk] t=%dms 权威=(%.2f,%.2f) 渲染=(%.2f,%.2f)\n",
                        (i + 1) * 200, entity->authoritative_x, entity->authoritative_y,
                        entity->render_x, entity->render_y);
        }
    }
    {
        const auto* entity = world.find_entity(world.local_player_id());
        if (entity != nullptr) camera.follow(entity->render_x, entity->render_y);
    }
    pass &= shot("arrived_beyond_wall");
    const auto* end = world.find_entity(world.local_player_id());
    std::printf("[arrive] 权威坐标=(%.2f,%.2f) 期望=(40,16)\n",
                end != nullptr ? end->authoritative_x : -1.0,
                end != nullptr ? end->authoritative_y : -1.0);
    if (end == nullptr || end->authoritative_x < 39.5) pass = false;

    // 点击墙体：墙 A 位于 x=34..36, y=8..23，取墙内点 (35,15)，
    // 服务端必须拒绝，客户端显示明确错误。
    Json blocked = Json::Object{};
    blocked["target_x"] = Json(35.0);
    blocked["target_y"] = Json(15.0);
    send_frame(*client, "move.request", blocked);
    fw::SessionMessage error_msg;
    const bool got_error = inbox.wait_for("session.error", std::chrono::seconds(5), &error_msg);
    if (!got_error) {
        // 打印队列里实际收到的类型，避免把测试夹具问题误判为服务端缺陷。
        const auto pending = inbox.drain();
        std::printf("[blocked] 未收到错误，队列消息数=%zu", pending.size());
        for (const auto& m : pending) std::printf(" %s", m.type.c_str());
        std::printf("\n");
    }
    if (got_error) world.apply_message(error_msg);
    feed(world, inbox, clock);
    std::printf("[blocked] 墙体目标被拒绝=%s 错误=%s\n",
                got_error ? "是" : "否", world.ui().error_text.c_str());
    if (!got_error || world.ui().error_text.find("不可达") == std::string::npos) pass = false;
    pass &= shot("blocked_target_rejected");

    client->close();
    server.stop();
    runner.join();

    std::printf("\n=== 地图与权威 A* 可视化验收%s，共 %d 张截图 ===\n",
                pass ? "通过" : "失败", shot_index);
    return pass ? 0 : 3;
}
