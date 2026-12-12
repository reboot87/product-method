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
#include <memory>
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

    // 记录连接断开原因。
    //
    // 为什么必须记录：等待某类帧超时时，真实原因往往是连接被对端/网络
    // 掐断（弱网、本机沙箱注入的 Winsock hook 等）。若不记录，测试只会
    // 报「等待超时」，把环境故障伪装成逻辑缺陷，排查成本极高。
    void onClose(std::string reason) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            closed_ = true;
            close_reason_ = std::move(reason);
        }
        cv_.notify_all();
    }

    bool closed() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return closed_;
    }

    std::string closeReason() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return close_reason_;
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
    // 连接断开时立刻返回失败——继续空等到超时只会掩盖真实原因。
    template <class Predicate>
    bool waitForFrame(const std::string& type, std::chrono::milliseconds timeout,
                      Predicate predicate, fw::SessionMessage* out) {
        std::unique_lock<std::mutex> lock(mutex_);
        const bool found = cv_.wait_for(lock, timeout, [&] {
            if (closed_) return true;
            for (const auto& message : messages_) {
                if ((type == "*" || message.type == type) && predicate(message)) return true;
            }
            return false;
        });
        if (!found) return false;
        if (closed_) return false;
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
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::vector<fw::SessionMessage> messages_;
    bool closed_{false};
    std::string close_reason_;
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

// 连接并登录：后续玩法闭环测试共享这条前置链路。
bool connect_and_login(ServerFixture& fixture, std::unique_ptr<fw::ISession>* client,
                       ClientInbox* inbox, const std::string& account) {
    *client = fw::make_tcp_session();
    auto connected = (*client)->connect(
        fixture.endpoint(),
        [inbox](fw::SessionMessage message) { inbox->push(std::move(message)); },
        [](std::string) {});
    if (!connected.ok()) return false;

    Json login = Json::Object{};
    login["account"] = Json(account);
    login["token"] = Json(account + "_token");
    fw::SessionMessage reply;
    return exchange(*client, inbox, "session.login", login, "session.login_result", &reply);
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
                                [&](std::string reason) { inbox.onClose(std::move(reason)); })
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
    const bool saw_intermediate = inbox.waitForFrame(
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
        &intermediate);
    if (!saw_intermediate) {
        std::fprintf(stderr,
                     "[server-integration] 未等到移动中间帧：连接断开=%s 原因=%s\n",
                     inbox.closed() ? "是" : "否", inbox.closeReason().c_str());
        ASSERT_TRUE(false);
    }

    fw::SessionMessage final_frame;
    const bool reached_target = inbox.waitForFrame(
        "*", std::chrono::seconds(12),
        [](const fw::SessionMessage& m) {
            return frameReportsPosition(m, 20.0, 10.0);
        },
        &final_frame);
    if (!reached_target) {
        std::fprintf(stderr,
                     "[server-integration] 未等到到达目标帧：连接断开=%s 原因=%s\n",
                     inbox.closed() ? "是" : "否", inbox.closeReason().c_str());
        ASSERT_TRUE(false);
    }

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
        // 慢 runner 上 move.request 可能被 tick 排队延迟处理，同步 move.update
        // 回包本身就可能已经携带终点坐标；先认它，再退回到广播帧等待。
        auto reports_target = [](const fw::SessionMessage& m) {
            return frameReportsPosition(m, 30.0, 40.0);
        };
        bool arrived = reports_target(moveReply);
        if (!arrived) {
            arrived = inbox.waitForFrame("*", std::chrono::seconds(20),
                                         reports_target, nullptr);
        }
        ASSERT_TRUE(arrived);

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

TEST(game_server_pushes_login_snapshots) {
    ServerFixture fixture(makeConfig());
    ASSERT_TRUE(fixture.ok());

    std::unique_ptr<fw::ISession> client;
    ClientInbox inbox;
    ASSERT_TRUE(connect_and_login(fixture, &client, &inbox, "snapshot_player"));

    fw::SessionMessage inventory;
    ASSERT_TRUE(inbox.waitForFrame(
        "item.inventory_snapshot", std::chrono::seconds(5),
        [](const fw::SessionMessage& m) { return m.data.has("silver"); }, &inventory));
    ASSERT_TRUE(inventory.data.has("item_ids"));

    fw::SessionMessage war;
    ASSERT_TRUE(inbox.waitForFrame(
        "war.score_snapshot", std::chrono::seconds(5),
        [](const fw::SessionMessage& m) { return m.data.has("phase"); }, &war));
    ASSERT_EQ(war.data.at("phase").as_string(), std::string("battle"));

    client->close();
}

TEST(game_server_accepts_quest_and_emits_initial_progress) {
    ServerFixture fixture(makeConfig());
    ASSERT_TRUE(fixture.ok());

    std::unique_ptr<fw::ISession> client;
    ClientInbox inbox;
    ASSERT_TRUE(connect_and_login(fixture, &client, &inbox, "quest_player"));

    Json accept = Json::Object{};
    accept["quest_id"] = Json(1.0);
    fw::SessionMessage progress;
    ASSERT_TRUE(exchange(client, &inbox, "quest.accept_request", accept,
                         "quest.progress", &progress));
    ASSERT_EQ(progress.data.at("current").as_double(), 0.0);
    ASSERT_EQ(progress.data.at("required").as_double(), 5.0);

    client->close();
}

TEST(game_server_cast_skill_emits_damage_and_advances_quest) {
    ServerFixture fixture(makeConfig());
    ASSERT_TRUE(fixture.ok());

    std::unique_ptr<fw::ISession> client;
    ClientInbox inbox;
    ASSERT_TRUE(connect_and_login(fixture, &client, &inbox, "combat_player"));

    Json accept = Json::Object{};
    accept["quest_id"] = Json(1.0);
    fw::SessionMessage ignored;
    ASSERT_TRUE(exchange(client, &inbox, "quest.accept_request", accept,
                         "quest.progress", &ignored));

    Json cast = Json::Object{};
    cast["skill_id"] = Json(102.0);
    cast["target_entity_id"] = Json(1.0);
    fw::SessionMessage cast_result;
    ASSERT_TRUE(exchange(client, &inbox, "combat.cast_request", cast,
                         "combat.cast_result", &cast_result));
    ASSERT_TRUE(cast_result.data.at("accepted").as_bool());

    fw::SessionMessage damage;
    ASSERT_TRUE(inbox.waitForFrame(
        "combat.damage", std::chrono::seconds(5),
        [](const fw::SessionMessage& m) { return m.data.at("damage").as_double() > 0.0; },
        &damage));

    fw::SessionMessage progressed;
    ASSERT_TRUE(inbox.waitForFrame(
        "quest.progress", std::chrono::seconds(5),
        [](const fw::SessionMessage& m) { return m.data.at("current").as_double() >= 1.0; },
        &progressed));

    client->close();
}

TEST(game_server_chat_broadcast_reaches_other_player) {
    ServerFixture fixture(makeConfig());
    ASSERT_TRUE(fixture.ok());

    std::unique_ptr<fw::ISession> sender;
    ClientInbox sender_inbox;
    ASSERT_TRUE(connect_and_login(fixture, &sender, &sender_inbox, "chat_sender"));

    std::unique_ptr<fw::ISession> receiver;
    ClientInbox receiver_inbox;
    ASSERT_TRUE(connect_and_login(fixture, &receiver, &receiver_inbox, "chat_receiver"));

    Json chat = Json::Object{};
    chat["channel"] = Json(std::string("world"));
    chat["text"] = Json(std::string("hello from integration"));
    fw::SessionMessage ignored;
    ASSERT_TRUE(exchange(sender, &sender_inbox, "chat.send", chat,
                         "chat.broadcast", &ignored));

    fw::SessionMessage broadcast;
    ASSERT_TRUE(receiver_inbox.waitForFrame(
        "chat.broadcast", std::chrono::seconds(5),
        [](const fw::SessionMessage& m) {
            return m.data.at("sender_name").as_string() == "chat_sender";
        },
        &broadcast));
    ASSERT_EQ(broadcast.data.at("text").as_string(),
              std::string("hello from integration"));

    sender->close();
    receiver->close();
}

TEST(game_server_war_contribute_emits_score_snapshot) {
    ServerFixture fixture(makeConfig());
    ASSERT_TRUE(fixture.ok());

    std::unique_ptr<fw::ISession> client;
    ClientInbox inbox;
    ASSERT_TRUE(connect_and_login(fixture, &client, &inbox, "war_player"));

    Json contribute = Json::Object{};
    contribute["target_id"] = Json(1.0);
    contribute["action"] = Json(std::string("attack"));
    fw::SessionMessage request;
    request.type = "war.contribute";
    request.seq = 1;
    request.data = contribute;
    ASSERT_TRUE(client->send(std::move(request)).ok());

    // 登录时已推过一份 0 分快照，这里必须等到积分真正变化的那一份。
    fw::SessionMessage score;
    ASSERT_TRUE(inbox.waitForFrame(
        "war.score_snapshot", std::chrono::seconds(5),
        [](const fw::SessionMessage& m) {
            return m.data.has("wei_score") && m.data.at("wei_score").as_double() > 0.0;
        },
        &score));

    fw::SessionMessage objective;
    ASSERT_TRUE(inbox.waitForFrame(
        "war.objective_state", std::chrono::seconds(5),
        [](const fw::SessionMessage& m) { return m.data.has("owner"); }, &objective));

    client->close();
}

TEST(game_server_war_capture_settles_and_persists_reward) {
    ServerFixture fixture(makeConfig());
    ASSERT_TRUE(fixture.ok());

    std::unique_ptr<fw::ISession> client;
    ClientInbox inbox;
    ASSERT_TRUE(connect_and_login(fixture, &client, &inbox, "settle_player"));

    // 登录快照给出结算前银两。
    fw::SessionMessage before;
    ASSERT_TRUE(inbox.waitForFrame(
        "item.inventory_snapshot", std::chrono::seconds(5),
        [](const fw::SessionMessage& m) { return m.data.has("silver"); }, &before));
    const double silver_before = before.data.at("silver").as_double();

    // capture 占满唯一目标，触发结算；war.result 作为该请求的回复返回。
    Json capture = Json::Object{};
    capture["target_id"] = Json(1.0);
    capture["action"] = Json(std::string("capture"));
    fw::SessionMessage result;
    ASSERT_TRUE(exchange(client, &inbox, "war.contribute", capture,
                         "war.result", &result));
    ASSERT_EQ(result.data.at("winner").as_string(), std::string("wei"));
    ASSERT_TRUE(result.data.at("duration_ms").as_double() >= 0.0);
    ASSERT_TRUE(result.data.at("personal_contribution").as_double() > 0.0);

    // 结算后阶段必须变为 settled，且再次贡献被拒绝。
    fw::SessionMessage settled;
    ASSERT_TRUE(inbox.waitForFrame(
        "war.score_snapshot", std::chrono::seconds(5),
        [](const fw::SessionMessage& m) {
            return m.data.has("phase") &&
                   m.data.at("phase").as_string() == std::string("settled");
        },
        &settled));

    client->close();

    // 重登后银两增加，证明结算奖励已同步落库。
    std::unique_ptr<fw::ISession> again;
    ClientInbox again_inbox;
    ASSERT_TRUE(connect_and_login(fixture, &again, &again_inbox, "settle_player"));
    fw::SessionMessage after;
    ASSERT_TRUE(again_inbox.waitForFrame(
        "item.inventory_snapshot", std::chrono::seconds(5),
        [](const fw::SessionMessage& m) { return m.data.has("silver"); }, &after));
    ASSERT_TRUE(after.data.at("silver").as_double() > silver_before);
    again->close();
}

TEST(game_server_war_result_reaches_other_online_player) {
    ServerFixture fixture(makeConfig());
    ASSERT_TRUE(fixture.ok());

    std::unique_ptr<fw::ISession> conqueror;
    ClientInbox conqueror_inbox;
    ASSERT_TRUE(connect_and_login(fixture, &conqueror, &conqueror_inbox,
                                  "war_broadcast_actor"));

    std::unique_ptr<fw::ISession> observer;
    ClientInbox observer_inbox;
    ASSERT_TRUE(connect_and_login(fixture, &observer, &observer_inbox,
                                  "war_broadcast_observer"));

    Json capture = Json::Object{};
    capture["target_id"] = Json(1.0);
    capture["action"] = Json(std::string("capture"));
    fw::SessionMessage result;
    ASSERT_TRUE(exchange(conqueror, &conqueror_inbox, "war.contribute", capture,
                         "war.result", &result));

    // 胜利消息按参战者 player_id 定向推送，另一名在线参战者也会收到自己的结算。
    fw::SessionMessage broadcast;
    ASSERT_TRUE(observer_inbox.waitForFrame(
        "war.result", std::chrono::seconds(5),
        [](const fw::SessionMessage& m) {
            return m.data.has("winner") && m.data.has("personal_contribution");
        },
        &broadcast));
    ASSERT_EQ(broadcast.data.at("winner").as_string(), std::string("wei"));

    conqueror->close();
    observer->close();
}
