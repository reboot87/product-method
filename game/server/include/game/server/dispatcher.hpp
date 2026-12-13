#pragma once

// 游戏服务端消息分发。
//
// 串联四层（方案 4 依赖方向）：
//   协议层（game/protocol）：帧解码 + 字段校验
//   -> 会话层（SessionRegistry）：登录态 + 速率限制
//   -> 应用层（GameDispatcher 内的用例）：登录/移动/战斗/物品/任务
//   -> 领域层（game/domain）：权威结算
//
// 权威规则（方案 2.6）：客户端只发意图，伤害、掉落、任务进度、位置
// 全部由服务端结算。本分发器是这条规则的执行点——
// 客户端上报的任何数值都只作为「意图」参考，绝不直接采信。
//
// 纯逻辑：无 socket、无文件。传输由外部注入。

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>

#include "framework/core/result.hpp"
#include "framework/serial/json.hpp"
#include "game/protocol/message_schema.hpp"
#include "game/server/session_registry.hpp"
#include "game/server/tick_loop.hpp"

namespace game::server {

// 分发结果：决定如何回应客户端。
enum class DispatchOutcome : std::uint8_t {
    Ok = 0,            // 已处理（可能有回复）
    Rejected,          // 校验失败，已回复错误
    RateLimited,       // 触发速率限制，已丢弃
    NotAuthenticated,  // 未登录就访问需登录的消息
    UnknownMessage,    // 未知消息类型
};

// 分发上下文：给用例产出回复。
class DispatchContext {
public:
    explicit DispatchContext(TickLoop::TickContext& tick) : tick_(tick) {}

    // 回复当前请求（回显 seq）。
    void reply(std::string type, fw::Json payload) {
        tick_.send(session_id_, std::move(type), seq_, payload.dump());
    }

    // 主动推送（seq = 0）。
    void push(std::string type, fw::Json payload) {
        tick_.send(session_id_, std::move(type), 0, payload.dump());
    }

    // 主动推送已序列化的载荷（seq = 0）。
    // 用于 map.snapshot 这类每条登录都相同的大载荷：预序列化一次复用，
    // 避免 500 人同时登录时重复构造 JSON 数组。
    void push_raw(std::string type, const std::string& serialized_payload) {
        tick_.send(session_id_, std::move(type), 0, serialized_payload);
    }

    // 发给另一个会话（seq = 0 的推送帧）。
    // 用于 AOI 广播：某个实体的状态变化要推给视野内的其他玩家。
    void broadcast_to(std::uint64_t target_session_id, std::string type, fw::Json payload) {
        tick_.send(target_session_id, std::move(type), 0, payload.dump());
    }

    std::uint64_t session_id() const noexcept { return session_id_; }
    std::uint64_t seq() const noexcept { return seq_; }
    std::uint64_t player_id() const noexcept { return player_id_; }
    // 当前逻辑帧号：服务端权威的帧序号，客户端据此插值与预测。
    std::uint64_t tick() const noexcept { return tick_.tick(); }

private:
    friend class GameDispatcher;
    TickLoop::TickContext& tick_;
    std::uint64_t session_id_{0};
    std::uint64_t seq_{0};
    std::uint64_t player_id_{0};
};

// 用例处理器：处理一条已校验的消息。
using MessageHandler =
    std::function<void(DispatchContext&, const fw::Json& payload, DispatchOutcome* outcome)>;

// 游戏消息分发器。
class GameDispatcher {
public:
    GameDispatcher(SessionRegistry* sessions, TickLoop* tick);

    // 注册消息处理器。type 为 wire name。
    void register_handler(const std::string& type, MessageHandler handler);

    // 设置错误码映射：业务错误 -> 协议层错误码。
    void set_error_code(std::uint32_t code, const std::string& message) {
        error_codes_[code] = message;
    }

    // 处理一条入站消息（在逻辑线程执行）。
    // 返回处理结果。violation 非空时给出安全违规原因，组合根据此断线并写审计。
    DispatchOutcome dispatch(const InboundMessage& message, TickLoop::TickContext& tick,
                             std::string* violation = nullptr);

    // 已处理消息计数（可观测性）。
    std::uint64_t handled_count() const noexcept { return handled_; }
    std::uint64_t rejected_count() const noexcept { return rejected_; }

private:
    // 需要登录才能访问的消息类型。
    static bool requiresAuthentication(const std::string& type);

    SessionRegistry* sessions_;
    TickLoop* tick_;

    std::unordered_map<std::string, MessageHandler> handlers_;
    std::map<std::uint32_t, std::string> error_codes_;

    std::uint64_t handled_{0};
    std::uint64_t rejected_{0};
};

} // namespace game::server
