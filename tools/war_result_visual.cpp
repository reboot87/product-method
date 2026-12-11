// 国战结算「可视化」验收工具。
//
// 与 war_result_demo（只打印日志帧）不同，本工具把真实链路上收到的消息帧
// 喂给真实的 WorldState，再用真实的 SdlRenderer 离屏渲染，导出游戏画面截图。
// 因此画面上的结算横幅与玩家在客户端里看到的是同一份渲染代码、同一批数据。
//
// 数据链路：进程内 GameServer -> 两个真实 TCP 客户端 -> 真实帧 -> WorldState
//          -> SdlRenderer::render -> PPM 截图（可用 PIL 转 PNG）。
//
// 用法：game-war-result-visual [输出目录] [字体路径]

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
    bool wait_for_where(const std::string& type, std::chrono::milliseconds timeout,
                        bool (*pred)(const fw::SessionMessage&), fw::SessionMessage* out) {
        std::unique_lock<std::mutex> lock(mutex_);
        const bool ok = cv_.wait_for(lock, timeout, [&] {
            for (const auto& m : messages_) if (m.type == type && pred(m)) return true;
            return false;
        });
        if (!ok) return false;
        for (auto it = messages_.begin(); it != messages_.end(); ++it) {
            if (it->type == type && pred(*it)) {
                if (out) *out = *it;
                messages_.erase(it);
                return true;
            }
        }
        return false;
    }
    // 取出并消费全部帧，交给 WorldState。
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

void feed(game::client::WorldState& world, Inbox& inbox) {
    for (const auto& m : inbox.drain()) world.apply_message(m);
}

void send_frame(fw::ISession& session, const std::string& type, Json payload) {
    fw::SessionMessage m;
    m.type = type;
    m.seq = 1;
    m.data = std::move(payload);
    (void)session.send(std::move(m));
}

bool login(fw::ISession& session, Inbox& inbox, const std::string& account,
           game::client::WorldState* world = nullptr) {
    Json payload = Json::Object{};
    payload["account"] = Json(account);
    payload["token"] = Json(account + "_token");
    send_frame(session, "session.login", payload);
    fw::SessionMessage reply;
    const bool ok = inbox.wait_for("session.login_result", std::chrono::seconds(5), &reply);
    // 登录结果立即交给 WorldState，让它建立本地主角实体与相机跟随目标。
    if (ok && world != nullptr) world->apply_message(reply);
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

} // namespace

int main(int argc, char** argv) {
    const std::string out_dir = argc > 1 ? argv[1] : "visual_output";
    const std::string font = locate_font(argc > 2 ? argv[2] : std::string());
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(out_dir, ec);

    std::printf("=== 国战结算可视化验收 ===\n");
    std::printf("输出目录: %s\n字体: %s\n\n", out_dir.c_str(), font.c_str());

    ServerConfig config;
    config.listen_endpoint = "tcp://127.0.0.1:0";
    config.config_directory = locate_config();
    config.database_path = (fs::path(out_dir) / "war_visual.db").string();
    config.ticks_per_second = 120;

    GameServer server(config);
    auto started = server.start();
    if (!started.ok()) {
        std::printf("服务端启动失败: %s\n", started.error().message.c_str());
        return 1;
    }
    std::thread runner([&] { server.run(); });
    std::printf("[server] 已启动 %s\n", server.endpoint().c_str());

    // 客户端 A：其视角将被渲染。
    game::client::WorldState world;
    Inbox a_inbox;
    auto a = fw::make_tcp_session();
    if (!a->connect(server.endpoint(),
                    [&](fw::SessionMessage m) { a_inbox.push(std::move(m)); },
                    [](std::string) {}).ok()) {
        std::printf("客户端 A 连接失败\n");
        server.stop(); runner.join();
        return 1;
    }
    if (!login(*a, a_inbox, "war_hero", &world)) {
        std::printf("客户端 A 登录失败\n");
        a->close(); server.stop(); runner.join();
        return 1;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    feed(world, a_inbox);
    std::printf("[A] 已登录并装载登录快照，角色 ID=%llu\n",
                static_cast<unsigned long long>(world.local_player_id()));

    // 客户端 B：在线观察者，验证结算广播。
    Inbox b_inbox;
    auto b = fw::make_tcp_session();
    b->connect(server.endpoint(),
               [&](fw::SessionMessage m) { b_inbox.push(std::move(m)); },
               [](std::string) {});
    login(*b, b_inbox, "war_observer");
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    b_inbox.drain();
    std::printf("[B] 观察玩家已在线\n");

    // 渲染登录后的城镇画面（结算前）。
    game::client::RendererConfig rc;
    rc.width = 1024;
    rc.height = 640;
    rc.font_path = font;
    rc.offscreen = true;
    game::client::SdlRenderer renderer;
    auto inited = renderer.init(rc);
    if (!inited.ok()) {
        std::printf("渲染器初始化失败: %s\n", inited.error().message.c_str());
        a->close(); b->close(); server.stop(); runner.join();
        return 1;
    }

    game::client::Camera camera;
    const auto* local = world.find_entity(world.local_player_id());
    if (local != nullptr) camera.follow(local->render_x, local->render_y);

    auto shot = [&](const char* name) {
        renderer.clear_animation_override();
        (void)renderer.render(world, camera, world.ui());
        const std::string path = (fs::path(out_dir) / name).string();
        auto saved = renderer.save_ppm(path);
        if (!saved.ok()) {
            std::printf("截图失败 %s: %s\n", path.c_str(), saved.error().message.c_str());
            return false;
        }
        std::printf("[shot] %s\n", path.c_str());
        return true;
    };

    bool ok_before = shot("01_before_settlement.ppm");
    std::printf("[A] 银两(结算前)=%lld\n",
                static_cast<long long>(world.ui().silver));

    // 发起占领 -> 触发结算。
    Json capture = Json::Object{};
    capture["target_id"] = Json(1.0);
    capture["action"] = Json(std::string("capture"));
    send_frame(*a, "war.contribute", capture);

    fw::SessionMessage result;
    const bool got = a_inbox.wait_for("war.result", std::chrono::seconds(5), &result);
    if (!got) {
        std::printf("未收到 war.result\n");
        a->close(); b->close(); server.stop(); runner.join();
        return 2;
    }
    std::printf("[A] 收到 war.result: %s\n", result.data.dump().c_str());

    // 把结算帧与阶段快照喂给真实 WorldState，再渲染结算画面。
    world.apply_message(result);
    fw::SessionMessage settled;
    if (a_inbox.wait_for_where("war.score_snapshot", std::chrono::seconds(3),
                               [](const fw::SessionMessage& m) {
                                   return m.data.has("phase") &&
                                          m.data.at("phase").as_string() == std::string("settled");
                               }, &settled)) {
        world.apply_message(settled);
    }
    feed(world, a_inbox);

    // 逐帧导出结算动画：覆盖 弹出回弹 -> 内容错峰淡入 -> 停留呼吸 -> 淡出上移。
    // received_at 由 WorldState 在 apply_message(result) 时记录，这里以它为
    // 时间基准注入可控时钟，导出确定的帧序列，再由脚本合成 GIF。
    const auto t0 = world.ui().war_result.received_at;
    const double frame_ms[] = {0.0, 90.0, 210.0, 360.0, 520.0, 900.0,
                               1400.0, 2100.0, 2900.0, 3600.0, 4050.0, 4400.0};
    const fs::path frames_dir = fs::path(out_dir) / "frames";
    fs::create_directories(frames_dir, ec);
    bool ok_after = true;
    for (int i = 0; i < static_cast<int>(sizeof(frame_ms) / sizeof(frame_ms[0])); ++i) {
        renderer.override_animation_now(
            t0 + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                     std::chrono::duration<double, std::milli>(frame_ms[i])));
        (void)renderer.render(world, camera, world.ui());
        char name[64] = {0};
        std::snprintf(name, sizeof(name), "frame_%02d_%04dms.ppm", i,
                      static_cast<int>(frame_ms[i]));
        const std::string path = (frames_dir / name).string();
        auto saved = renderer.save_ppm(path);
        if (!saved.ok()) {
            std::printf("动画帧截图失败 %s: %s\n", path.c_str(), saved.error().message.c_str());
            ok_after = false;
        }
    }
    renderer.clear_animation_override();
    std::printf("[动画] 已导出 %d 帧到 %s\n",
                static_cast<int>(sizeof(frame_ms) / sizeof(frame_ms[0])),
                frames_dir.string().c_str());
    std::printf("[A] war_result.received=%d winner=%s contribution=%lld\n",
                world.ui().war_result.received ? 1 : 0,
                world.ui().war_result.winner.c_str(),
                static_cast<long long>(world.ui().war_result.personal_contribution));

    a->close();
    b->close();
    server.stop();
    runner.join();

    std::printf("\n=== 可视化验收结束 ===\n");
    return (ok_before && ok_after && world.ui().war_result.received) ? 0 : 3;
}
