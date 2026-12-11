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
