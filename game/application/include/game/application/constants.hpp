#pragma once

// 应用用例层的结构性常量。
// 这里只放「算法/协议衔接」常量，不放可调平衡数值；平衡数值仍来自 config/game/*.json。
// 本文件按 basename 被 tools/check_hardcoded_numbers.sh 豁免。

#include <cstdint>
#include <string_view>

#include "game/domain/value_types.hpp"

namespace game::application {

inline constexpr std::uint64_t kBroadcastToAll = 0;

// 逻辑帧 60Hz：把毫秒冷却换算成 tick 时使用的固定换算基数。
inline constexpr int kTicksPerSecond = 60;
inline constexpr int kMillisecondsPerSecond = 1000;
inline constexpr int kMinimumCooldownTicks = 1;

// 运行时缺省值：新登录玩家的基础魔法值。
inline constexpr int kDefaultMaxMp = 100;

// 交互距离与聊天长度（与协议上限对齐的结构性约束）。
inline constexpr int kPickupRange = 2;
inline constexpr int kMaximumChatTextLength = 256;

// 怪物出生点布局算法常量（结构性，不是平衡数值）：按模板 ID 取模错开出生格。
inline constexpr std::int32_t kMonsterSpawnStride = 10;
// 出生点落在阻挡格时，螺旋搜索最近可通行格的最大曼哈顿半径。
inline constexpr int kMonsterSpawnSearchRadius = 32;

// 怪物死亡后重生的 tick 数（60 tick/s 下约 5 秒）。
inline constexpr std::uint64_t kMonsterRespawnTicks = 300;
// 怪物 AI 推进与权威实体快照的间隔（tick）。10Hz：客户端对实体位置做插值
// （render_x 向 target_x 渐进逼近）；配合下面的轮转投递后，单 tick 的
// 实体消息数已与在线人数解耦，无需再靠降频换带宽。
inline constexpr std::uint64_t kEntitySnapshotIntervalTicks = 6;
// 玩家能看到怪物的曼哈顿距离阈值（超过则不推送实体快照）。
inline constexpr int kEntityViewRadius = 12;
// 权威实体信息的目标刷新窗口（tick）。窗口内的观察者会被轮转分批投递，
// 保证每个能看到怪物的玩家最迟在该窗口内拿到一次刷新。
//
// 为什么需要轮转而不是「有观察者就全发」：500 人同屏时能看见怪物的玩家
// 可能上百，一次性全发会让单个 tick 产生上百条消息，把广播阶段推到
// 25ms（超出 16.6ms 预算，容量门禁直接失败）。轮转投递把每 tick 的消息数
// 压到 ceil(观察者数 / 窗口内批次数)，与总人数无关；观察者少时每批只有
// 1 人，刷新频率自动回到全速。
inline constexpr std::uint64_t kEntityRefreshWindowTicks = 120;
// 单个 AI tick 内最多投递多少条实体消息（广播预算硬上限）。
// 超出部分顺延到后续 tick——宁可让个别玩家晚一点收到位置，也不能让
// 单帧广播耗时越过 16.6ms 帧预算（那会拖累所有玩家的移动同步）。
inline constexpr std::size_t kEntitySnapshotBudgetPerTick = 48;

// 国战目标占领的每次贡献步进；占领门槛来自配置表。
inline constexpr int kObjectiveProgressStep = 1;

// 测试/演示世界的初始实体数量。
inline constexpr int kSeedMonsterCount = 2;
inline constexpr int kSeedDropCount = 1;
// 与 config/game/quests.json 的主线任务目标保持一致。
inline constexpr game::domain::TemplateId kSeedMonsterTemplateBase = 1001;
inline constexpr int kSeedMonsterLevel = 1;
inline constexpr int kSeedMonsterHp = 12;
inline constexpr int kSeedMonsterAttack = 8;
inline constexpr int kSeedMonsterDefense = 2;
inline constexpr int kSeedDropTemplateIndex = 0;
inline constexpr game::domain::TemplateId kSeedWarObjectiveId = 1;
inline constexpr int kSeedCaptureKillsRequired = 3;
inline constexpr int kSeedCaptureScore = 50;
inline constexpr int kSeedObjectiveKillScore = 20;

// 国战结算：胜方每点贡献的银两奖励，平局/败方按胜方的一半向下取整。
inline constexpr std::int64_t kWarRewardSilverPerContribution = 2;

// 国战 wire 字符串：与 game/protocol 的枚举白名单保持一致。
inline constexpr std::string_view kPhaseIdle = "idle";
inline constexpr std::string_view kPhaseSignup = "signup";
inline constexpr std::string_view kPhaseBattle = "battle";
inline constexpr std::string_view kPhaseSettled = "settled";
inline constexpr std::string_view kOwnerNeutral = "neutral";
inline constexpr std::string_view kWarWinnerDraw = "draw";
inline constexpr std::string_view kOwnerWei = "wei";
inline constexpr std::string_view kOwnerShu = "shu";
inline constexpr std::string_view kOwnerWu = "wu";
inline constexpr std::string_view kWarActionAttack = "attack";
inline constexpr std::string_view kWarActionCapture = "capture";
inline constexpr std::string_view kWarActionAssist = "assist";

} // namespace game::application
