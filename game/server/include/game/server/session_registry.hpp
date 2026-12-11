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
    // 登录 token 的绑定键（账号 + SHA-256 摘要，绝不保存明文 token）。
    std::string token_key;
    SessionState state{SessionState::Connected};
    std::chrono::steady_clock::time_point connected_at{};
};

// 会话注册表。
//
// 线程安全：网络线程注册/注销，逻辑线程查询。
class SessionRegistry {
public:
    explicit SessionRegistry(const RateLimitConfig& config = {}) : config_(config) {}

    // 计算 token 摘要（供组合根写审计时用，不暴露明文）。
    static std::string hashToken(const std::string& token);

    // 注册一个新会话。返回 false 表示 IP 连接数超限。
    bool register_session(std::uint64_t session_id, const std::string& peer_ip);

    // 注销会话。
    void unregister_session(std::uint64_t session_id);

    // 会话是否存在且未关闭。
    bool exists(std::uint64_t session_id) const;

    // 查询会话信息。不存在返回 false。
    bool find(std::uint64_t session_id, SessionInfo* out) const;

    // 绑定登录态：session -> (account, player_id, token)。
    //
    // token 与「账号 + 会话」绑定：同一账号的同一 token 只允许一个在线会话。
    // 若该账号 token 已被旧会话占用，新会话接管——返回旧会话 ID 供组合根踢下线，
    // 这正是重连语义（旧连接尚未走完断线回调时，新连接应能立即接管）。
    // 不同账号使用相同 token 字符串不算冲突（token 只是账号凭证，不是全局 ID）。
    //
    // 返回 false 表示会话不存在。displaced_session_id 非 0 表示被接管的旧会话。
    bool authenticate(std::uint64_t session_id, const std::string& account,
                      std::uint64_t player_id, const std::string& token,
                      std::uint64_t* displaced_session_id = nullptr);

    // 兼容旧调用：无 token 的登录（仅单测使用，生产登录必须走带 token 版本）。
    bool authenticate(std::uint64_t session_id, const std::string& account,
                      std::uint64_t player_id);

    // 解除登录态。
    void deauthenticate(std::uint64_t session_id);

    // 查玩家 ID 对应的会话 ID。AOI 广播按玩家 ID 找目标，
    // 但发消息要的是会话 ID，因此需要反向索引。
    // 返回 false 表示该玩家不在线。
    bool find_session_by_player(std::uint64_t player_id, std::uint64_t* session_id) const;

    // 当前在线玩家 ID 列表：服务端主动广播时按玩家找会话。
    void authenticated_players(std::vector<std::uint64_t>* out) const;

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
    // 账号+token 摘要 -> 绑定的会话 ID（在线期间唯一）。
    // 用账号与 token 的组合做键：不同账号共用同一 token 字符串互不干扰。
    std::unordered_map<std::string, std::uint64_t> token_sessions_;
    // player_id -> session_id 反向索引：AOI 广播要按玩家找会话，
    // 线性扫描 sessions_ 在 500 人同屏时会退化成 O(n²)，必须用哈希索引。
    std::unordered_map<std::uint64_t, std::uint64_t> player_sessions_;
};

} // namespace game::server
