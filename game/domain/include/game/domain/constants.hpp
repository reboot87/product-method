#pragma once

// 算法常量：与「游戏平衡数值」严格区分。
//
// 区别：
// - 游戏平衡数值（伤害系数、升星消耗、官职门槛）→ config/game/*.json，可热更。
// - 算法常量（千分比基准、哈希乘数、随机算法魔数）→ 本文件，编译期固定，
//   它们不是可调参数，改动会改变算法语义而非平衡性。
//
// tools/check_hardcoded_numbers.sh 对本文件豁免。

#include <cstddef>
#include <cstdint>

namespace game::domain {

// 千分比基准：1000 = 100%。
inline constexpr int kPerMille = 1000;

// 装备部位数量（武器/头盔/衣服/项链/戒指×2/鞋子/护腕/腰带/坐骑）。
inline constexpr std::size_t kEquipmentSlotCount = 10;

// 属性种类数量。
inline constexpr std::size_t kStatCount = 10;

// 品质数量（白/蓝/黄/绿/紫）。
inline constexpr std::size_t kQualityCount = 5;

// 职业数量（战士/法师/弓手/仙/召唤）。
inline constexpr std::size_t kClassCount = 5;

// 国家数量（魏/蜀/吴，不含中立）。
inline constexpr std::size_t kNationCount = 3;

// SplitMix64 随机算法常量（Steele et al. 2014）。
inline constexpr std::uint64_t kSplitMixGamma = 0x9E3779B97F4A7C15ULL;
inline constexpr std::uint64_t kSplitMixMul1 = 0xBF58476D1CE4E5B9ULL;
inline constexpr std::uint64_t kSplitMixMul2 = 0x94D049BB133111EBULL;
inline constexpr int kSplitMixShift1 = 30;
inline constexpr int kSplitMixShift2 = 27;
inline constexpr int kSplitMixShift3 = 31;

// A* 八方向移动代价：直向 1000，斜向 1414（sqrt(2) 的千分比近似）。
inline constexpr int kStepCostStraight = 1000;
inline constexpr int kStepCostDiagonal = 1414;

// octile 启发函数系数：斜向额外代价 414（(sqrt2 - 1) 的千分比近似）。
inline constexpr int kHeuristicDiagonalFactor = 414;

// A* 搜索预算与稀疏节点表预留（算法常量，不是平衡数值）。
inline constexpr int kDefaultPathNodeBudget = 4000;
inline constexpr std::size_t kPathNodeReserveMultiplier = 8;
inline constexpr std::size_t kPathNodeReserveSlack = 16;

// 缓存哈希乘数（标准字符串哈希惯例）。
inline constexpr std::size_t kHashMultiplier = 31;

// ---- 配置缺省兜底值 ----
// 这些是「配置文件缺失该项时」使用的兜底，保证加载器不因单项缺失而崩溃。
// 权威值始终来自 config/game/*.json；生产配置中不存在这些兜底路径。
inline constexpr int kMaxStar = 15;
inline constexpr int kMaxRefine = 10;
inline constexpr int kRefinePerMille = 50;
inline constexpr int kMaxLevel = 100;
inline constexpr int kDefaultAttributePointsPerLevel = 5;
inline constexpr int kDefaultSkillPointsPerLevel = 1;

// 战斗规则缺省值（config/game/combat.json 缺失单项时兜底）。
inline constexpr int kDefaultMinVariance = 900;
inline constexpr int kDefaultMaxVariance = 1100;
inline constexpr int kDefaultCritMultiplier = 1500;
inline constexpr int kDefaultMinDamage = 1;
inline constexpr int kDefaultBaseHit = 950;
inline constexpr int kDefaultMaxDefenseReduction = 800;
inline constexpr int kDefaultLevelPenalty = 50;

// 国战规则缺省值（config/game/war.json 缺失单项时兜底）。
inline constexpr int kDefaultContributionToScore = 1;
inline constexpr int kDefaultKillScore = 10;
inline constexpr int kDefaultAssistScore = 5;
inline constexpr int kDefaultKillContribution = 10;
inline constexpr int kDefaultAssistContribution = 3;
inline constexpr int kDefaultOfficeSoldier = 100;
inline constexpr int kDefaultOfficeCaptain = 500;
inline constexpr int kDefaultOfficeGeneral = 2000;
inline constexpr int kDefaultOfficeKing = 10000;

// 时间换算结构性常量（毫秒 <-> 逻辑帧 tick，逻辑帧为 60Hz）。
inline constexpr int kMillisecondsPerLogicalSecond = 1000;
inline constexpr int kLogicalTicksPerSecond = 60;

// 怪物巡逻点重选冷却（逻辑帧）。60 帧 = 1 秒。
//
// 与 AI 推进频率解耦：AI 状态机本身每 6 帧推进一次，若重选也按这个节奏走，
// 怪物会永远走不到巡逻点而原地抖动，并把「实体有变化」永远置真。
inline constexpr std::uint64_t kPatrolRepickIntervalTicks = 60;

// 怪物追击重规划：目标漂移阈值（曼哈顿格）与重规划冷却（逻辑 tick）。
// AI 每 6 帧推进一次，12 帧冷却保证最小重规划间隔，避免同帧多只怪物
// 同时把单帧寻路预算吃满。
inline constexpr int kMonsterRepathDriftCells = 2;
inline constexpr std::uint64_t kMonsterRepathCooldownTicks = 12;

} // namespace game::domain
