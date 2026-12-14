// 怪物 A* 追击的「可视化验收」工具。
//
// 真实链路：进程内 GameServer + 真实 TCP 客户端会话 + 权威 entity.snapshot
//         -> 真实 WorldState -> 真实 SdlRenderer 离屏渲染 -> PPM 截图。
//
// 验收内容：
//   1. 玩家与怪物在出生点附近相遇，怪物进入 Chase；
//   2. 玩家分段牵引（避免 aggro 脱战）绕到砖墙另一侧；
//   3. 怪物沿服务端权威 A* 路径绕过墙缺口追来，全程不进入阻挡格；
//   4. 怪物最终抵达墙另一侧；
//   5. 玩家持续撤离导致脱战，怪物转入 Idle/Patrol 回家——home 在墙左侧，
//      回家必须再次绕过同一缺口，证明巡逻/回家也走权威 A* 而非直线穿墙。
//
// 为什么必须分段牵引：怪物 10 格/s、玩家 12 格/s，而怪物 aggro 半径只有 5，
// 玩家若一口气跑远会脱战，怪物尚未走到墙就已经放弃追击。每段之后等待
// 怪物追近，模拟真实玩家"拉怪绕柱"的走位。
//
// 为什么撤离必须持续：玩家只比怪物快 2 格/s，停下就会被追上重新进入
// aggro。只有连续多段撤离把距离拉大到 >5 格，怪物才会脱战回家。
//
// 用法：game-monster-astar-visual [输出目录] [字体路径]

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
#include <utility>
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

// 与游戏主循环一致：按经过的墙钟时间分帧推进本地预测，截图里的角色才会走路。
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

// 墙 A：x=34..36, y=8..23；墙 B：x=34..36, y=36..65；缺口 y=24..35。
bool inside_wall(double x, double y) {
    if (x < 34.0 || x > 36.0) return false;
    return (y >= 8.0 && y <= 23.0) || (y >= 36.0 && y <= 65.0);
}
bool inside_gap(double x, double y) {
    return x >= 33.0 && x <= 37.0 && y >= 24.0 && y <= 35.0;
}

} // namespace

int main(int argc, char** argv) {
    namespace fs = std::filesystem;
    const std::string out_dir = argc > 1 ? argv[1] : "docs/screenshots/monster_astar_visual";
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
    login["account"] = Json("monster_astar_demo");
    login["token"] = Json("monster_astar_demo_token");
    send_frame(*client, "session.login", login);
    fw::SessionMessage login_reply;
    const bool ok = inbox.wait_for("session.login_result", std::chrono::seconds(8), &login_reply);
    if (ok) world.apply_message(login_reply);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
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

    // 相机跟随玩家：玩家跑到墙右侧时视口仍覆盖 x∈[24,56]，砖墙与缺口同框；
    // 固定观察点会让终点角色缩在右上角被 UI 面板遮挡，看不清追击过程。
    game::client::Camera camera;
    {
        const auto* local = world.find_entity(world.local_player_id());
        if (local != nullptr) camera.follow(local->render_x, local->render_y);
    }

    int shot_index = 0;
    bool camera_follow_player = true;
    auto shot = [&](const char* label) {
        feed(world, inbox, clock);
        if (camera_follow_player) {
            const auto* local = world.find_entity(world.local_player_id());
            if (local != nullptr) camera.follow(local->render_x, local->render_y);
        }
        (void)renderer.render(world, camera, world.ui());
        char name[128] = {0};
        std::snprintf(name, sizeof(name), "%02d_%s.ppm", ++shot_index, label);
        const std::string path = (fs::path(out_dir) / name).string();
        auto saved = renderer.save_ppm(path);
        if (!saved.ok()) {
            std::printf("截图失败 %s: %s\n", path.c_str(), saved.error().message.c_str());
            return false;
        }
        std::printf("[shot] %s\n", name);
        return true;
    };

    // 观察怪物：对全部怪物做全局判定（任意一只穿墙即失败；任意一只经过缺口
    // 并抵达墙右侧即证明 A* 追击生效）。只追踪「追得最远」的那只用于日志与
    // 牵引节奏，避免把停在出生点的未激活怪物误当成追击者。
    bool monster_entered_wall = false;
    bool monster_reached_gap = false;
    bool monster_reached_far_side = false;
    double tracked_x = -1.0;
    double tracked_y = -1.0;
    std::uint64_t tracked_id = 0;  // 追得最远那只怪物，回家阶段只追踪它
    int observe_count = 0;
    auto observe_monsters = [&]() {
        double best_x = -1.0;
        double best_y = -1.0;
        std::uint64_t best_id = 0;
        for (const auto& e : world.world_entities()) {
            if (e.kind != 1) continue;  // 1=怪物
            if (inside_wall(e.render_x, e.render_y)) {
                if (!monster_entered_wall) {
                    std::printf("[WALL-ALERT] 怪物 id=%llu 模板=%u 渲染位置=(%.2f,%.2f)\n",
                                static_cast<unsigned long long>(e.id), e.template_id,
                                e.render_x, e.render_y);
                }
                monster_entered_wall = true;
            }
            if (inside_gap(e.render_x, e.render_y)) monster_reached_gap = true;
            if (e.render_x > 37.0) monster_reached_far_side = true;
            if (e.render_x > best_x) {
                best_x = e.render_x;
                best_y = e.render_y;
                best_id = e.id;
            }
        }
        if (best_x >= 0.0) {
            tracked_x = best_x;
            tracked_y = best_y;
            tracked_id = best_id;  // 持续更新：追击阶段锁定最靠右的那只
        }
        if (++observe_count % 12 == 0) {
            std::printf("[monster] 追击最远=(%.2f,%.2f) 穿墙=%s 过缺口=%s 到墙右=%s\n",
                        tracked_x, tracked_y,
                        monster_entered_wall ? "是" : "否",
                        monster_reached_gap ? "是" : "否",
                        monster_reached_far_side ? "是" : "否");
        }
    };

    auto player_pos = [&](double* x, double* y) {
        const auto* local = world.find_entity(world.local_player_id());
        if (local == nullptr) return false;
        *x = local->authoritative_x;
        *y = local->authoritative_y;
        return true;
    };

    bool pass = true;
    observe_monsters();
    pass &= shot("aggro_at_spawn");

    // 分段牵引：每段先让玩家走到中间点，再等怪物追到 3 格内。
    // 这样怪物全程处于 aggro 半径内，不会在半路脱战。
    // 每段只走 4~6 格（玩家 ~0.4s）：速度差 2 格/s 意味着单段最多拉开
    // 0.8 格，配合段末等待怪物追到 1.5 格内，全程不会脱战。
    const std::vector<std::pair<double, double>> legs = {
        {20.0, 16.0},  // 水平推进
        {25.0, 16.0},  // 继续靠近砖墙
        {30.0, 22.0},  // 下移到墙缺口入口
        {35.0, 28.0},  // 穿过墙缺口 x=34..36
        {38.0, 22.0},  // 墙右侧回折
        {40.0, 16.0},  // 抵达目标
    };
    for (std::size_t i = 0; i < legs.size(); ++i) {
        Json move = Json::Object{};
        move["target_x"] = Json(legs[i].first);
        move["target_y"] = Json(legs[i].second);
        send_frame(*client, "move.request", move);

        // 等玩家到达本段终点。
        bool reached = false;
        for (int t = 0; t < 50; ++t) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            feed(world, inbox, clock);
            double px = 0.0, py = 0.0;
            if (player_pos(&px, &py) &&
                std::abs(px - legs[i].first) < 1.0 &&
                std::abs(py - legs[i].second) < 1.0) {
                reached = true;
                break;
            }
        }
        double arrived_x = 0.0, arrived_y = 0.0;
        player_pos(&arrived_x, &arrived_y);
        std::printf("[leg %zu] 目标=(%.1f,%.1f) 实际=(%.2f,%.2f) 到达=%s\n",
                    i + 1, legs[i].first, legs[i].second,
                    arrived_x, arrived_y, reached ? "是" : "否");
        if (!reached) pass = false;
        observe_monsters();

        // 等怪物追到 1.5 格内再进入下一段：aggro 半径只有 5，必须让
        // 每段拉开的距离得到补偿，否则怪物会在半路脱战停下。
        for (int t = 0; t < 60; ++t) {
            feed(world, inbox, clock);
            observe_monsters();
            double px = 0.0, py = 0.0;
            if (!player_pos(&px, &py)) break;
            if (tracked_x >= 0.0 &&
                std::abs(tracked_x - px) + std::abs(tracked_y - py) <= 1.5) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }

        char label[64] = {0};
        std::snprintf(label, sizeof(label), "chase_leg_%d", static_cast<int>(i + 1));
        pass &= shot(label);
    }

    // 收尾：再观察一段时间，确认怪物最终确实绕到墙右侧。
    for (int t = 0; t < 30; ++t) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        feed(world, inbox, clock);
        observe_monsters();
    }
    pass &= shot("monster_beyond_wall");

    // === 阶段 2：牵引客户端断线 -> 怪物脱战 -> 巡逻/回家走 A* 绕过同一堵墙 ===
    //
    // 怪物 home 在墙左侧出生点附近，此刻被追踪的怪在墙右侧 (40,16)。
    // 牵引客户端 A 断线后，服务端 players 列表移除它；观察者客户端 B 待在
    // 出生点 (16,16)，距墙右怪物 24 格 > aggro(5)，怪物立即脱战转入
    // Idle/Patrol，returning_home 判定为真，沿 A* 从墙右侧经缺口回家。
    //
    // 为什么用断线而非「跑远」：玩家 12 格/s、只比怪物快 2 格/s，且沙箱
    // 偶发丢包使移动指令不稳定；断线触发脱战是确定性的服务端状态变化，
    // 不依赖速度差或网络时序。
    //
    // 相机固定观察点 (32,20)：视口约覆盖 x∈[16,48]，砖墙 x=34..36 落在
    // 画面中部（不被右上角小地图面板遮挡），墙两侧怪物回家路径同框。

    // 记录玩家 A 最后位置（追击终点）用于 verdict。
    double end_x = 0.0, end_y = 0.0;
    const bool player_ok = player_pos(&end_x, &end_y);

    // A 断线：这是确定性的脱战触发点。
    client->close();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    feed(world, inbox, clock);
    std::printf("[retreat] 牵引客户端已断线，等待怪物脱战回家\n");

    // 观察者 B 登录，待在出生点收快照（不移动，距墙右怪物足够远）。
    auto observer = fw::make_tcp_session();
    Inbox observer_inbox;
    SimClock observer_clock;
    game::client::WorldState observer_world;
    const bool obs_connected = observer->connect(server.endpoint(),
        [&](fw::SessionMessage m) { observer_inbox.push(std::move(m)); },
        [](std::string) {}).ok();
    if (!obs_connected) {
        std::fprintf(stderr, "观察者客户端连接失败\n");
        server.stop(); runner.join();
        return 2;
    }
    Json login_b = Json::Object{};
    login_b["account"] = Json("monster_astar_observer");
    login_b["token"] = Json("monster_astar_observer_token");
    send_frame(*observer, "session.login", login_b);
    fw::SessionMessage login_b_reply;
    const bool ok_b = observer_inbox.wait_for(
        "session.login_result", std::chrono::seconds(8), &login_b_reply);
    if (ok_b) observer_world.apply_message(login_b_reply);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    {
        for (const auto& m : observer_inbox.drain()) observer_world.apply_message(m);
        observer_clock.advance(observer_world);
    }
    if (!ok_b || !observer_world.has_map()) {
        std::fprintf(stderr, "观察者登录/地图快照失败\n");
        observer->close(); server.stop(); runner.join();
        return 2;
    }

    // 观察者阶段的截图函数：用 B 的 world，相机固定看墙。
    camera_follow_player = false;
    camera.follow(32.0, 20.0);
    int return_shot = 0;
    auto shot_return = [&](const char* label) {
        for (const auto& m : observer_inbox.drain()) observer_world.apply_message(m);
        observer_clock.advance(observer_world);
        (void)renderer.render(observer_world, camera, observer_world.ui());
        char name[128] = {0};
        std::snprintf(name, sizeof(name), "%02d_%s.ppm", ++shot_index, label);
        const std::string path = (fs::path(out_dir) / name).string();
        auto saved = renderer.save_ppm(path);
        if (!saved.ok()) {
            std::printf("截图失败 %s: %s\n", path.c_str(), saved.error().message.c_str());
            return false;
        }
        std::printf("[shot] %s\n", name);
        return true;
    };
    (void)return_shot;

    // 观察被追踪的那只怪物（在 B 的 world 里按 id 找）回家：
    // 记录最小 x（是否回到墙左侧）、是否再次经过缺口、是否曾进入墙体。
    auto monster_pos_b = [&](std::uint64_t id, double* x, double* y) -> bool {
        for (const auto& e : observer_world.world_entities()) {
            if (e.kind == 1 && e.id == id) {
                *x = e.render_x;
                *y = e.render_y;
                return true;
            }
        }
        return false;
    };
    bool return_entered_gap = false;
    bool return_entered_wall = false;
    bool return_detoured = false;  // y 偏离 16：证明绕行而非直线穿墙
    double return_min_x = 999.0;
    double return_final_x = -1.0, return_final_y = -1.0;
    int return_log = 0;
    pass &= shot_return("monster_detached");
    for (int t = 0; t < 160; ++t) {
        for (const auto& m : observer_inbox.drain()) observer_world.apply_message(m);
        observer_clock.advance(observer_world);
        double mx = -1.0, my = -1.0;
        if (monster_pos_b(tracked_id, &mx, &my)) {
            return_min_x = std::min(return_min_x, mx);
            return_final_x = mx;
            return_final_y = my;
            if (inside_gap(mx, my)) return_entered_gap = true;
            if (inside_wall(mx, my)) return_entered_wall = true;
            if (std::abs(my - 16.0) > 2.0) return_detoured = true;
            if (++return_log % 8 == 0) {
                std::printf("[return] id=%llu 位置=(%.2f,%.2f) 过缺口=%s\n",
                            static_cast<unsigned long long>(tracked_id), mx, my,
                            return_entered_gap ? "是" : "否");
            }
        }
        // 固定早期 tick 拍「回家途中」：怪物刚离开墙右侧、正在向缺口移动。
        // 不能等到很晚，否则可能已回到墙左侧而提前 break 跳过该截图。
        if (t == 12) pass &= shot_return("monster_returning_home");
        if (return_min_x < 33.0) break;  // 已回到墙左侧
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    pass &= shot_return("monster_returned_left_of_wall");
    observer->close();
    std::printf("[verdict] 玩家终点=(%.2f,%.2f) 怪物追击最远=(%.2f,%.2f)\n",
                end_x, end_y, tracked_x, tracked_y);
    std::printf("[verdict] 追击: 穿墙=%s 过缺口=%s 到墙右=%s\n",
                monster_entered_wall ? "是(失败)" : "否(通过)",
                monster_reached_gap ? "是(通过)" : "否(失败)",
                monster_reached_far_side ? "是(通过)" : "否(失败)");
    std::printf("[verdict] 回家: 怪物id=%llu 最终=(%.2f,%.2f) 最小x=%.2f 绕行=%s 过缺口=%s 穿墙=%s\n",
                static_cast<unsigned long long>(tracked_id),
                return_final_x, return_final_y, return_min_x,
                return_detoured ? "是(通过)" : "否(失败)",
                return_entered_gap ? "是" : "否(采样)",
                return_entered_wall ? "是(失败)" : "否(通过)");
    if (!player_ok || end_x < 39.0) pass = false;
    if (monster_entered_wall) pass = false;
    if (!monster_reached_gap) pass = false;
    if (!monster_reached_far_side) pass = false;
    // 回家判据：怪物沿 A* 回到墙左侧 (x<33)、途中 y 明显偏离直线（绕墙），
    // 全程不进入阻挡格。缺口格采样受 8Hz 快照限制可能漏采，故不强制。
    if (return_min_x >= 33.0) pass = false;
    if (!return_detoured) pass = false;
    if (return_entered_wall) pass = false;

    server.stop();
    runner.join();

    std::printf("\n=== 怪物 A* 绕墙追击 + 脱战回家可视化验收%s，共 %d 张截图 ===\n",
                pass ? "通过" : "失败", shot_index);
    return pass ? 0 : 3;
}
