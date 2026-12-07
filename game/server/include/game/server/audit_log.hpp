#pragma once

// 审计日志（方案 2.6）。
//
// 要求：所有经济行为（交易、强化、掉落、任务奖励）写**不可篡改**审计日志。
//
// 「不可篡改」的实现方式：每条记录带前一条的哈希（哈希链）。
// 任何一条被改动或删除，链上的后续哈希都会对不上——篡改可被检测。
// 链头哈希作为「链状态」对外暴露，便于定期公示与核对。
//
// 用途：
//   * 玩家申诉时能还原「我的银两怎么少了」；
//   * 运营发现异常刷资源时能追责；
//   * 合规要求可审计。
//
// 纯逻辑 + 内存缓冲 + 落盘接口注入：不直接写文件，便于单测。

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "framework/serial/json.hpp"
#include "framework/serial/sha256.hpp"

namespace game::server {

// 审计事件类型。
enum class AuditEventType : std::uint8_t {
    Login = 0,
    Logout,
    ItemUpgrade,   // 装备强化/升星
    ItemReward,    // 掉落获得
    QuestReward,   // 任务奖励
    Trade,         // 交易
    SilverChange,  // 银两变动
    LevelUp,       // 升级
    AdminAction,   // 运营操作
    SecurityViolation,  // 安全违规：越界输入、未知消息、未登录访问、速率超限
};

// 审计事件类型 -> 稳定字符串名。
const char* auditEventTypeName(AuditEventType type);

// 一条审计记录。
struct AuditEvent {
    AuditEventType type{AuditEventType::Login};
    std::uint64_t player_id{0};
    std::uint64_t session_id{0};
    // 事件发生时刻（毫秒，自纪元起）。
    std::int64_t timestamp_ms{0};
    // 事件详情（按类型不同含义不同，例如升级前后的星级）。
    fw::Json detail{nullptr};
};

// 审计日志。
//
// 线程安全：多个线程可同时写入（内部加锁）。
class AuditLog {
public:
    // 落盘回调：每条记录在链上完成后调用，由调用方决定写到哪。
    using Sink = std::function<void(const std::string& line)>;

    explicit AuditLog(Sink sink = nullptr);

    // 写入一条事件。返回该条记录的链哈希。
    std::string append(const AuditEvent& event);

    // 链头哈希：整条链的状态摘要。对外公示即可证明链未被改动。
    std::string chain_head() const;

    // 已记录条数。
    std::size_t size() const;

    // 读取全部记录（测试与导出用）。
    std::vector<std::string> entries() const;

    // 校验链完整性。返回 true 表示链未被篡改。
    bool verify_chain() const;

    // 清空（仅供测试；生产环境不应调用）。
    void clear();

private:
    // 计算一条记录的哈希：前一条哈希 + 记录内容。
    static std::string computeHash(const std::string& previous_hash,
                                   const std::string& payload);

    mutable std::mutex mutex_;
    Sink sink_;
    std::vector<std::string> entries_;
    std::vector<std::string> hashes_;
    std::string head_{"genesis"};
};

} // namespace game::server
