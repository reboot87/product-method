#pragma once

// 协议常量：与「游戏平衡数值」严格区分。
//
// 这里的数值是协议层的结构性约束（字段长度上限、ID 位宽、坐标范围），
// 不是可热更的平衡性参数，因此不放入 config/game/*.json。
// tools/check_hardcoded_numbers.sh 按 basename=constants.hpp 豁免本文件，
// 与 game/domain/include/game/domain/constants.hpp 同一约定。
//
// 为什么放在协议层而不是配置表：
//   * 字段上限是「协议实现能安全承载多大」的边界，与具体玩法平衡无关；
//   * 它们必须与校验代码编译在一起，改一处即生效，不存在配置漂移窗口；
//   * 客户端与服务端共享同一份定义，避免双方上限不一致导致解析失败。

#include <cstddef>
#include <cstdint>

namespace game::protocol {

// ---- 字符串字段上限（字节数，防内存滥用）----
inline constexpr std::size_t kMaxAccountLength = 64;
inline constexpr std::size_t kMaxTokenLength = 256;
inline constexpr std::size_t kMaxChatTextLength = 256;
inline constexpr std::size_t kMaxPlayerNameLength = 32;
inline constexpr std::size_t kMaxReasonLength = 128;
inline constexpr std::size_t kMaxChannelLength = 16;
inline constexpr std::size_t kMaxBuildLength = 32;
inline constexpr std::size_t kMaxVersionStringLength = 15;

// ---- 数值精度边界 ----
// 协议的 JSON 编解码用双精度浮点承载整数，只有 |v| <= 2^53-1 的整数才能
// 无损往返。超过该范围的 ID 在编解码后会改变取值，因此协议层显式封顶，
// 而不是等到线上出现「偶发 ID 错位」才排查。
//
// 上限进一步收紧到 2^40-1（1099511627775），原因有二：
//   1) 双精度对 2^40 以内的整数逐个精确表示，往返无损；
//   2) 序列化时该量级仍以十进制整数文本输出，不会退化成科学计数法。
// 1.1e12 个实体 ID 对单服生命周期而言远超实际需要。
inline constexpr std::int64_t kMaxSafeJsonInteger = 1099511627775LL;
inline constexpr std::int64_t kMaxUint32Value = 4294967295LL;

// ---- 世界坐标范围 ----
// 以地图原点为中心的有界整数坐标，越界即判定为非法移动请求。
inline constexpr std::int64_t kMinWorldCoordinate = -1000000;
inline constexpr std::int64_t kMaxWorldCoordinate = 1000000;

// ---- 伤害与数值结算边界 ----
inline constexpr std::int64_t kMinDamageValue = 0;
inline constexpr std::int64_t kMaxDamageValue = 100000000;
inline constexpr std::int64_t kMinAmountValue = 0;
inline constexpr std::int64_t kMaxAmountValue = 1000000000000LL;
inline constexpr std::int64_t kMinQuantityValue = 0;
inline constexpr std::int64_t kMaxQuantityValue = 1000000;
inline constexpr std::int64_t kMinLevelValue = 0;
inline constexpr std::int64_t kMaxLevelValue = 1000;

// ---- 模板 ID 上限 ----
// 对应领域层 TemplateId 的 32 位宽度，保留余量。
inline constexpr std::int64_t kMaxTemplateId = 65535;

// ---- 实体 ID ----
// EntityId 为 64 位，但受 JSON 精度约束封顶到 2^53-1。
inline constexpr std::int64_t kMinEntityId = 0;
inline constexpr std::int64_t kMaxEntityId = kMaxSafeJsonInteger;

// ---- 逻辑帧与时间戳 ----
inline constexpr std::int64_t kMaxTick = kMaxSafeJsonInteger;
inline constexpr std::int64_t kMaxTimestampMs = 4102444800000LL;  // 2100-01-01
// ---- 逻辑帧率边界（tick/s）----
inline constexpr std::int64_t kMinTickRate = 1;
inline constexpr std::int64_t kMaxTickRate = 240;

// ---- 世界地图结构上限（map.snapshot）----
// 与 config/game/map.json 的 256×256 地图留出数量级余量，防止畸形快照
// 触发超大数组分配；不是可热更的平衡数值。
inline constexpr std::int64_t kMaxMapDimension = 4096;
inline constexpr std::int64_t kMaxTerrainKindValue = 255;

// ---- 数组字段元素数量上限 ----
inline constexpr std::size_t kMaxArrayCount = 512;

// ---- 背包槽位上限 ----
inline constexpr std::int64_t kMinInventoryCapacity = 0;
inline constexpr std::int64_t kMaxInventoryCapacity = 200;

// ---- 装备星级上限 ----
inline constexpr std::int64_t kMinStarValue = 1;
inline constexpr std::int64_t kMaxStarValue = 15;

} // namespace game::protocol
