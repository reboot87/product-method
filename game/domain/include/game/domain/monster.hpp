#pragma once

// 怪物领域模型：配置驱动的怪物模板、运行时实体、确定性 AI 状态机与掉落表。
// 纯逻辑、无 IO、无网络、无 SDL——所有随机走注入的 Rng，可在单测中复现。
//
// AI 状态机（方案 6.1「逻辑帧单线程」）：
//   Idle --发现玩家(视野内)--> Chase --进入攻击距离--> Attack
//   Attack --目标脱离/死亡--> Chase/Idle
//   任一状态 hp<=0 --> Dead（掉落结算由应用用例层负责，领域层只算状态）
// 状态推进是纯函数式：给定当前实体、可见玩家快照、规则与随机源，返回下一状态与动作。
// 服务端在逻辑帧内逐 tick 调用，保证确定性与可复盘。

#include <cstdint>
#include <string>
#include <vector>

#include "game/domain/pathfinding.hpp"
#include "game/domain/rng.hpp"
#include "game/domain/value_types.hpp"

namespace game::domain {

// 掉落表条目：命中一个模板，附带数量区间与千分比权重。
struct DropEntry {
    TemplateId item_template{0};   // 掉落的装备模板 ID
    int min_quantity{1};
    int max_quantity{1};
    // 权重（相对值，>0）。roll 时按权重在命中集合内取一项。
    int weight{100};
    // 该条目自身的触发概率（千分比）。1000 表示命中后必掉。
    int chance_per_mille{1000};
};

// 怪物模板（config/game/monsters.json 的一条）。
struct MonsterTemplate {
    MonsterId id{0};
    std::string name;
    int level{1};
    int max_hp{20};
    int attack{5};
    int defense{1};
    // 经验/银两奖励：击杀时结算给玩家。
    int experience_reward{10};
    int silver_reward{2};
    // AI 参数。
    int aggro_radius{6};      // 发现玩家的曼哈顿距离
    int attack_range{1};      // 进入攻击的曼哈顿距离
    int attack_cooldown_ms{1500};
    int move_tiles_per_tick{0};  // 每 tick 移动的格数（0 表示每 2 tick 走 1 格）
    // 巡逻半径：Idle 时在出生点附近游走的最大曼哈顿距离。
    int patrol_radius{3};
    std::vector<DropEntry> drops;
};

// 一套怪物模板表。
struct MonsterTable {
    std::vector<MonsterTemplate> monsters;

    const MonsterTemplate* find(MonsterId id) const;
};

// AI 状态。
enum class MonsterAiState : std::uint8_t {
    Idle = 0,
    Patrol,
    Chase,
    Attack,
    Dead,
};

const char* monsterAiStateName(MonsterAiState state);

// 运行时怪物实体（逻辑帧内单线程访问）。
struct MonsterInstance {
    std::uint64_t entity_id{0};   // 场景实体 ID（与玩家共用 ID 空间）
    MonsterId template_id{0};
    int hp{0};
    int max_hp{0};
    std::int32_t x{0};
    std::int32_t y{0};
    // 出生点：Idle/Patrol 围绕此点游走，脱战后回归。
    std::int32_t home_x{0};
    std::int32_t home_y{0};
    MonsterAiState state{MonsterAiState::Idle};
    // 当前锁定的玩家（0 表示无目标）。
    std::uint64_t target_player{0};
    // 攻击冷却截止 tick。
    std::uint64_t attack_ready_tick{0};
    // 巡逻目标点。
    std::int32_t patrol_x{0};
    std::int32_t patrol_y{0};
    // 下次允许重选巡逻点的 tick。
    //
    // 为什么需要它：巡逻点重选必须与 AI 推进频率解耦。若用「tick % N == 0」
    // 判定，AI 每 6 帧推进一次时 N 取 3 会导致每次推进都重选目标——
    // 怪物永远走不到巡逻点，一直在原地抖动，同时让「实体有变化」恒为真，
    // 迫使服务端按最高频率推送实体快照。
    std::uint64_t patrol_pick_tick{0};
};

// 怪物追击的目标漂移阈值：目标格移动达到该曼哈顿距离才允许重规划，
// 避免玩家每走一格就触发一次 A*。
inline constexpr int kMonsterRepathDriftCells = 2;
// 重规划冷却（逻辑 tick）。AI 每 kEntitySnapshotIntervalTicks 推进一次，
// 该值保证最小重规划间隔，防止同帧多只怪物同时把 tick 预算吃满。
inline constexpr std::uint64_t kMonsterRepathCooldownTicks = 12;

// A* 追击的路径记忆。
//
// 为什么独立于 MonsterInstance：应用层每 tick 用 MonsterState 临时构造一个
// MonsterInstance 再回写，路径必须跨多次推进存活，因此由调用方持有并显式
// 传入。pathfinder / path_memory 任一为空时退化为旧的格点贪心追击，保持
// 无地图的领域测试与无地图夹具兼容。
struct MonsterPathMemory {
    // 最近一次 A* 路径（含起点）；cursor 指向下一个待走 waypoint。
    std::vector<GridPos> waypoints;
    std::size_t cursor{0};
    // 规划时的目标格与地图版本；版本变化使旧路径立即失效。
    std::int32_t goal_x{0};
    std::int32_t goal_y{0};
    std::uint64_t grid_version{0};
    // 下次允许因目标漂移而重规划的 tick。
    std::uint64_t replan_tick{0};
    // 是否持有有效路径；false 表示下次推进需要重新规划。
    bool planned{false};
    // 最近一次规划是否降级（预算不足/目标不可达）。
    bool degraded{false};
};

// AI 推进所需的外部输入：一个可见玩家的位置/等级快照（由服务端从 AOI/会话装配）。
struct PlayerObservation {
    std::uint64_t player_id{0};
    std::int32_t x{0};
    std::int32_t y{0};
    int level{0};
};

// 一次 AI 推进产出的动作。服务端据此广播位置/伤害消息。
struct MonsterAction {
    bool moved{false};
    std::int32_t to_x{0};
    std::int32_t to_y{0};
    // 攻击了目标玩家（>0 时为玩家 ID）。
    std::uint64_t attacked_player{0};
    int attack_damage{0};
    bool state_changed{false};
    // 本次推进是否触发 A* 重规划 / 是否降级（供指标记录；无 A* 时恒为 false）。
    bool path_replanned{false};
    bool path_degraded{false};
};

// 逐 tick 推进单只怪物 AI。纯逻辑：只修改 instance，返回本 tick 动作。
// players 为当前可见玩家快照；rng 用于巡逻选址（确定性种子）。
//
// pathfinder/path_memory 均为可选：同时非空时 Chase 走服务端权威 A* 路径，
// 否则退化为原来的格点贪心追击（无地图的领域测试无需提供）。
MonsterAction advance_monster_ai(MonsterInstance& instance,
                                 const MonsterTemplate& templ,
                                 const std::vector<PlayerObservation>& players,
                                 std::uint64_t tick,
                                 Rng& rng,
                                 const Pathfinder* pathfinder = nullptr,
                                 MonsterPathMemory* path_memory = nullptr);

// 击杀掉落：按掉落表 roll，返回 (模板ID, 数量) 列表。
// 每个条目先按 chance_per_mille 判定，命中项再按 weight 加权取一个。
// 空掉落表返回空列表；同一 rng 种子必得同一结果。
struct RolledDrop {
    TemplateId item_template{0};
    int quantity{1};
};
std::vector<RolledDrop> roll_monster_drops(const MonsterTemplate& templ, Rng& rng);

// 曼哈顿距离（AI 与战斗距离统一口径，与 cast_skill 一致）。
int monster_manhattan(std::int32_t ax, std::int32_t ay,
                      std::int32_t bx, std::int32_t by);

} // namespace game::domain
