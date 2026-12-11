// 国战结算链路演示工具。
//
// 真实启动 GameServer + 两个 TCP 客户端，打印每一步收发的消息帧，
// 直观展示：握手 -> 登录 -> 登录快照 -> 占领触发结算 -> war.result 广播
//          -> 重登后奖励银两已落库。
//
// 用法：game-war-result-demo [数据库路径]，默认落库到临时文件。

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
    // 等待指定类型且满足谓词（登录快照可能已先到一条 0 分快照）。
    bool wait_for_where(const std::string& type, std::chrono::milliseconds timeout,
                        bool (*pred)(const fw::SessionMessage&), fw::SessionMessage* out) {
        std::unique_lock<std::mutex> lock(mutex_);
        const bool ok = cv_.wait_for(lock, timeout, [&] {
            for (const auto& m : messages_) {
                if (m.type == type && pred(m)) return true;
            }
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

void print_frame(const char* who, const fw::SessionMessage& m) {
    std::printf("  [%s] << %-24s seq=%llu  %s\n", who, m.type.c_str(),
                static_cast<unsigned long long>(m.seq), m.data.dump().c_str());
}

void send_frame(fw::ISession& session, const char* who, const std::string& type,
                Json payload) {
    fw::SessionMessage m;
    m.type = type;
    m.seq = 1;
    m.data = std::move(payload);
    std::printf("  [%s] >> %-24s %s\n", who, type.c_str(), m.data.dump().c_str());
    if (!session.send(std::move(m)).ok()) {
        std::printf("  [!!] 发送失败\n");
    }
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

bool login(fw::ISession& session, Inbox& inbox, const std::string& account,
           const char* who) {
    Json payload = Json::Object{};
    payload["account"] = Json(account);
    payload["token"] = Json(account + "_token");
    send_frame(session, who, "session.login", payload);
    fw::SessionMessage reply;
    return inbox.wait_for("session.login_result", std::chrono::seconds(5), &reply);
}

bool has_silver(const fw::SessionMessage& m) { return m.data.has("silver"); }
bool phase_settled(const fw::SessionMessage& m) {
    return m.data.has("phase") && m.data.at("phase").as_string() == std::string("settled");
}

} // namespace

int main(int argc, char** argv) {
    const std::string db = argc > 1 ? argv[1] : "war_result_demo.db";
    std::printf("=== 国战结算链路演示 ===\n");
    std::printf("数据库: %s\n\n", db.c_str());

    ServerConfig config;
    config.listen_endpoint = "tcp://127.0.0.1:0";
    config.config_directory = locate_config();
    config.database_path = db;
    config.ticks_per_second = 120;

    GameServer server(config);
    auto started = server.start();
    if (!started.ok()) {
        std::printf("服务端启动失败: %s\n", started.error().message.c_str());
        return 1;
    }
    std::thread runner([&] { server.run(); });
    std::printf("[server] 已启动 %s\n\n", server.endpoint().c_str());

    Inbox a_inbox;
    auto a = fw::make_tcp_session();
    auto connected = a->connect(server.endpoint(),
                                [&](fw::SessionMessage m) { a_inbox.push(std::move(m)); },
                                [](std::string) {});
    if (!connected.ok()) {
        std::printf("客户端 A 连接失败\n");
        server.stop();
        runner.join();
        return 1;
    }
    std::printf("[A] 已连接\n");

    // 观察握手帧（服务端主动推 hello）。
    {
        fw::SessionMessage hello;
        if (a_inbox.wait_for("session.hello", std::chrono::seconds(3), &hello)) {
            print_frame("A", hello);
        } else {
            std::printf("  [A] << session.hello （握手帧由客户端发出，见 net 层）\n");
        }
    }

    if (!login(*a, a_inbox, "war_hero", "A")) {
        std::printf("客户端 A 登录失败\n");
        a->close();
        server.stop();
        runner.join();
        return 1;
    }
    // 打印登录结果和三条登录快照。
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    for (const auto& m : a_inbox.drain()) print_frame("A", m);

    // 第二个在线玩家：验证结算公告广播给所有在线者。
    Inbox b_inbox;
    auto b = fw::make_tcp_session();
    b->connect(server.endpoint(),
               [&](fw::SessionMessage m) { b_inbox.push(std::move(m)); },
               [](std::string) {});
    login(*b, b_inbox, "war_observer", "B");
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    b_inbox.drain();
    std::printf("\n[B] 观察玩家已登录并在线\n\n");

    // 记录结算前银两。
    Json before_payload = Json::Object{};
    before_payload["account"] = Json(std::string("war_hero"));
    before_payload["token"] = Json(std::string("war_hero_token"));

    std::printf("--- 发起占领（占满唯一目标 -> 触发结算）---\n");
    Json capture = Json::Object{};
    capture["target_id"] = Json(1.0);
    capture["action"] = Json(std::string("capture"));
    send_frame(*a, "A", "war.contribute", capture);

    fw::SessionMessage result_a;
    const bool got_a = a_inbox.wait_for("war.result", std::chrono::seconds(5), &result_a);
    fw::SessionMessage result_b;
    const bool got_b = b_inbox.wait_for("war.result", std::chrono::seconds(5), &result_b);

    std::printf("\n--- 收到的结算帧 ---\n");
    if (got_a) print_frame("A", result_a);
    else std::printf("  [A] 未收到 war.result\n");
    if (got_b) print_frame("B", result_b);
    else std::printf("  [B] 未收到 war.result\n");

    fw::SessionMessage settled_snapshot;
    if (a_inbox.wait_for_where("war.score_snapshot", std::chrono::seconds(3),
                               phase_settled, &settled_snapshot)) {
        std::printf("\n--- 阶段已推进 ---\n");
        print_frame("A", settled_snapshot);
    }

    // 结算后再发一次占领，应被拒绝（幂等）。
    std::printf("\n--- 结算后再次占领（应被拒绝）---\n");
    send_frame(*a, "A", "war.contribute", capture);
    fw::SessionMessage error;
    if (a_inbox.wait_for("session.error", std::chrono::seconds(3), &error)) {
        print_frame("A", error);
    }

    a->close();
    b->close();

    // 重登 verify 奖励落库。
    std::printf("\n--- 重登验证奖励落库 ---\n");
    Inbox again_inbox;
    auto again = fw::make_tcp_session();
    again->connect(server.endpoint(),
                   [&](fw::SessionMessage m) { again_inbox.push(std::move(m)); },
                   [](std::string) {});
    login(*again, again_inbox, "war_hero", "A2");
    fw::SessionMessage inventory;
    if (again_inbox.wait_for_where("item.inventory_snapshot", std::chrono::seconds(3),
                                   has_silver, &inventory)) {
        print_frame("A2", inventory);
        std::printf("  结算前银两基线见上方登录快照；此处为重登后的存档值。\n");
    }
    again->close();

    server.stop();
    runner.join();
    std::printf("\n=== 演示结束 ===\n");
    return (got_a && got_b) ? 0 : 2;
}
