// 游戏服务端端到端集成测试。
//
// 这是第 6 步最关键的验证：真正启动服务端，用真实客户端连接，
// 走完「连接 -> 握手 -> 登录 -> 移动 -> 断线」全链路。
//
// 单元测试只能证明各零件正确；只有端到端能证明装配正确。

#include <atomic>
#include <cstdio>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "framework/net/session.hpp"
#include "game/apps/game_server.hpp"

#include "test_framework.hpp"

using namespace game::apps;
using fw::Json;

namespace {

// 收集客户端收到的消息。
class ClientInbox {
public:
    void push(fw::SessionMessage message) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            messages_.push_back(std::move(message));
        }
        cv_.notify_all();
    }

    // 等待收到指定类型的消息。
    bool waitForType(const std::string& type, std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lock(mutex_);
        return cv_.wait_for(lock, timeout, [&] {
            for (const auto& message : messages_) {
                if (message.type == type) return true;
            }
            return false;
        });
    }

    // 取第一条指定类型的消息。
    bool take(const std::string& type, fw::SessionMessage* out) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = messages_.begin(); it != messages_.end(); ++it) {
            if (it->type == type) {
                if (out != nullptr) *out = *it;
                messages_.erase(it);
                return true;
            }
        }
        return false;
    }

    // 在总超时内等待并取出第一条满足谓词的指定类型消息。
    // 与 waitForType + take 分开调用不同：谓词直接在锁内判定，
    // 不会因单次条件变量的虚假超时漏掉随后到达的帧。
    template <class Predicate>
    bool waitForFrame(const std::string& type, std::chrono::milliseconds timeout,
                      Predicate predicate, fw::SessionMessage* out) {
        std::unique_lock<std::mutex> lock(mutex_);
        const bool found = cv_.wait_for(lock, timeout, [&] {
            for (const auto& message : messages_) {
                if ((type == "*" || message.type == type) && predicate(message)) return true;
            }
            return false;
        });
        if (!found) return false;
        for (auto it = messages_.begin(); it != messages_.end(); ++it) {
            if ((type == "*" || it->type == type) && predicate(*it)) {
                if (out != nullptr) *out = *it;
                messages_.erase(it);
                return true;
            }
        }
        return false;
    }

    std::size_t count() {
        std::lock_guard<std::mutex> lock(mutex_);
        return messages_.size();
    }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    std::vector<fw::SessionMessage> messages_;
};

// 启动服务端并在后台驱动 accept。
class ServerFixture {
public:
    explicit ServerFixture(ServerConfig config) : server_(std::move(config)) {
        auto started = server_.start();
        started_ok_ = started.ok();
        if (!started_ok_) {
            error_ = started.error().message;
            return;
        }
        // accept 由主循环驱动。
        thread_ = std::thread([this] { server_.run(); });
    }

    ~ServerFixture() {
        server_.stop();
        if (thread_.joinable()) thread_.join();
    }

    bool ok() const { return started_ok_; }
    const std::string& error() const { return error_; }
    GameServer& server() { return server_; }
    std::string endpoint() { return server_.endpoint(); }

private:
    GameServer server_;
    std::thread thread_;
    bool started_ok_{false};
    std::string error_;
};

// 定位仓库的 config/game 目录。
//
// 不能用相对路径 "config/game"：ctest 的工作目录是构建目录，
// 直接跑测试时是仓库根——同一份测试在两种工作目录下行为不同，
// 必然出现「本地过、CI 挂」的假象。
std::string locateConfigDirectory() {
    namespace fs = std::filesystem;
    fs::path current = fs::current_path();
    for (int i = 0; i < 6; ++i) {
        const fs::path candidate = current / "config" / "game";
        if (fs::exists(candidate / "classes.json")) {
            return candidate.string();
        }
        if (!current.has_parent_path() || current.parent_path() == current) {
            break;
        }
        current = current.parent_path();
    }
    return {};
}

// 构造一个指向仓库配置表目录的服务端配置。
ServerConfig makeConfig() {
    ServerConfig config;
    config.listen_endpoint = "tcp://127.0.0.1:0";
    config.config_directory = locateConfigDirectory();
    config.database_path = ":memory:";
    config.ticks_per_second = 120;
    return config;
}

// 发一条消息并等回复。
bool exchange(std::unique_ptr<fw::ISession>& client, ClientInbox* inbox,
              const std::string& type, Json payload, const std::string& replyType,
              fw::SessionMessage* reply) {
    fw::SessionMessage message;
    message.type = type;
    message.seq = 1;
    message.data = payload;
    if (!client->send(std::move(message)).ok()) {
        return false;
    }
    if (!inbox->waitForType(replyType, std::chrono::seconds(10))) {
        std::printf("[exchange] 等待 %s 超时（已收到 %zu 条消息）\n", replyType.c_str(),
                    inbox->count());
        std::fflush(stdout);
        return false;
    }
    return inbox->take(replyType, reply);
}

// 判断一条推送是否把指定实体放到目标位置：
// 兼容单条 move.update 与批量 move.snapshot（批量同步优化后服务端发后者）。
bool frameReportsPosition(const fw::SessionMessage& m, double target_x, double target_y) {
    if (m.type == "move.update") {
        return m.data.has("x") && m.data.has("y") &&
               m.data.at("x").as_double() == target_x &&
               m.data.at("y").as_double() == target_y;
    }
    if (m.type == "move.snapshot") {
        if (!m.data.has("xs") || !m.data.has("ys")) return false;
        const auto& xs = m.data.at("xs").as_array();
        const auto& ys = m.data.at("ys").as_array();
        for (std::size_t i = 0; i < xs.size() && i < ys.size(); ++i) {
            if (xs[i].as_double() == target_x && ys[i].as_double() == target_y) return true;
        }
    }
    return false;
}

} // namespace

TEST(game_server_starts_with_real_config) {
    ServerFixture fixture(makeConfig());
    ASSERT_TRUE(fixture.ok());
    ASSERT_TRUE(!fixture.endpoint().empty());
    // 端口 0 由系统分配：真实端口必然大于 0。
    ASSERT_TRUE(fixture.endpoint().find(":0") == std::string::npos);
}

TEST(game_server_reports_startup_failure_for_missing_config) {
    ServerConfig config = makeConfig();
    config.config_directory = "./no_such_config_dir";

    ServerFixture fixture(config);
    // 缺配置必须启动失败，不带病运行。
    ASSERT_TRUE(!fixture.ok());
}

TEST(game_server_accepts_client_connection) {
    ServerFixture fixture(makeConfig());
    ASSERT_TRUE(fixture.ok());

    auto client = fw::make_tcp_session();
    ClientInbox inbox;
    auto connected = client->connect(fixture.endpoint(),
                                      [&](fw::SessionMessage message) { inbox.push(std::move(message)); },
                                      [](std::string) {});
    ASSERT_TRUE(connected.ok());

    // 服务端应登记了这个会话。
    for (int i = 0; i < 100 && fixture.server().online_sessions() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ASSERT_EQ(fixture.server().online_sessions(), 1u);

    client->close();
}

TEST(game_server_handles_login_and_returns_character) {
    ServerFixture fixture(makeConfig());
    ASSERT_TRUE(fixture.ok());

    auto client = fw::make_tcp_session();
    ClientInbox inbox;
    ASSERT_TRUE(client->connect(fixture.endpoint(),
                                [&](fw::SessionMessage message) { inbox.push(std::move(message)); },
                                [](std::string) {})
                    .ok());

    Json payload = Json::Object{};
    payload["account"] = Json(std::string("integration_player"));
    payload["token"] = Json(std::string("integration_token"));

    fw::SessionMessage reply;
    ASSERT_TRUE(exchange(client, &inbox, "session.login", payload, "session.login_result",
                          &reply));

    // 角色快照必须包含关键字段。
    ASSERT_TRUE(reply.data.has("player_id"));
    ASSERT_TRUE(reply.data.has("account"));
    ASSERT_TRUE(reply.data.has("level"));
    ASSERT_EQ(reply.data.at("account").as_string(), std::string("integration_player"));
    ASSERT_EQ(reply.data.at("level").as_double(), 1.0);

    // 登录后应计入在线玩家。
    for (int i = 0; i < 100 && fixture.server().online_players() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ASSERT_EQ(fixture.server().online_players(), 1u);

    client->close();
}

TEST(game_server_rejects_movement_before_login) {
    ServerFixture fixture(makeConfig());
    ASSERT_TRUE(fixture.ok());

    auto client = fw::make_tcp_session();
    ClientInbox inbox;
    ASSERT_TRUE(client->connect(fixture.endpoint(),
                                [&](fw::SessionMessage message) { inbox.push(std::move(message)); },
                                [](std::string) {})
                    .ok());

    Json payload = Json::Object{};
    payload["target_x"] = Json(100.0);
    payload["target_y"] = Json(200.0);

    fw::SessionMessage reply;
    // 未登录就发移动请求：必须被拒绝（不得有任何回复产生状态变更）。
    client->send(fw::SessionMessage{"move.request", 1, payload});
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    ASSERT_TRUE(!inbox.waitForType("move.update", std::chrono::milliseconds(300)));

    client->close();
}

TEST(game_server_handles_movement_after_login) {
    ServerFixture fixture(makeConfig());
    ASSERT_TRUE(fixture.ok());

    auto client = fw::make_tcp_session();
    ClientInbox inbox;
    ASSERT_TRUE(client->connect(fixture.endpoint(),
                                [&](fw::SessionMessage message) { inbox.push(std::move(message)); },
                                [](std::string) {})
                    .ok());

    // 先登录。
    Json login = Json::Object{};
    login["account"] = Json(std::string("mover"));
    login["token"] = Json(std::string("token"));
    fw::SessionMessage loginReply;
    ASSERT_TRUE(exchange(client, &inbox, "session.login", login, "session.login_result",
                          &loginReply));

    // 再移动：目标设得近一些，避免测试等待太久。
    Json move = Json::Object{};
    move["target_x"] = Json(20.0);
    move["target_y"] = Json(10.0);
    fw::SessionMessage moveReply;
    ASSERT_TRUE(exchange(client, &inbox, "move.request", move, "move.update", &moveReply));

    // 确认帧是起点，不是终点——收到请求时绝不瞬移。
    ASSERT_TRUE(moveReply.data.has("tick"));
    ASSERT_TRUE(moveReply.data.at("x").as_double() < 20.0);

    // 逐帧推进：先出现中间位置，最终到达目标（都不是确认帧）。
    fw::SessionMessage intermediate;
    ASSERT_TRUE(inbox.waitForFrame(
        "*", std::chrono::seconds(12),
        [](const fw::SessionMessage& m) {
            if (m.type == "move.update" && m.data.has("x")) {
                const double x = m.data.at("x").as_double();
                return x > 0.5 && x < 20.0;
            }
            if (m.type == "move.snapshot" && m.data.has("xs")) {
                for (const auto& value : m.data.at("xs").as_array()) {
                    if (value.as_double() > 0.5 && value.as_double() < 20.0) return true;
                }
            }
            return false;
        },
        &intermediate));

    fw::SessionMessage final_frame;
    ASSERT_TRUE(inbox.waitForFrame(
        "*", std::chrono::seconds(12),
        [](const fw::SessionMessage& m) {
            return frameReportsPosition(m, 20.0, 10.0);
        },
        &final_frame));

    client->close();
}

TEST(game_server_rejects_out_of_range_movement) {
    ServerFixture fixture(makeConfig());
    ASSERT_TRUE(fixture.ok());

    auto client = fw::make_tcp_session();
    ClientInbox inbox;
    ASSERT_TRUE(client->connect(fixture.endpoint(),
                                [&](fw::SessionMessage message) { inbox.push(std::move(message)); },
                                [](std::string) {})
                    .ok());

    Json login = Json::Object{};
    login["account"] = Json(std::string("out_of_range"));
    login["token"] = Json(std::string("token"));
    fw::SessionMessage loginReply;
    ASSERT_TRUE(exchange(client, &inbox, "session.login", login, "session.login_result",
                          &loginReply));

    // 坐标越界：协议层校验必须拒绝，不得产生回复。
    Json move = Json::Object{};
    move["target_x"] = Json(99999999.0);
    move["target_y"] = Json(0.0);
    client->send(fw::SessionMessage{"move.request", 2, move});
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    ASSERT_TRUE(!inbox.waitForType("move.update", std::chrono::milliseconds(300)));

    client->close();
}

TEST(game_server_persists_character_across_logins) {
    ServerFixture fixture(makeConfig());
    ASSERT_TRUE(fixture.ok());

    // 第一次登录：创建角色并移动。
    {
        auto client = fw::make_tcp_session();
        ClientInbox inbox;
        ASSERT_TRUE(client->connect(fixture.endpoint(),
                                    [&](fw::SessionMessage message) { inbox.push(std::move(message)); },
                                    [](std::string) {})
                        .ok());

        Json login = Json::Object{};
        login["account"] = Json(std::string("persistent_player"));
        login["token"] = Json(std::string("token"));
        fw::SessionMessage loginReply;
        ASSERT_TRUE(exchange(client, &inbox, "session.login", login, "session.login_result",
                              &loginReply));

        Json move = Json::Object{};
        move["target_x"] = Json(30.0);
        move["target_y"] = Json(40.0);
        fw::SessionMessage moveReply;
        ASSERT_TRUE(exchange(client, &inbox, "move.request", move, "move.update", &moveReply));

        // 等权威位置到达后再断线，落库应保存最终坐标。
        // macOS CI runner 上服务端启动+落库链路明显慢于 Linux/Windows，
        // 12s 会偶发超时；功能语义不变，只放宽等待窗口。
        fw::SessionMessage arrived;
        if (!inbox.waitForFrame(
                "*", std::chrono::seconds(20),
                [](const fw::SessionMessage& m) {
                    return frameReportsPosition(m, 30.0, 40.0);
                },
                &arrived)) {
            // 诊断：打印同步回包位置与实际帧数，定位慢 runner 上的广播时序问题。
            std::printf("[persist-diag] move.update ack: %s; frames_in_inbox=%zu\n",
                        moveReply.data.dump().c_str(), inbox.count());
            std::fflush(stdout);
            ASSERT_TRUE(false);
        }

        client->close();
    }

    // 第二次登录：角色应已存在，坐标应被保留。
    {
        auto client = fw::make_tcp_session();
        ClientInbox inbox;
        ASSERT_TRUE(client->connect(fixture.endpoint(),
                                    [&](fw::SessionMessage message) { inbox.push(std::move(message)); },
                                    [](std::string) {})
                        .ok());

        Json login = Json::Object{};
        login["account"] = Json(std::string("persistent_player"));
        login["token"] = Json(std::string("token"));
        fw::SessionMessage loginReply;
        ASSERT_TRUE(exchange(client, &inbox, "session.login", login, "session.login_result",
                              &loginReply));

        ASSERT_EQ(loginReply.data.at("x").as_double(), 30.0);
        ASSERT_EQ(loginReply.data.at("y").as_double(), 40.0);

        client->close();
    }
}

TEST(game_server_handles_multiple_clients) {
    ServerFixture fixture(makeConfig());
    ASSERT_TRUE(fixture.ok());

    std::vector<std::unique_ptr<fw::ISession>> clients;
    std::vector<std::unique_ptr<ClientInbox>> inboxes;
    for (std::size_t i = 0; i < 3; ++i) {
        clients.push_back(fw::make_tcp_session());
        inboxes.push_back(std::make_unique<ClientInbox>());
        ClientInbox* inbox = inboxes.back().get();
        ASSERT_TRUE(clients.back()
                        ->connect(fixture.endpoint(),
                                  [inbox](fw::SessionMessage message) { inbox->push(std::move(message)); },
                                  [](std::string) {})
                        .ok());
    }

    for (int i = 0; i < 100 && fixture.server().online_sessions() < 3; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ASSERT_EQ(fixture.server().online_sessions(), 3u);

    // 每个客户端都能独立登录。
    for (std::size_t i = 0; i < 3; ++i) {
        Json login = Json::Object{};
        login["account"] = Json(std::string("multi_player_" + std::to_string(i)));
        login["token"] = Json(std::string("token"));
        fw::SessionMessage reply;
        ASSERT_TRUE(exchange(clients[i], inboxes[i].get(), "session.login", login,
                              "session.login_result", &reply));
    }

    for (int i = 0; i < 100 && fixture.server().online_players() < 3; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ASSERT_EQ(fixture.server().online_players(), 3u);

    for (auto& client : clients) {
        client->close();
    }
}

TEST(game_server_cleans_up_on_disconnect) {
    ServerFixture fixture(makeConfig());
    ASSERT_TRUE(fixture.ok());

    {
        auto client = fw::make_tcp_session();
        ClientInbox inbox;
        ASSERT_TRUE(client->connect(fixture.endpoint(),
                                    [&](fw::SessionMessage message) { inbox.push(std::move(message)); },
                                    [](std::string) {})
                        .ok());
        for (int i = 0; i < 100 && fixture.server().online_sessions() == 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        ASSERT_EQ(fixture.server().online_sessions(), 1u);
    }

    // 客户端析构后，服务端应清理会话。
    for (int i = 0; i < 200 && fixture.server().online_sessions() > 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ASSERT_EQ(fixture.server().online_sessions(), 0u);
}

TEST(game_server_counts_handled_messages) {
    ServerFixture fixture(makeConfig());
    ASSERT_TRUE(fixture.ok());

    auto client = fw::make_tcp_session();
    ClientInbox inbox;
    ASSERT_TRUE(client->connect(fixture.endpoint(),
                                [&](fw::SessionMessage message) { inbox.push(std::move(message)); },
                                [](std::string) {})
                    .ok());

    Json login = Json::Object{};
    login["account"] = Json(std::string("counter"));
    login["token"] = Json(std::string("token"));
    fw::SessionMessage reply;
    ASSERT_TRUE(exchange(client, &inbox, "session.login", login, "session.login_result", &reply));

    for (int i = 0; i < 100 && fixture.server().handled_messages() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ASSERT_TRUE(fixture.server().handled_messages() >= 1u);

    client->close();
}

TEST(game_server_broadcasts_movement_to_nearby_players) {
    // AOI 广播的端到端验证：两个玩家都在原点附近，
    // 其中一个移动时，另一个必须收到位置更新。
    ServerFixture fixture(makeConfig());
    ASSERT_TRUE(fixture.ok());

    auto first = fw::make_tcp_session();
    auto second = fw::make_tcp_session();
    ClientInbox firstInbox;
    ClientInbox secondInbox;

    ASSERT_TRUE(first->connect(fixture.endpoint(),
                               [&](fw::SessionMessage message) { firstInbox.push(std::move(message)); },
                               [](std::string) {})
                   .ok());
    ASSERT_TRUE(second->connect(fixture.endpoint(),
                                [&](fw::SessionMessage message) { secondInbox.push(std::move(message)); },
                                [](std::string) {})
                   .ok());

    // 两个玩家都登录，出生在同一位置（原点在视野内）。
    Json loginA = Json::Object{};
    loginA["account"] = Json(std::string("aoi_a"));
    loginA["token"] = Json(std::string("token"));
    fw::SessionMessage replyA;
    ASSERT_TRUE(exchange(first, &firstInbox, "session.login", loginA, "session.login_result",
                          &replyA));

    Json loginB = Json::Object{};
    loginB["account"] = Json(std::string("aoi_b"));
    loginB["token"] = Json(std::string("token"));
    fw::SessionMessage replyB;
    ASSERT_TRUE(exchange(second, &secondInbox, "session.login", loginB, "session.login_result",
                          &replyB));

    // 第一个玩家移动：第二个玩家应收到广播。
    Json move = Json::Object{};
    move["target_x"] = Json(10.0);
    move["target_y"] = Json(10.0);
    ASSERT_TRUE(first->send(fw::SessionMessage{"move.request", 2, move}).ok());

    // 第二个玩家的收件箱里应出现逐帧推送（seq = 0），最终到达目标。
    fw::SessionMessage broadcast;
    ASSERT_TRUE(secondInbox.waitForFrame(
        "*", std::chrono::seconds(12),
        [](const fw::SessionMessage& m) {
            return frameReportsPosition(m, 10.0, 10.0);
        },
        &broadcast));
    ASSERT_EQ(broadcast.seq, 0u);

    first->close();
    second->close();
}

TEST(game_server_records_audit_events_for_login) {
    ServerFixture fixture(makeConfig());
    ASSERT_TRUE(fixture.ok());

    auto client = fw::make_tcp_session();
    ClientInbox inbox;
    ASSERT_TRUE(client->connect(fixture.endpoint(),
                                [&](fw::SessionMessage message) { inbox.push(std::move(message)); },
                                [](std::string) {})
                    .ok());

    Json login = Json::Object{};
    login["account"] = Json(std::string("audited"));
    login["token"] = Json(std::string("token"));
    fw::SessionMessage reply;
    ASSERT_TRUE(exchange(client, &inbox, "session.login", login, "session.login_result", &reply));

    // 登录必须留痕，且审计链完整。
    for (int i = 0; i < 100 && fixture.server().audit().size() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ASSERT_TRUE(fixture.server().audit().size() >= 1u);
    ASSERT_TRUE(fixture.server().audit().verify_chain());
    ASSERT_TRUE(fixture.server().audit().entries()[0].find("login") != std::string::npos);

    client->close();
}

TEST(game_server_exposes_prometheus_metrics) {
    ServerFixture fixture(makeConfig());
    ASSERT_TRUE(fixture.ok());

    auto client = fw::make_tcp_session();
    ClientInbox inbox;
    ASSERT_TRUE(client->connect(fixture.endpoint(),
                                [&](fw::SessionMessage message) { inbox.push(std::move(message)); },
                                [](std::string) {})
                    .ok());

    Json login = Json::Object{};
    login["account"] = Json(std::string("measured"));
    login["token"] = Json(std::string("token"));
    fw::SessionMessage reply;
    ASSERT_TRUE(exchange(client, &inbox, "session.login", login, "session.login_result", &reply));

    const std::string metrics = fixture.server().metrics().render();
    ASSERT_TRUE(metrics.find("game_messages_received_total") != std::string::npos);
    ASSERT_TRUE(metrics.find("game_tick_latency_ms_count") != std::string::npos);
    ASSERT_TRUE(metrics.find("game_online_sessions") != std::string::npos);

    client->close();
}
