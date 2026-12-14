#include "game/domain/monster.hpp"

#include <algorithm>
#include <cstdlib>
#include <numeric>

namespace game::domain {

const MonsterTemplate* MonsterTable::find(MonsterId id) const {
    for (const auto& monster : monsters) {
        if (monster.id == id) return &monster;
    }
    return nullptr;
}

const char* monsterAiStateName(MonsterAiState state) {
    switch (state) {
    case MonsterAiState::Idle: return "idle";
    case MonsterAiState::Patrol: return "patrol";
    case MonsterAiState::Chase: return "chase";
    case MonsterAiState::Attack: return "attack";
    case MonsterAiState::Dead: return "dead";
    }
    return "unknown";
}

int monster_manhattan(std::int32_t ax, std::int32_t ay,
                      std::int32_t bx, std::int32_t by) {
    return std::abs(ax - bx) + std::abs(ay - by);
}

namespace {

// 选择距离当前位置最近的玩家；distance > radius 视为不可见。
const PlayerObservation* nearest_player(const std::vector<PlayerObservation>& players,
                                        std::int32_t x, std::int32_t y, int radius) {
    const PlayerObservation* best = nullptr;
    int best_distance = radius + 1;
    for (const auto& player : players) {
        const int distance = monster_manhattan(x, y, player.x, player.y);
        if (distance <= radius && distance < best_distance) {
            best = &player;
            best_distance = distance;
        }
    }
    return best;
}

// 朝目标移动一格：优先缩小曼哈顿距离更大的轴，避免斜向瞬移。
// 返回是否真的改变了位置。
bool step_toward(MonsterInstance& instance, std::int32_t tx, std::int32_t ty) {
    const int dx = tx - instance.x;
    const int dy = ty - instance.y;
    if (dx == 0 && dy == 0) return false;
    if (std::abs(dx) >= std::abs(dy)) {
        instance.x += (dx > 0) ? 1 : -1;
    } else {
        instance.y += (dy > 0) ? 1 : -1;
    }
    return true;
}

// 是否需要重新规划 A* 路径。重规划有成本，必须同时满足「确实需要」与
// 「冷却到期」：无路径/路径走完、地图版本变化（旧路径可能已穿墙）、
// 目标格漂移超过阈值。
//
// 追击与巡逻共用此判定：目标统一抽象为 (goal_x, goal_y)，
// 玩家追击传玩家格，巡逻传巡逻点/出生点格。
bool needs_repath(std::int32_t goal_x, std::int32_t goal_y,
                  const Pathfinder& pathfinder,
                  const MonsterPathMemory& memory,
                  std::uint64_t tick) {
    if (!memory.planned || memory.waypoints.empty()) return true;
    if (memory.cursor >= memory.waypoints.size()) return true;
    if (memory.grid_version != pathfinder.grid().version()) return true;
    const int drift = monster_manhattan(memory.goal_x, memory.goal_y,
                                        goal_x, goal_y);
    return drift >= kMonsterRepathDriftCells && tick >= memory.replan_tick;
}

// 沿 A* 路径走一步。路径由寻路器保证不穿墙（含禁止斜穿阻挡角）。
bool step_along_path(MonsterInstance& instance, MonsterPathMemory& memory) {
    // 跳过已站上的 waypoint：A* 路径第 0 点是规划时的起点。
    while (memory.cursor < memory.waypoints.size()) {
        const GridPos& wp = memory.waypoints[memory.cursor];
        if (wp.x != instance.x || wp.y != instance.y) break;
        ++memory.cursor;
    }
    if (memory.cursor >= memory.waypoints.size()) {
        memory.planned = false;
        return false;
    }
    const GridPos next = memory.waypoints[memory.cursor];
    instance.x = next.x;
    instance.y = next.y;
    ++memory.cursor;
    if (memory.cursor >= memory.waypoints.size()) memory.planned = false;
    return true;
}

void clear_path(MonsterPathMemory& memory) {
    memory.waypoints.clear();
    memory.cursor = 0;
    memory.planned = false;
    memory.degraded = false;
}

// 沿权威 A* 走向目标格，必要时重规划。追击与巡逻共用同一实现，
// 保证两类移动都不穿墙。
//
// 不可达/预算耗尽时本 tick 停下等重规划，绝不退化成直线 step_toward——
// 那正是「穿墙」缺陷的根因。返回本步是否真的移动。
bool follow_astar(MonsterInstance& instance,
                  std::int32_t goal_x, std::int32_t goal_y,
                  const Pathfinder& pathfinder,
                  MonsterPathMemory& memory,
                  std::uint64_t tick,
                  MonsterAction& action) {
    if (needs_repath(goal_x, goal_y, pathfinder, memory, tick)) {
        const GridPos start{instance.x, instance.y};
        const GridPos goal{goal_x, goal_y};
        const PathResult result = pathfinder.findPath(start, goal);
        action.path_replanned = true;
        action.path_degraded = result.degraded;
        memory.grid_version = pathfinder.grid().version();
        memory.goal_x = goal_x;
        memory.goal_y = goal_y;
        memory.replan_tick = tick + kMonsterRepathCooldownTicks;
        if (result.ok() && result.path.size() >= 2) {
            memory.waypoints = result.path;
            memory.cursor = 0;
            memory.planned = true;
        } else {
            // 目标落在墙里/越界/预算不足：不直线补步，原地等待下次重规划。
            clear_path(memory);
        }
    }
    if (memory.planned) return step_along_path(instance, memory);
    return false;
}

// 巡逻点是否可作为寻路终点：越界或阻挡地形都不可选。
// 选到墙里的巡逻点会让 A* 判为 InvalidTarget，怪物将原地抖动。
bool valid_patrol_goal(const Pathfinder& pathfinder,
                       std::int32_t x, std::int32_t y) {
    return pathfinder.grid().inBounds(x, y) && !pathfinder.grid().isBlocked(x, y);
}

} // namespace

MonsterAction advance_monster_ai(MonsterInstance& instance,
                                 const MonsterTemplate& templ,
                                 const std::vector<PlayerObservation>& players,
                                 std::uint64_t tick,
                                 Rng& rng,
                                 const Pathfinder* pathfinder,
                                 MonsterPathMemory* path_memory) {
    MonsterAction action;
    if (instance.state == MonsterAiState::Dead || instance.hp <= 0) {
        if (instance.state != MonsterAiState::Dead) {
            instance.state = MonsterAiState::Dead;
            action.state_changed = true;
        }
        return action;
    }

    const auto previous = instance.state;
    const std::uint64_t previous_target = instance.target_player;
    const auto* target = nearest_player(players, instance.x, instance.y,
                                        std::max(templ.aggro_radius, 1));

    // 目标丢失：回到 Idle，清理锁定与旧路径。
    if (target == nullptr) {
        instance.target_player = 0;
        if (path_memory != nullptr) clear_path(*path_memory);
        if (instance.state == MonsterAiState::Chase || instance.state == MonsterAiState::Attack) {
            instance.state = MonsterAiState::Idle;
        }
    } else {
        // 换了锁定目标：旧路径通向上一名玩家，必须作废后重新规划。
        if (previous_target != target->player_id && path_memory != nullptr) {
            clear_path(*path_memory);
        }
        instance.target_player = target->player_id;
        const int distance = monster_manhattan(instance.x, instance.y,
                                               target->x, target->y);
        if (distance <= std::max(templ.attack_range, 1)) {
            instance.state = MonsterAiState::Attack;
        } else {
            instance.state = MonsterAiState::Chase;
        }
    }

    switch (instance.state) {
    case MonsterAiState::Attack: {
        // 攻击冷却：到点才打，且必须仍有锁定目标。
        if (target != nullptr && tick >= instance.attack_ready_tick) {
            // 伤害在 [attack*0.8, attack*1.2] 之间浮动，确定性 RNG。
            const int low = std::max(1, static_cast<int>(templ.attack * 0.8));
            const int high = std::max(low, static_cast<int>(templ.attack * 1.2));
            action.attacked_player = target->player_id;
            action.attack_damage = rng.range_inclusive(low, high);
            const int cooldown_ticks = std::max(1, (templ.attack_cooldown_ms *
                                                   kLogicalTicksPerSecond) /
                                                      kMillisecondsPerLogicalSecond);
            instance.attack_ready_tick = tick + static_cast<std::uint64_t>(cooldown_ticks);
        }
        break;
    }
    case MonsterAiState::Chase: {
        if (target != nullptr) {
            const int steps = std::max(1, templ.move_tiles_per_tick);
            // 只有同时提供寻路器与路径记忆才走权威 A*；否则保持旧的格点贪心，
            // 兼容无地图的领域测试，也作为寻路不可用时的兜底。
            const bool use_astar = (pathfinder != nullptr && path_memory != nullptr);
            for (int i = 0; i < steps; ++i) {
                if (monster_manhattan(instance.x, instance.y, target->x, target->y) <=
                    std::max(templ.attack_range, 1)) {
                    break;
                }
                bool moved = false;
                if (use_astar) {
                    moved = follow_astar(instance, target->x, target->y,
                                         *pathfinder, *path_memory, tick, action);
                } else {
                    moved = step_toward(instance, target->x, target->y);
                }
                if (moved) action.moved = true;
            }
        }
        break;
    }
    case MonsterAiState::Idle:
    case MonsterAiState::Patrol: {
        // 巡逻：到达巡逻点后，等冷却到期再选一个新的附近目标。
        //
        // 重选节奏由 patrol_pick_tick 控制（与 AI 推进频率解耦）：
        // 若每次 AI 推进都重选，怪物永远走不到巡逻点，会原地抖动，
        // 并且让调用方认为「实体一直在变」，从而按最高频率推送快照。
        const bool at_patrol = instance.x == instance.patrol_x &&
                               instance.y == instance.patrol_y;
        if (at_patrol && tick >= instance.patrol_pick_tick) {
            const int radius = std::max(0, templ.patrol_radius);
            std::int32_t next_x = instance.home_x;
            std::int32_t next_y = instance.home_y;
            if (pathfinder != nullptr) {
                // 有权威地图：候选点必须可通行。选到墙/水里的巡逻点会让
                // A* 判为 InvalidTarget，怪物原地抖动且永远到不了。
                // 多次尝试后仍无可通行的点，就回退到出生点（刷怪时已保证可通行）。
                for (int attempt = 0; attempt < 8; ++attempt) {
                    const std::int32_t cx =
                        instance.home_x + rng.range_inclusive(-radius, radius);
                    const std::int32_t cy =
                        instance.home_y + rng.range_inclusive(-radius, radius);
                    if (valid_patrol_goal(*pathfinder, cx, cy)) {
                        next_x = cx;
                        next_y = cy;
                        break;
                    }
                }
            } else {
                // 无地图（领域夹具）：保持旧的随机选点语义。
                next_x = instance.home_x + rng.range_inclusive(-radius, radius);
                next_y = instance.home_y + rng.range_inclusive(-radius, radius);
            }
            // 目标变了：旧路径指向上一个巡逻点，必须作废后重新规划。
            if (next_x != instance.patrol_x || next_y != instance.patrol_y) {
                if (path_memory != nullptr) clear_path(*path_memory);
            }
            instance.patrol_x = next_x;
            instance.patrol_y = next_y;
            instance.state = MonsterAiState::Patrol;
            instance.patrol_pick_tick =
                tick + static_cast<std::uint64_t>(kPatrolRepickIntervalTicks);
        }

        // 单一目标：脱战回家优先于普通巡逻。旧实现在同一 tick 里先走
        // 巡逻再走回家（两步 + 两次 action.moved），既超步又让两条路径
        // 互相踩踏；合并为一个目标后，A* 路径全程一致。
        const bool returning_home =
            monster_manhattan(instance.x, instance.y, instance.home_x, instance.home_y) >
            std::max(templ.patrol_radius, 1) + 2;
        const std::int32_t goal_x = returning_home ? instance.home_x : instance.patrol_x;
        const std::int32_t goal_y = returning_home ? instance.home_y : instance.patrol_y;

        if (goal_x != instance.x || goal_y != instance.y) {
            bool moved = false;
            if (pathfinder != nullptr && path_memory != nullptr) {
                // 巡逻也走权威 A*：墙后的巡逻点沿路径绕行，不沿直线穿墙。
                moved = follow_astar(instance, goal_x, goal_y,
                                     *pathfinder, *path_memory, tick, action);
            } else {
                moved = step_toward(instance, goal_x, goal_y);
            }
            if (moved) action.moved = true;
        }
        break;
    }
    case MonsterAiState::Dead:
        break;
    }

    action.to_x = instance.x;
    action.to_y = instance.y;
    action.state_changed = (instance.state != previous);
    return action;
}

std::vector<RolledDrop> roll_monster_drops(const MonsterTemplate& templ, Rng& rng) {
    std::vector<RolledDrop> result;
    std::vector<const DropEntry*> hit;
    std::vector<int> weights;
    for (const auto& entry : templ.drops) {
        if (entry.item_template == 0 || entry.weight <= 0) continue;
        if (!rng.chance(entry.chance_per_mille)) continue;
        hit.push_back(&entry);
        weights.push_back(std::max(1, entry.weight));
    }
    if (hit.empty()) return result;

    // 按权重取一项。
    const int total = std::accumulate(weights.begin(), weights.end(), 0);
    int pick = rng.range_inclusive(0, std::max(0, total - 1));
    std::size_t chosen = hit.size() - 1;
    for (std::size_t i = 0; i < weights.size(); ++i) {
        if (pick < weights[i]) {
            chosen = i;
            break;
        }
        pick -= weights[i];
    }
    const DropEntry& entry = *hit[chosen];
    RolledDrop drop;
    drop.item_template = entry.item_template;
    drop.quantity = rng.range_inclusive(std::max(1, entry.min_quantity),
                                        std::max(std::max(1, entry.min_quantity),
                                                 entry.max_quantity));
    result.push_back(drop);
    return result;
}

} // namespace game::domain
