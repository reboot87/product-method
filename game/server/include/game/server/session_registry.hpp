#pragma once

// 游戏服务端会话管理：连接状态、玩家绑定、速率限制。
//
// 职责（方案 2.6 安全 / 6.1 逻辑帧）：
//   * 维护「会话 -> 玩家」的绑定关系；
//   * 每会话消息频率限制，防 flood；
//   * 每 IP 连接数限制，防刷号；
//   * 登录态与 token 绑定，防会话劫持。
//
// 纯逻辑 + 内存状态，无 IO：可确定性单测。

#include <chrono>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <ostream>
#include <string>
#include <unordered_map>
#include <vector>

namespace game::server {

// 会话状态机。
enum class SessionState : std::uint8_t {
    Connected = 0,  // 已连接，未登录
    Authenticated,  // 已登录
    Closed,         // 已关闭
};

// 枚举的流式输出：便于日志与测试断言直接打印。
inline std::ostream& operator<<(std::ostream& out, SessionState state) {
    switch (state) {
    case SessionState::Connected: return out << "Connected";
    case SessionState::Authenticated: return out << "Authenticated";
    case SessionState::Closed: return out << "Closed";
    }
    return out << "Unknown";
}

// 速率限制配置。
struct RateLimitConfig {
    // 每会话在窗口内允许的最大消息数。
    std::size_t max_messages_per_window{120};
    // 速率限制窗口。
    std::chrono::milliseconds window{1000};
    // 同一 IP 允许的最大并发连接数。
    std::size_t max_connections_per_ip{8};
    // 超出速率限制后的处理：踢下线还是只丢消息。
    bool disconnect_on_exceed{false};
};

// 会话信息。
struct SessionInfo {
    std::uint64_t session_id{0};
    std::string peer_ip;
    std::string account;
    std::uint64_t player_id{0};
    SessionState state{SessionState::Connected};
    std::chrono::steady_clock::time_point connected_at{};
};

// 会话注册表。
//
// 线程安全：网络线程注册/注销，逻辑线程查询。
class SessionRegistry {
public:
    explicit SessionRegistry(RateLimitConfig config = {}) : config_(config) {}

    // 注册一个新会话。返回 false 表示 IP 连接数超限。
    bool register_session(std::uint64_t session_id, const std::string& peer_ip);

    // 注销会话。
    void unregister_session(std::uint64_t session_id);

    // 会话是否存在且未关闭。
    bool exists(std::uint64_t session_id) const;

    // 查询会话信息。不存在返回 false。
    bool find(std::uint64_t session_id, SessionInfo* out) const;

    // 绑定登录态：session -> (account, player_id)。
    bool authenticate(std::uint64_t session_id, const std::string& account,
                      std::uint64_t player_id);

    // 解除登录态。
    void deauthenticate(std::uint64_t session_id);

    // 查玩家 ID 对应的会话 ID。AOI 广播按玩家 ID 找目标，
    // 但发消息要的是会话 ID，因此需要反向索引。
    // 返回 false 表示该玩家不在线。
    bool find_session_by_player(std::uint64_t player_id, std::uint64_t* session_id) const;

    // 速率限制检查：是否允许该会话再处理一条消息。
    // 超出时按配置决定是否断开。
    bool allow_message(std::uint64_t session_id, bool* should_disconnect);

    // 当前会话数。
    std::size_t session_count() const;

    // 某 IP 的当前连接数。
    std::size_t connection_count_for_ip(const std::string& peer_ip) const;

    // 已认证会话数（在线玩家数）。
    std::size_t authenticated_count() const;

private:
    // 每个会话的最近消息时刻队列。
    struct RateState {
        std::deque<std::chrono::steady_clock::time_point> stamps;
    };

    mutable std::mutex mutex_;
    RateLimitConfig config_;
    std::unordered_map<std::uint64_t, SessionInfo> sessions_;
    std::unordered_map<std::uint64_t, RateState> rates_;
    // IP -> 连接数。
    std::unordered_map<std::string, std::size_t> ip_counts_;
};

} // namespace game::server
