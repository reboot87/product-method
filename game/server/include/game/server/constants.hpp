#pragma once

// 服务端运行时常量。
//
// 这些是**技术参数**而非游戏平衡数值：
//   * 心跳间隔、逻辑帧队列上限、连接上限属于服务端运行参数，
//     不随玩法调整，不应进 config/game/*.json（那些表是策划要改的）；
//   * 但它们仍需具名——裸数字出现在代码里既无法自解释，
//     也让数值门禁无法区分「参数」与「忘了提取的平衡数值」。
//
// 门禁按 basename=constants.hpp 豁免，与领域层、协议层、基础设施层同一约定。

#include <cstdint>
#include <vector>

namespace game::server {

// 玩家 ID 起始值：避开 0（0 表示无效 ID）。
inline constexpr std::uint64_t kFirstPlayerId = 1000;

// ---- 服务端权威移动 ----
//
// 客户端只提交意图目标点，服务端按固定速度逐 tick 推进当前位置。
// 这两个默认值必须匹配 tick 率：每帧步长 = 速度 / tick率。
// 默认 12 单位/秒：一屏约 40 单位，横穿一屏约 3.3 秒——这是能清楚看到
// 走路过程的速度；过快（如 120/s）会让点击看起来像瞬移。
// 120 tick/s 下每帧推进 0.1 单位。
inline constexpr double kDefaultMoveSpeedPerSecond = 12.0;
inline constexpr std::uint32_t kDefaultMoveTicksPerSecond = 120;
// 到达判定阈值（世界单位）：距离小于该值即吸附到目标并停止推进。
inline constexpr double kMoveArrivalEpsilon = 0.5;
// 位置广播间隔（tick 数）：每 N 帧推一次中间位置。
// 120 tick/s 下每 15 帧约 125ms（8Hz 位置同步）——这是 500 人同屏的
// 工程折中：低于此频率会看到跳变，高于此频率会让 O(n²) 广播风暴拖垮 tick。
// 客户端用插值平滑 8Hz 采样点，视觉上仍是连续移动。到达帧无条件广播。
inline constexpr std::uint64_t kMoveBroadcastIntervalTicks = 15;
// 单条批量快照最多携带的实体数：超过时按实体 ID 顺序截断，
// 防止异常场景下一个快照塞满 500 个实体导致帧耗时飙升。
inline constexpr std::size_t kMaxSnapshotEntities = 24;
// 单 tick 最多参与广播的实体数：把 O(n²) 的快照构造开销摊到多帧。
// 500 人同屏时每帧只广播一部分实体，轮转覆盖，tick 延迟保持有界。
inline constexpr std::size_t kMaxBroadcastEntitiesPerTick = 8;

// 会话心跳间隔：服务端多久主动发一次 ping。
inline constexpr std::int64_t kHeartbeatIntervalMs = 5000;

// 会话心跳超时：超过此时长没收到任何数据即判定失联。
inline constexpr std::int64_t kHeartbeatTimeoutMs = 15000;

// 服务端 A* 单次寻路的节点预算：600 节点足以绕过城镇墙体、
// 河道桥头等常见障碍；更大范围的长距离寻路走降级策略。
inline constexpr int kServerMaxPathExpandedNodes = 600;
// 单帧全服 A* 扩展节点总预算。
// 关键：500 人同屏时会有大量并发寻路请求，若每人都跑满 600 节点，
// 单帧就要做 30 万次节点扩展，tick P99 必然越过 16.6ms。
// 这里按"先到先得"分配全帧预算，用尽后剩余请求明确降级为直线，
// 并记录指标——这是方案 5 要求的确定性超时/降级策略。
inline constexpr int kServerPathBudgetPerTick = 2048;
// 路径缓存条目上限（按 起点,终点,地图版本 复用）。
inline constexpr std::size_t kServerPathCacheCapacity = 8192;
// 降级日志采样间隔：全量打印会让 500 人压测的 stderr 成为瓶颈。
inline constexpr std::uint64_t kPathDegradeLogSampleRate = 100;

// 单帧最多处理的入站消息数。
inline constexpr std::size_t kMaxInboundPerTick = 1024;

// 单帧最多产出的出站消息数（广播风暴保护）。
inline constexpr std::size_t kMaxOutboundPerTick = 4096;

// 入站队列上限 = 单帧上限 * 该倍数。
// 超出部分直接丢弃：丢消息比无界增长安全。
inline constexpr std::size_t kInboundQueueMultiplier = 16;

// 单次 accept 最多接受的连接数：防止连接风暴长时间占用调用方线程。
inline constexpr std::size_t kMaxAcceptPerPoll = 64;

// 微秒转毫秒的除数（tick 延迟观测用）。
inline constexpr double kMicrosPerMilli = 1000.0;

// ---- HTTP 状态码（运维端点用）----
//
// 这些是 HTTP 协议的标准状态码，属于协议语义常量而非游戏平衡数值：
// 200 成功、404 未找到、405 方法不允许、503 服务不可用（未就绪）。
// 具名化既满足数值门禁，也让运维端点的意图一眼可辨。
inline constexpr int kHttpOk = 200;
inline constexpr int kHttpNotFound = 404;
inline constexpr int kHttpMethodNotAllowed = 405;
inline constexpr int kHttpServiceUnavailable = 503;

// 协议错误码：握手版本不兼容等协议层拒绝，走 session.error 返回。
inline constexpr std::uint32_t kProtocolErrorCode = 1;

// ---- 指标定义：直方图桶边界 ----
//
// 桶边界属于「指标定义」而非服务端运行参数，但同样不该以裸数字
// 出现在代码里——门禁无法区分「参数」与「忘了提取的数值」。

// tick 延迟的桶边界（毫秒）。
// 16.6ms 是关键阈值（60 tick/s 的帧预算）：超过即意味着这一帧已经丢帧，
// 因此在该处附近细分，便于直接读出「有多少帧超预算」。
inline std::vector<double> tickLatencyBuckets() {
    return {1.0, 2.0, 4.0, 8.0, 12.0, 16.6, 25.0, 50.0, 100.0, 250.0, 500.0};
}

// 消息处理延迟的桶边界（毫秒）。
inline std::vector<double> messageLatencyBuckets() {
    return {1.0, 5.0, 10.0, 25.0, 50.0, 100.0, 250.0, 500.0, 1000.0};
}

// 数据库操作延迟的桶边界（毫秒）。
inline std::vector<double> dbLatencyBuckets() {
    return {0.5, 1.0, 2.0, 5.0, 10.0, 25.0, 50.0, 100.0, 500.0};
}

// 广播延迟的桶边界（毫秒）。
// 方案 6.1 的验收线是「广播 P99 < 50ms」，因此在 50 附近细分，
// 一旦 P99 落到 50 以上的桶即可直接判定不达标。
inline std::vector<double> broadcastLatencyBuckets() {
    return {1.0, 2.0, 5.0, 10.0, 25.0, 50.0, 100.0, 250.0, 500.0, 1000.0};
}

// 安全违规的审计类型名（越界输入、未知消息、未登录访问、速率超限等）。
inline constexpr const char* kSecurityViolationAuditName = "security_violation";

// 会话心跳的运行参数默认值：测试可用 ServerConfig 覆盖为短时长。
inline constexpr std::int64_t kDefaultHeartbeatIntervalMs = 5000;
inline constexpr std::int64_t kDefaultHeartbeatTimeoutMs = 15000;

// 异步落库线程的批量写间隔（毫秒）：位置更新按此周期批量写 SQLite。
inline constexpr std::int64_t kPersistenceBatchMs = 20;

} // namespace game::server
