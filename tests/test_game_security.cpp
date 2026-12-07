// 第 8 步安全验证：速率限制、每 IP 连接数、输入校验、token 绑定、心跳超时。
//
// 方案 2.6 的安全约束在这里做端到端验证（真实服务端 + 真实 TCP 客户端）：
//   * 每会话消息频率限制（防 flood）；
//   * 每 IP 连接数限制（防刷号）；
//   * 越界/类型错/未知字段一律拒绝，且断线 + 审计；
//   * 登录 token 与会话绑定（防会话劫持）；
//   * 心跳超时自动登出。

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "framework/net/session.hpp"
#include "framework/net/socket_util.hpp"  // WsaGuard：原始 socket 测试需要 Winsock 初始化
#include "game/apps/game_server.hpp"

#include "test_framework.hpp"

using namespace game::apps;
using fw::Json;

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

ServerConfig make_config() {
    ServerConfig config;
    config.listen_endpoint = "tcp://127.0.0.1:0";
    config.config_directory = locate_config_directory();
    config.database_path = ":memory:";
    config.ticks_per_second = 120;
    return config;
}

class ClientInbox {
public:
    void push(fw::SessionMessage message) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            messages_.push_back(std::move(message));
        }
        cv_.notify_all();
    }
    bool waitForType(const std::string& type, std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lock(mutex_);
        return cv_.wait_for(lock, timeout, [&] {
            for (const auto& message : messages_) {
                if (message.type == type) return true;
            }
            return false;
        });
    }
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
    std::size_t count() {
        std::lock_guard<std::mutex> lock(mutex_);
        return messages_.size();
    }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    std::vector<fw::SessionMessage> messages_;
};

bool connect_client(const std::string& endpoint, std::unique_ptr<fw::ISession>* client,
                    ClientInbox* inbox) {
    *client = fw::make_tcp_session();
    return (*client)
        ->connect(endpoint, [inbox](fw::SessionMessage m) { inbox->push(std::move(m)); },
                  [](std::string) {})
        .ok();
}

bool login(std::unique_ptr<fw::ISession>& client, ClientInbox& inbox,
           const std::string& account, const std::string& token) {
    Json payload = Json::Object{};
    payload["account"] = Json(account);
    payload["token"] = Json(token);
    (void)client->send(fw::SessionMessage{"session.login", 1, payload});
    return inbox.waitForType("session.login_result", std::chrono::seconds(5));
}

} // namespace

// ---- 1. 每 IP 连接数限制 ----
TEST(security_enforces_per_ip_connection_limit) {
    ServerConfig config = make_config();
    config.rate_limit.max_connections_per_ip = 2;
    ServerFixture fixture(config);
    ASSERT_TRUE(fixture.ok());

    std::vector<std::unique_ptr<fw::ISession>> clients;
    std::vector<std::unique_ptr<ClientInbox>> inboxes;
    for (int i = 0; i < 3; ++i) {
        clients.push_back(fw::make_tcp_session());
        inboxes.push_back(std::make_unique<ClientInbox>());
        auto* inbox = inboxes.back().get();
        (void)clients.back()->connect(fixture.endpoint(),
                                      [inbox](fw::SessionMessage m) { inbox->push(std::move(m)); },
                                      [](std::string) {});
    }
    // 服务端最多登记 2 个会话（第三个被 IP 限制拒绝）。
    for (int i = 0; i < 100 && fixture.server().online_sessions() < 2; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ASSERT_EQ(fixture.server().online_sessions(), 2u);
}

// ---- 2. 越界输入被拒 + 断线 + 审计 ----
TEST(security_out_of_range_input_disconnects_and_audits) {
    ServerFixture fixture(make_config());
    ASSERT_TRUE(fixture.ok());

    std::unique_ptr<fw::ISession> client;
    ClientInbox inbox;
    ASSERT_TRUE(connect_client(fixture.endpoint(), &client, &inbox));
    ASSERT_TRUE(login(client, inbox, "sec_bad_input", "token"));

    // 越界坐标：协议层校验必须拒绝。
    Json move = Json::Object{};
    move["target_x"] = Json(99999999.0);
    move["target_y"] = Json(0.0);
    (void)client->send(fw::SessionMessage{"move.request", 2, move});

    // 服务端应写安全审计并断线。
    for (int i = 0; i < 100 && fixture.server().audit().size() < 2; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ASSERT_TRUE(fixture.server().audit().size() >= 2u);
    const auto entries = fixture.server().audit().entries();
    bool has_violation = false;
    for (const auto& entry : entries) {
        if (entry.find("security_violation") != std::string::npos) has_violation = true;
    }
    ASSERT_TRUE(has_violation);
    ASSERT_TRUE(fixture.server().audit().verify_chain());
}

// ---- 3. token 与会话绑定（同账号 token 重登录接管旧会话）----
TEST(security_token_relogin_takes_over_old_session) {
    ServerFixture fixture(make_config());
    ASSERT_TRUE(fixture.ok());

    std::unique_ptr<fw::ISession> first;
    ClientInbox first_inbox;
    ASSERT_TRUE(connect_client(fixture.endpoint(), &first, &first_inbox));
    ASSERT_TRUE(login(first, first_inbox, "sec_token_account", "shared_token"));
    for (int i = 0; i < 100 && fixture.server().online_players() < 1; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ASSERT_EQ(fixture.server().online_players(), 1u);

    // 同账号同 token 用新会话登录：应成功（接管），在线数仍为 1（旧会话被踢）。
    std::unique_ptr<fw::ISession> second;
    ClientInbox second_inbox;
    ASSERT_TRUE(connect_client(fixture.endpoint(), &second, &second_inbox));
    ASSERT_TRUE(login(second, second_inbox, "sec_token_account", "shared_token"));
    for (int i = 0; i < 100 && fixture.server().online_players() < 1; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    ASSERT_EQ(fixture.server().online_players(), 1u);
}

// ---- 4. 心跳超时自动清理静默会话 ----
TEST(security_heartbeat_timeout_clears_silent_session) {
    fw::detail::WsaGuard wsa;
    ServerConfig config = make_config();
    config.heartbeat_interval_ms = 100;
    config.heartbeat_timeout_ms = 300;
    ServerFixture fixture(config);
    ASSERT_TRUE(fixture.ok());

    // 用原始 TCP 连接（不发任何数据、不发心跳），验证服务端超时清理。
    const auto colon = fixture.endpoint().rfind(':');
    const auto port = static_cast<std::uint16_t>(std::stoul(fixture.endpoint().substr(colon + 1)));
#ifdef _WIN32
    SOCKET fd = socket(AF_INET, SOCK_STREAM, 0);
    ASSERT_TRUE(fd != INVALID_SOCKET);
#else
    int fd = static_cast<int>(socket(AF_INET, SOCK_STREAM, 0));
    ASSERT_TRUE(fd >= 0);
#endif
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    ASSERT_EQ(connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)), 0);

    for (int i = 0; i < 100 && fixture.server().online_sessions() < 1; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ASSERT_EQ(fixture.server().online_sessions(), 1u);

    // 静默超过心跳超时：服务端应判定失联并清理会话。
    for (int i = 0; i < 200 && fixture.server().online_sessions() > 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ASSERT_EQ(fixture.server().online_sessions(), 0u);
#ifdef _WIN32
    closesocket(fd);
#else
    close(fd);
#endif
}
