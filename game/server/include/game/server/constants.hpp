#pragma once

// 服务端运行时常量。
//
// 这些是**技术参数**而非游戏平衡数值：
//   * 心跳间隔、逻辑帧队列上限、连接上限属于服务端运行参数，
//     不随玩法调整，不应进 config/game/*.json（那些表是策划要改的）；
//   * 但它们仍需具名——裸数字出现在代码里既无法自解释，
//     也让数值门禁无法区分「参数」与「忘了提取的平衡数值」。
//
// 门禁按 basename=constants.hpp 豁免，与领域层、协议层同一约定。

#include <cstdint>

namespace game::server {

// 玩家 ID 起始值：避开 0（0 表示无效 ID）。
inline constexpr std::uint64_t kFirstPlayerId = 1000;

// 会话心跳间隔：服务端多久主动发一次 ping。
inline constexpr std::int64_t kHeartbeatIntervalMs = 5000;

// 会话心跳超时：超过此时长没收到任何数据即判定失联。
inline constexpr std::int64_t kHeartbeatTimeoutMs = 15000;

// 单帧最多处理的入站消息数。
inline constexpr std::size_t kMaxInboundPerTick = 1024;

// 单帧最多产出的出站消息数（广播风暴保护）。
inline constexpr std::size_t kMaxOutboundPerTick = 4096;

// 入站队列上限 = 单帧上限 * 该倍数。
// 超出部分直接丢弃：丢消息比无界增长安全。
inline constexpr std::size_t kInboundQueueMultiplier = 16;

// 单次 accept 最多接受的连接数：防止连接风暴长时间占用调用方线程。
inline constexpr std::size_t kMaxAcceptPerPoll = 64;

} // namespace game::server
