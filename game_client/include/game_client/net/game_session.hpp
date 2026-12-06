#pragma once

// 游戏客户端会话：连接、握手、登录、断线重连与登录态恢复。
//
// 与裸 ISession 的分工：
//   * ISession 只负责一条 TCP 连接上的收发与心跳；
//   * GameSession 负责连接生命周期状态机：握手 -> 登录 -> 在线 -> 重连 -> 再登录。
//
// 线程契约：
//   * start/stop/update/send 由渲染主线程调用；
//   * 网络回调只把消息放进 MessageQueue 并记录状态，绝不直接改场景；
//   * 断开后的旧会话移入 retired_，在下一帧由主线程析构，
//     避免在 I/O 线程回调栈内 join 自己造成死锁。

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <ostream>
#include <string>
#include <vector>

#include "framework/core/result.hpp"
#include "framework/net/session.hpp"
#include "game_client/constants.hpp"
#include "game_client/net/message_queue.hpp"

namespace game::client {

enum class ConnectionState {
    Offline,
    Connecting,
    Handshaking,
    Online,
    Reconnecting,
    Failed,
};

inline std::ostream& operator<<(std::ostream& out, ConnectionState state) {
    return out << static_cast<int>(state);
}

struct GameSessionConfig {
    std::string endpoint;
    std::string account;
    std::string token;
    std::string client_build{std::string(kDefaultClientBuild)};
    std::chrono::milliseconds reconnect_base_delay{
        std::chrono::milliseconds(kDefaultReconnectBaseMs)};
    std::chrono::milliseconds reconnect_max_delay{
        std::chrono::milliseconds(kDefaultReconnectMaxMs)};
    std::chrono::milliseconds heartbeat_interval{
        std::chrono::milliseconds(kDefaultHeartbeatIntervalMs)};
    std::chrono::milliseconds heartbeat_timeout{
        std::chrono::milliseconds(kDefaultHeartbeatTimeoutMs)};
    std::size_t max_inbox_messages{kDefaultMaxInboxMessages};
};

class GameSession {
public:
    using SessionFactory =
        std::function<std::unique_ptr<fw::ISession>(const fw::SessionConfig&)>;

    explicit GameSession(GameSessionConfig config, SessionFactory factory = {});
    ~GameSession();

    GameSession(const GameSession&) = delete;
    GameSession& operator=(const GameSession&) = delete;

    fw::Result<void> start();
    void stop();

    // 每帧调用：回收已断开会话并按退避策略发起重连。
    void update(std::chrono::steady_clock::time_point now);

    // 发送一条经过协议 schema 校验的客户端意图。
    fw::Result<void> send(const std::string& type, fw::Json payload);

    // 渲染帧统一消费消息队列。
    bool drain(std::vector<fw::SessionMessage>* out);

    ConnectionState state() const;
    bool authenticated() const;
    std::string last_error() const;
    std::uint64_t next_seq() const;
    std::uint64_t reconnect_attempts() const;
    std::uint64_t sent_messages() const;

private:
    void connect(std::chrono::steady_clock::time_point now);
    void on_message(fw::SessionMessage message);
    void on_close(std::uint64_t generation, std::string reason);
    fw::Result<void> send_handshake();
    fw::Result<void> send_login();
    void retire_current();
    void retire_all();

    GameSessionConfig config_;
    SessionFactory factory_;
    MessageQueue inbox_;

    mutable std::mutex mutex_;
    std::unique_ptr<fw::ISession> session_;
    std::vector<std::unique_ptr<fw::ISession>> retired_;
    std::uint64_t generation_{0};
    std::uint64_t seq_{kFirstRequestSeq};
    std::uint64_t reconnect_attempts_{0};
    std::uint64_t sent_messages_{0};
    ConnectionState state_{ConnectionState::Offline};
    bool login_required_{true};
    bool authenticated_{false};
    std::string last_error_;
    std::chrono::steady_clock::time_point next_retry_{};
};

} // namespace game::client
