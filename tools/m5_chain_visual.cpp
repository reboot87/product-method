// M5 整条验收链的「可视化」工具。
//
// 真实链路：进程内 GameServer + 真实 TCP 客户端 + 真实帧 -> WorldState
//         -> 真实 SdlRenderer 离屏渲染 -> PPM 截图。
// 跑通链路：登录 -> 看见怪物 -> 靠近 -> 施法击杀 -> 掉落 -> 拾取 ->
//         -> 升星 -> 接取/提交任务 -> 重登不丢（存档校验）。
// 每个阶段的截图都来自与玩家客户端相同的渲染代码与服务端消息。
//
// 用法：game-m5-chain-visual [输出目录] [字体路径]

#include <algorithm>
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

void feed(game::client::WorldState& world, Inbox& inbox) {
    for (const auto& m : inbox.drain()) world.apply_message(m);
}

bool login(fw::ISession& session, Inbox& inbox, const std::string& account,
           game::client::WorldState* world) {
    Json payload = Json::Object{};
    payload["account"] = Json(account);
    payload["token"] = Json(account + "_token");
    send_frame(session, "session.login", payload);
    fw::SessionMessage reply;
    const bool ok = inbox.wait_for("session.login_result", std::chrono::seconds(6), &reply);
    if (ok && world != nullptr) world->apply_message(reply);
    // 装载登录快照（背包/任务/国战/实体）。
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    if (world != nullptr) feed(*world, inbox);
    return ok;
}

std::string locate_config() {
    namespace fs = std::filesystem;
    fs::path cur = fs::current_path();
    for (int i = 0; i < 6; ++i) {
        fs::path candidate = cur / "config" / "game";
        if (fs::exists(candidate / "classes.json")) return candidate.string();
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
    return preferred.string();
}

// 在实体快照中找模板 1001（灰狼，12HP，一击可杀）及其坐标。
bool first_young_wolf(const game::client::WorldState& world,
                      std::uint64_t* id, double* x, double* y) {
    for (const auto& entity : world.world_entities()) {
        if (entity.kind == 1 && entity.template_id == 1001U) {
            *id = entity.id;
            *x = entity.render_x;
            *y = entity.render_y;
            return true;
        }
    }
    return false;
}

} // namespace

int main(int argc, char** argv) {
    const std::string out_dir = argc > 1 ? argv[1] : "m5_output";
    const std::string font = locate_font(argc > 2 ? argv[2] : std::string());
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(out_dir, ec);

    std::printf("=== M5 整条链可视化验收 ===\n输出: %s\n字体: %s\n\n",
                out_dir.c_str(), font.c_str());

    ServerConfig config;
    config.listen_endpoint = "tcp://127.0.0.1:0";
    config.config_directory = locate_config();
    config.database_path = (fs::path(out_dir) / "m5_chain.db").string();
    config.ticks_per_second = 120;
    GameServer server(config);
    auto started = server.start();
    if (!started.ok()) {
        std::printf("服务端启动失败: %s\n", started.error().message.c_str());
        return 1;
    }
    std::thread runner([&] { server.run(); });
    std::printf("[server] 启动于 %s\n", server.endpoint().c_str());

    game::client::WorldState world;
    Inbox inbox;
    auto client = fw::make_tcp_session();
    if (!client->connect(server.endpoint(),
                         [&](fw::SessionMessage m) { inbox.push(std::move(m)); },
                         [](std::string) {}).ok()) {
        std::printf("客户端连接失败\n");
        server.stop(); runner.join();
        return 1;
    }
    const std::string account = "m5_hero";
    if (!login(*client, inbox, account, &world)) {
        std::printf("登录失败\n");
        client->close(); server.stop(); runner.join();
        return 1;
    }
    std::printf("[login] 角色=%llu 等级=%u 银两=%lld\n",
                static_cast<unsigned long long>(world.local_player_id()),
                world.ui().level, static_cast<long long>(world.ui().silver));

    // 渲染器与相机。
    game::client::RendererConfig rc;
    rc.width = 1024;
    rc.height = 640;
    rc.font_path = font;
    rc.offscreen = true;
    game::client::SdlRenderer renderer;
    auto inited = renderer.init(rc);
    if (!inited.ok()) {
        std::printf("渲染器初始化失败: %s\n", inited.error().message.c_str());
        client->close(); server.stop(); runner.join();
        return 1;
    }
    game::client::Camera camera;
    const auto* local = world.find_entity(world.local_player_id());
    if (local != nullptr) camera.follow(local->render_x, local->render_y);

    int shot_index = 0;
    auto shot = [&](const char* label) {
        renderer.clear_animation_override();
        feed(world, inbox);
        (void)renderer.render(world, camera, world.ui());
        char name[128] = {0};
        std::snprintf(name, sizeof(name), "%02d_%s.ppm", ++shot_index, label);
        const std::string path = (fs::path(out_dir) / name).string();
        auto saved = renderer.save_ppm(path);
        if (!saved.ok()) {
            std::printf("截图失败 %s: %s\n", path.c_str(), saved.error().message.c_str());
            return false;
        }
        std::printf("[shot] %s | 等级=%u 经验=%lld 银两=%lld 背包=%zu 怪物/掉落=%zu\n",
                    name, world.ui().level,
                    static_cast<long long>(world.ui().experience),
                    static_cast<long long>(world.ui().silver),
                    world.ui().inventory_items.size(),
                    world.world_entities().size());
        return true;
    };

    bool ok = true;
    ok &= shot("login_with_monsters");

    // 接取任务 1（击杀 5 只灰狼）。
    Json accept = Json::Object{};
    accept["quest_id"] = Json(1.0);
    send_frame(*client, "quest.accept_request", accept);
    fw::SessionMessage quest_progress;
    const bool accepted = inbox.wait_for("quest.progress", std::chrono::seconds(5),
                                         &quest_progress);
    if (accepted) world.apply_message(quest_progress);
    std::printf("[quest] 接取任务: %s\n", accepted ? "成功" : "未确认");
    feed(world, inbox);
    ok &= shot("quest_accepted");

    // 找灰狼（模板 1001），走到它身边再施法；怪物 AI 会追击，需按冷却多次施法。
    std::uint64_t monster_id = 0;
    double mx = 0.0, my = 0.0;
    if (!first_young_wolf(world, &monster_id, &mx, &my)) {
        std::printf("未发现灰狼，M5 链无法继续\n");
        client->close(); server.stop(); runner.join();
        return 2;
    }
    std::printf("[monster] 灰狼实体=%llu 坐标=(%.0f,%.0f)\n",
                static_cast<unsigned long long>(monster_id), mx, my);

    // 移动到灰狼所在格附近（曼哈顿距离 <= 1）。
    Json move = Json::Object{};
    move["target_x"] = Json(mx);
    move["target_y"] = Json(my);
    send_frame(*client, "move.request", move);
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    feed(world, inbox);

    // 施法击杀：战士 101 烈焰斩 range=1 / cooldown=3000ms。
    // 追踪当前灰狼实体（怪物会移动/重生换 ID），每轮等待冷却。
    int kills = 0;
    int pickup_item_id = 0;
    for (int attempt = 0; attempt < 20 && kills < 5; ++attempt) {
        feed(world, inbox);
        if (!first_young_wolf(world, &monster_id, &mx, &my)) {
            // 灰狼暂时全部死亡，等待重生（约 2.5s）。
            std::this_thread::sleep_for(std::chrono::milliseconds(600));
            continue;
        }
        Json cast = Json::Object{};
        cast["skill_id"] = Json(101.0);
        cast["target_entity_id"] = Json(static_cast<double>(monster_id));
        send_frame(*client, "combat.cast_request", cast);
        fw::SessionMessage cast_result;
        inbox.wait_for("combat.cast_result", std::chrono::seconds(2), &cast_result);
        if (cast_result.data.has("accepted") && cast_result.data.at("accepted").is_bool() &&
            cast_result.data.at("accepted").as_bool()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            // 击杀奖励消息是击杀的权威信号。
            fw::SessionMessage reward;
            if (inbox.wait_for("combat.kill_reward", std::chrono::seconds(2), &reward)) {
                // 奖励帧同时喂给 WorldState，让画面实时反映等级/银两变化。
                world.apply_message(reward);
                ++kills;
                std::printf("[combat] 第 %d 次击杀，经验=%lld 银两=%lld 等级=%lld\n",
                            kills,
                            static_cast<long long>(reward.data.at("experience").as_double()),
                            static_cast<long long>(reward.data.at("silver").as_double()),
                            static_cast<long long>(reward.data.at("level").as_double()));
            }
        }
        feed(world, inbox);
        // 让角色继续靠近（怪物 AI 会追击，同时我方目标点保持在狼群附近）。
        Json chase = Json::Object{};
        chase["target_x"] = Json(mx);
        chase["target_y"] = Json(my);
        send_frame(*client, "move.request", chase);
        // 等待技能冷却（3000ms）+ 少量余量。
        std::this_thread::sleep_for(std::chrono::milliseconds(3100));
    }
    feed(world, inbox);
    ok &= shot("monster_killed_with_drop");
    std::printf("[combat] 累计击杀=%d（任务需 5）\n", kills);

    // 拾取第一个掉落：走到掉落坐标（拾取半径 2），失败则重试若干次。
    // 掉落坐标来自权威 entity.snapshot；用服务端回包而非本地断言确认成功。
    for (int pickup_attempt = 0; pickup_attempt < 8 && pickup_item_id == 0; ++pickup_attempt) {
        feed(world, inbox);
        std::uint64_t drop_id = 0;
        double drop_x = 0.0, drop_y = 0.0;
        for (const auto& e : world.world_entities()) {
            if (e.kind == 2) {
                drop_id = e.id;
                drop_x = e.render_x;
                drop_y = e.render_y;
                break;
            }
        }
        if (drop_id == 0) break;
        Json move_drop = Json::Object{};
        move_drop["target_x"] = Json(drop_x);
        move_drop["target_y"] = Json(drop_y);
        send_frame(*client, "move.request", move_drop);
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        feed(world, inbox);

        Json pickup = Json::Object{};
        pickup["entity_id"] = Json(static_cast<double>(drop_id));
        send_frame(*client, "item.pickup_request", pickup);
        fw::SessionMessage picked;
        const bool got_pick = inbox.wait_for("item.pickup_result",
                                             std::chrono::seconds(3), &picked);
        fw::SessionMessage inv;
        const bool got_inv = inbox.wait_for("item.inventory_snapshot",
                                            std::chrono::seconds(2), &inv);
        if (got_pick) world.apply_message(picked);
        if (got_inv) world.apply_message(inv);
        if (got_inv && inv.data.has("item_ids") && inv.data.at("item_ids").is_array() &&
            !inv.data.at("item_ids").as_array().empty()) {
            pickup_item_id = static_cast<int>(inv.data.at("item_ids").as_array().front().as_uint());
            std::printf("[pickup] 拾取实体=%llu，获得 item_id=%d\n",
                        static_cast<unsigned long long>(drop_id), pickup_item_id);
        }
    }
    feed(world, inbox);
    ok &= shot("item_picked_up");
    std::printf("[pickup] 背包物品=%zu 首个 item_id=%d\n",
                world.ui().inventory_items.size(), pickup_item_id);
    if (pickup_item_id == 0) {
        std::printf("[pickup] 未拾取到掉落，链路失败\n");
        ok = false;
    }

    // 升星：起始 1→2 消耗 10 银两，击杀 5 只灰狼（每只 5 银两）足够。
    if (pickup_item_id != 0) {
        Json upgrade = Json::Object{};
        upgrade["item_id"] = Json(static_cast<double>(pickup_item_id));
        upgrade["target_star"] = Json(2.0);
        send_frame(*client, "item.upgrade_request", upgrade);
        fw::SessionMessage up_result;
        if (inbox.wait_for("item.upgrade_result", std::chrono::seconds(3), &up_result)) {
            world.apply_message(up_result);
            const bool upgraded = up_result.data.has("upgraded") &&
                                  up_result.data.at("upgraded").is_bool() &&
                                  up_result.data.at("upgraded").as_bool();
            std::printf("[upgrade] %s\n", upgraded ? "升星成功" : "升星未成功（银两不足）");
        } else {
            std::printf("[upgrade] 服务端拒绝（多为银两不足）\n");
        }
    }
    feed(world, inbox);
    ok &= shot("after_upgrade_attempt");

    // 提交任务：先确认任务进度已到 5/5（以客户端收到的 quest.progress 为准）。
    // 不足则继续击杀灰狼补齐，避免依赖固定时长造成偶发失败。
    auto quest_progress_value = [&]() -> int {
        for (const auto& q : world.ui().quests) {
            if (q.quest_id == 1U) return static_cast<int>(q.current);
        }
        return -1;
    };
    int extra_kills = 0;
    while (quest_progress_value() < 5 && extra_kills < 12) {
        feed(world, inbox);
        std::uint64_t target = 0;
        double tx = 0.0, ty = 0.0;
        if (!first_young_wolf(world, &target, &tx, &ty)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }
        Json chase = Json::Object{};
        chase["target_x"] = Json(tx);
        chase["target_y"] = Json(ty);
        send_frame(*client, "move.request", chase);
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        Json cast = Json::Object{};
        cast["skill_id"] = Json(101.0);
        cast["target_entity_id"] = Json(static_cast<double>(target));
        send_frame(*client, "combat.cast_request", cast);
        fw::SessionMessage cr, reward;
        inbox.wait_for("combat.cast_result", std::chrono::seconds(2), &cr);
        if (inbox.wait_for("combat.kill_reward", std::chrono::seconds(2), &reward)) {
            world.apply_message(reward);
            ++extra_kills;
        }
        feed(world, inbox);
        std::this_thread::sleep_for(std::chrono::milliseconds(3100));
    }
    std::printf("[quest] 进度=%d/5，补杀=%d\n", quest_progress_value(), extra_kills);

    Json submit = Json::Object{};
    submit["quest_id"] = Json(1.0);
    send_frame(*client, "quest.submit_request", submit);
    fw::SessionMessage completed;
    const bool quest_done = inbox.wait_for("quest.complete", std::chrono::seconds(4), &completed);
    if (quest_done) world.apply_message(completed);
    std::printf("[quest] 提交: %s\n", quest_done ? "完成" : "未完成");
    if (!quest_done) ok = false;  // 如实判定失败，不伪造通过。
    feed(world, inbox);
    ok &= shot("after_quest_submit");

    const std::uint64_t level_before = world.ui().level;
    const std::int64_t silver_before = world.ui().silver;
    const std::size_t inventory_before = world.ui().inventory_items.size();

    // 重登：关闭会话后用同一账号重新登录，验证存档恢复。
    client->close();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    Inbox inbox2;
    auto client2 = fw::make_tcp_session();
    game::client::WorldState world2;
    const bool reconnected = client2->connect(server.endpoint(),
        [&](fw::SessionMessage m) { inbox2.push(std::move(m)); },
        [](std::string) {}).ok() && login(*client2, inbox2, account, &world2);
    if (!reconnected) {
        std::printf("[relogin] 重连失败\n");
        ok = false;
    } else {
        std::printf("[relogin] 等级=%u 经验=%lld 银两=%lld 背包=%zu\n",
                    world2.ui().level, static_cast<long long>(world2.ui().experience),
                    static_cast<long long>(world2.ui().silver),
                    world2.ui().inventory_items.size());
        // 用 world2 视角再截一张，证明重登后画面由持久化数据恢复。
        feed(world2, inbox2);
        const auto* local2 = world2.find_entity(world2.local_player_id());
        if (local2 != nullptr) camera.follow(local2->render_x, local2->render_y);
        renderer.clear_animation_override();
        (void)renderer.render(world2, camera, world2.ui());
        const std::string path = (fs::path(out_dir) / "99_relogin_restored.ppm").string();
        auto saved = renderer.save_ppm(path);
        if (saved.ok()) {
            ++shot_index;
            std::printf("[shot] 99_relogin_restored.ppm\n");
        }
        if (world2.ui().level < level_before || world2.ui().silver < silver_before ||
            world2.ui().inventory_items.size() < inventory_before) {
            std::printf("[relogin] 存档回退：重登后状态低于下线前\n");
            ok = false;
        }
    }
    client2->close();

    server.stop();
    runner.join();

    std::printf("\n=== M5 链验收%s，共 %d 张截图 ===\n", ok ? "通过" : "失败", shot_index);
    return ok ? 0 : 3;
}
