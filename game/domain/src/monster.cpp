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

} // namespace

MonsterAction advance_monster_ai(MonsterInstance& instance,
                                 const MonsterTemplate& templ,
                                 const std::vector<PlayerObservation>& players,
                                 std::uint64_t tick,
                                 Rng& rng) {
    MonsterAction action;
    if (instance.state == MonsterAiState::Dead || instance.hp <= 0) {
        if (instance.state != MonsterAiState::Dead) {
            instance.state = MonsterAiState::Dead;
            action.state_changed = true;
        }
        return action;
    }

    const auto previous = instance.state;
    const auto* target = nearest_player(players, instance.x, instance.y,
                                        std::max(templ.aggro_radius, 1));

    // 目标丢失：回到 Idle，清理锁定。
    if (target == nullptr) {
        instance.target_player = 0;
        if (instance.state == MonsterAiState::Chase || instance.state == MonsterAiState::Attack) {
            instance.state = MonsterAiState::Idle;
        }
    } else {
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
            for (int i = 0; i < steps; ++i) {
                if (monster_manhattan(instance.x, instance.y, target->x, target->y) <=
                    std::max(templ.attack_range, 1)) {
                    break;
                }
                if (step_toward(instance, target->x, target->y)) {
                    action.moved = true;
                }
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
            instance.patrol_x = instance.home_x + rng.range_inclusive(-radius, radius);
            instance.patrol_y = instance.home_y + rng.range_inclusive(-radius, radius);
            instance.state = MonsterAiState::Patrol;
            instance.patrol_pick_tick =
                tick + static_cast<std::uint64_t>(kPatrolRepickIntervalTicks);
        }
        if (instance.state == MonsterAiState::Patrol) {
            if (step_toward(instance, instance.patrol_x, instance.patrol_y)) {
                action.moved = true;
            }
        }
        // 脱战回归：离出生点过远时优先回家。
        if (monster_manhattan(instance.x, instance.y, instance.home_x, instance.home_y) >
            std::max(templ.patrol_radius, 1) + 2) {
            step_toward(instance, instance.home_x, instance.home_y);
            action.moved = true;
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
