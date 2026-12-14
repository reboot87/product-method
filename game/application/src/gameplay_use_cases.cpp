#include "game/application/gameplay_use_cases.hpp"

#include <algorithm>
#include <cstdlib>
#include <utility>

#include "game/application/constants.hpp"
#include "game/domain/enum_names.hpp"
#include "game/domain/value_types.hpp"

namespace game::application {

namespace {

fw::Json number(std::int64_t value) {
    return fw::Json(static_cast<double>(value));
}

fw::Json number(std::uint64_t value) {
    return fw::Json(static_cast<double>(value));
}

fw::Json string(std::string_view value) {
    return fw::Json(std::string(value));
}

// 收集"看得见指定位置实体"的玩家 ID 列表（曼哈顿距离 <= 视野半径）。
// 用于把战斗伤害等实体相关消息按可见范围投递，而不是全体广播——
// 500 人同屏时后者会让每次攻击产生 500 条消息与 500 次 JSON 解析。
std::vector<std::uint64_t> collect_visible_players(
    const std::vector<game::domain::PlayerObservation>& players,
    std::int32_t x,
    std::int32_t y) {
    std::vector<std::uint64_t> result;
    result.reserve(8);
    for (const auto& observation : players) {
        const int distance = std::abs(static_cast<int>(observation.x) -
                                      static_cast<int>(x)) +
                             std::abs(static_cast<int>(observation.y) -
                                      static_cast<int>(y));
        if (distance <= kEntityViewRadius) {
            result.push_back(observation.player_id);
        }
    }
    return result;
}

std::string_view phase_name(game::domain::WarPhase phase) {
    switch (phase) {
    case game::domain::WarPhase::Idle:
        return kPhaseIdle;    case game::domain::WarPhase::Signup:
        return kPhaseSignup;
    case game::domain::WarPhase::Battle:
        return kPhaseBattle;
    case game::domain::WarPhase::Settling:
    case game::domain::WarPhase::Closed:
        return kPhaseSettled;
    default:
        return kPhaseIdle;
    }
}

std::string_view nation_name(game::domain::Nation nation) {
    switch (nation) {
    case game::domain::Nation::Wei:
        return kOwnerWei;
    case game::domain::Nation::Shu:
        return kOwnerShu;
    case game::domain::Nation::Wu:
        return kOwnerWu;
    default:
        return kOwnerNeutral;
    }
}

int nation_score(const game::domain::WarState& state, game::domain::Nation nation) {
    for (const auto& entry : state.nations) {
        if (entry.nation == nation) {
            return entry.score;
        }
    }
    return 0;
}

game::server::EquipmentRecord to_record(const game::domain::EquipmentInstance& instance) {
    game::server::EquipmentRecord record;
    record.item_id = instance.instanceId;
    record.template_id = instance.templateId;
    record.slot = static_cast<std::uint8_t>(instance.slot);
    record.star = static_cast<std::uint8_t>(instance.star);
    record.refine = static_cast<std::uint8_t>(instance.refine);
    record.quantity = 1;
    return record;
}

game::domain::EquipmentInstance to_instance(const game::server::EquipmentRecord& record,
                                            const game::domain::EquipmentTemplate& templ) {
    game::domain::EquipmentInstance instance;
    instance.instanceId = record.item_id;
    instance.templateId = record.template_id;
    instance.star = record.star;
    instance.refine = record.refine;
    instance.slot = templ.slot;
    instance.quality = templ.quality;
    instance.setId = templ.setId;
    return instance;
}

int cooldown_ticks(int cooldown_ms) {
    if (cooldown_ms <= 0) {
        return 0;
    }
    const int ticks = (cooldown_ms * kTicksPerSecond) / kMillisecondsPerSecond;
    return std::max(ticks, kMinimumCooldownTicks);
}

} // namespace

GameplayUseCases::GameplayUseCases(GameplayTables tables, game::domain::Rng& rng)
    : tables_(tables), rng_(rng) {}

UseCaseOutcome GameplayUseCases::fail(std::string reason) {
    UseCaseOutcome outcome;
    outcome.reason = std::move(reason);
    return outcome;
}

void GameplayUseCases::seed_world() {
    state_.monsters.clear();
    state_.drops.clear();
    state_.runtimes.clear();
    state_.quest_progress.clear();
    state_.settled.reset();
    state_.war_started_ms = 0;
    state_.next_entity_id = 1;
    state_.entity_dirty = false;

    // 配置驱动：每个怪物模板在出生点附近生成 kSeedMonsterCount 只，
    // 保证玩家一登录就能在视野内找到可击杀目标（M5 验收链前置）。
    if (tables_.monsters != nullptr) {
        for (const auto& templ : tables_.monsters->monsters) {
            for (int index = 0; index < kSeedMonsterCount; ++index) {
                MonsterState monster;
                monster.id = state_.next_entity_id++;
                monster.template_id = templ.id;
                monster.level = templ.level;
                monster.hp = templ.max_hp;
                monster.max_hp = templ.max_hp;
                monster.attack = templ.attack;
                monster.defense = templ.defense;
                monster.experience_reward = templ.experience_reward;
                monster.silver_reward = templ.silver_reward;
                // 首个模板靠近出生点，后续模板依次错开，避免全部堆叠。
                // 有权威地图时以 map.json 的出生点为基准（旧行为等价于出生点
                // 在 (0,0)：首只怪落在对角 1 格）；无地图时回退到编号偏移，
                // 兼容不加载配置的领域夹具。
                const std::int32_t offset =
                    static_cast<std::int32_t>(templ.id % kMonsterSpawnStride) +
                    static_cast<std::int32_t>(index);
                const std::int32_t base_x = tables_.world_map != nullptr
                                                ? tables_.world_map->spawn().x : 0;
                const std::int32_t base_y = tables_.world_map != nullptr
                                                ? tables_.world_map->spawn().y : 0;
                monster.x = base_x + offset;
                monster.y = base_y + offset;
                // 出生点必须落在可通行地形：按曼哈顿半径螺旋搜索最近空地。
                // 旧实现只沿对角线找，出生点被墙挡在对角方向时会一直找不到；
                // 螺旋遍历覆盖整圈，保证刷在水/墙/密林里的怪能落到最近陆地。
                if (tables_.world_map != nullptr &&
                    tables_.world_map->is_blocked(monster.x, monster.y)) {
                    const std::int32_t origin_x = monster.x;
                    const std::int32_t origin_y = monster.y;
                    bool found = false;
                    for (int radius = 1;
                         radius <= kMonsterSpawnSearchRadius && !found; ++radius) {
                        for (int dy = -radius; dy <= radius && !found; ++dy) {
                            for (int dx = -radius; dx <= radius && !found; ++dx) {
                                // 只取曼哈顿环上的点，避免重复扫内圈。
                                if (std::abs(dx) + std::abs(dy) != radius) continue;
                                const std::int32_t cx = origin_x + dx;
                                const std::int32_t cy = origin_y + dy;
                                if (tables_.world_map->in_bounds(cx, cy) &&
                                    !tables_.world_map->is_blocked(cx, cy)) {
                                    monster.x = cx;
                                    monster.y = cy;
                                    found = true;
                                }
                            }
                        }
                    }
                }
                monster.home_x = monster.x;
                monster.home_y = monster.y;
                monster.patrol_x = monster.x;
                monster.patrol_y = monster.y;
                monster.ai_state = game::domain::MonsterAiState::Idle;
                state_.monsters.emplace(monster.id, monster);
            }
        }
    } else {
        // 无怪物配置时回退到结构性种子（仅供不加载配置的领域用例测试）。
        for (int index = 0; index < kSeedMonsterCount; ++index) {
            MonsterState monster;
            monster.id = state_.next_entity_id++;
            monster.template_id = kSeedMonsterTemplateBase +
                                  static_cast<game::domain::TemplateId>(index);
            monster.level = kSeedMonsterLevel;
            monster.hp = kSeedMonsterHp;
            monster.max_hp = kSeedMonsterHp;
            monster.x = index + 1;
            monster.y = index + 1;
            monster.home_x = monster.x;
            monster.home_y = monster.y;
            monster.patrol_x = monster.x;
            monster.patrol_y = monster.y;
            monster.attack = kSeedMonsterAttack;
            monster.defense = kSeedMonsterDefense;
            state_.monsters.emplace(monster.id, monster);
        }
    }

    // 仅无怪物配置时保留初始掉落种子（旧用例夹具依赖）；
    // 配置驱动模式下掉落完全由击杀掉落表产生。
    if (tables_.monsters == nullptr && tables_.equipment_templates != nullptr &&
        !tables_.equipment_templates->empty()) {
        DropState drop;
        drop.id = state_.next_entity_id++;
        drop.template_id = (*tables_.equipment_templates)[kSeedDropTemplateIndex].id;
        drop.x = kSeedDropTemplateIndex;
        drop.y = kSeedDropTemplateIndex;
        state_.drops.emplace(drop.id, drop);
    }

    state_.war.phase = game::domain::WarPhase::Battle;
    state_.war.objectives.clear();
    if (tables_.war_objectives != nullptr && !tables_.war_objectives->empty()) {
        state_.war.objectives = *tables_.war_objectives;
    } else {
        game::domain::WarObjective objective;
        objective.id = kSeedWarObjectiveId;
        objective.name = "seed objective";
        objective.owner = game::domain::Nation::Neutral;
        objective.captureKillsRequired = kSeedCaptureKillsRequired;
        objective.captureScore = kSeedCaptureScore;
        objective.killScore = kSeedObjectiveKillScore;
        state_.war.objectives.push_back(objective);
    }
    state_.war.nations.clear();
    for (game::domain::Nation nation : {game::domain::Nation::Wei,
                                        game::domain::Nation::Shu,
                                        game::domain::Nation::Wu}) {
        game::domain::NationWarState entry;
        entry.nation = nation;
        state_.war.nations.push_back(entry);
    }
}

const game::domain::EquipmentTemplate* GameplayUseCases::find_equipment_template(
    game::domain::TemplateId template_id) const {
    if (tables_.equipment_templates == nullptr) {
        return nullptr;
    }
    for (const auto& templ : *tables_.equipment_templates) {
        if (templ.id == template_id) {
            return &templ;
        }
    }
    return nullptr;
}

const game::domain::MonsterTemplate* GameplayUseCases::find_monster_template(
    game::domain::MonsterId id) const {
    if (tables_.monsters == nullptr) return nullptr;
    return tables_.monsters->find(id);
}

Notification GameplayUseCases::make_entity_snapshot(std::uint64_t player_id) const {
    fw::Json ids = fw::Json::Array{};
    fw::Json kinds = fw::Json::Array{};
    fw::Json templates = fw::Json::Array{};
    fw::Json xs = fw::Json::Array{};
    fw::Json ys = fw::Json::Array{};
    fw::Json hps = fw::Json::Array{};
    fw::Json max_hps = fw::Json::Array{};
    for (const auto& entry : state_.monsters) {
        const MonsterState& monster = entry.second;
        if (monster.ai_state == game::domain::MonsterAiState::Dead) continue;
        ids.push_back(number(static_cast<std::int64_t>(monster.id)));
        kinds.push_back(number(static_cast<std::int64_t>(1)));
        templates.push_back(number(static_cast<std::int64_t>(monster.template_id)));
        xs.push_back(number(static_cast<std::int64_t>(monster.x)));
        ys.push_back(number(static_cast<std::int64_t>(monster.y)));
        hps.push_back(number(static_cast<std::int64_t>(monster.hp)));
        max_hps.push_back(number(static_cast<std::int64_t>(monster.max_hp)));
    }
    for (const auto& entry : state_.drops) {
        const DropState& drop = entry.second;
        ids.push_back(number(static_cast<std::int64_t>(drop.id)));
        kinds.push_back(number(static_cast<std::int64_t>(2)));
        templates.push_back(number(static_cast<std::int64_t>(drop.template_id)));
        xs.push_back(number(static_cast<std::int64_t>(drop.x)));
        ys.push_back(number(static_cast<std::int64_t>(drop.y)));
        hps.push_back(number(static_cast<std::int64_t>(1)));
        max_hps.push_back(number(static_cast<std::int64_t>(1)));
    }
    fw::Json payload = fw::Json::Object{};
    payload["entity_ids"] = std::move(ids);
    payload["kinds"] = std::move(kinds);
    payload["template_ids"] = std::move(templates);
    payload["xs"] = std::move(xs);
    payload["ys"] = std::move(ys);
    payload["hps"] = std::move(hps);
    payload["max_hps"] = std::move(max_hps);
    Notification notification = make_notification("entity.snapshot", std::move(payload));
    notification.target_player = player_id;
    return notification;
}

GameplayUseCases::CombatantBundle GameplayUseCases::build_combatant(
    const game::server::PlayerRecord& player) const {
    CombatantBundle bundle;
    auto attributes = tables_.classes != nullptr
                          ? tables_.classes->attributesAt(
                                static_cast<game::domain::ClassId>(player.class_id), player.level)
                          : game::domain::AttributeSet{};

    for (std::size_t index = 0; index < player.allocated_stats.size(); ++index) {
        const auto stat = static_cast<game::domain::StatType>(index);
        attributes.set(stat, attributes.get(stat) + player.allocated_stats[index]);
    }

    if (tables_.equipment != nullptr) {
        for (const auto& record : player.equipment) {
            if (record.slot == 0) {
                continue;
            }
            const auto* templ = find_equipment_template(record.template_id);
            if (templ == nullptr) {
                continue;
            }
            const auto instance = to_instance(record, *templ);
            attributes += game::domain::equipmentStats(instance, *templ, *tables_.equipment);
        }
    }

    bundle.combatant.id = player.player_id;
    bundle.combatant.level = player.level;
    bundle.combatant.attributes = attributes;
    bundle.valid = true;
    return bundle;
}

Notification GameplayUseCases::make_notification(std::string type, fw::Json payload) const {
    Notification notification;
    notification.type = std::move(type);
    notification.payload = std::move(payload);
    return notification;
}

Notification GameplayUseCases::make_inventory_snapshot(
    const game::server::PlayerRecord& player, std::uint64_t target_player) const {
    fw::Json payload = fw::Json::Object{};
    fw::Json ids = fw::Json::Array{};
    for (const auto& item : player.equipment) {
        ids.push_back(number(item.item_id));
    }
    payload["item_ids"] = std::move(ids);
    payload["silver"] = number(player.silver);
    payload["capacity"] = number(static_cast<std::int64_t>(player.equipment.size()));
    Notification notification = make_notification("item.inventory_snapshot", std::move(payload));
    notification.target_player = target_player;
    return notification;
}

Notification GameplayUseCases::make_quest_progress(const game::server::PlayerRecord& player,
                                                   game::domain::TemplateId quest_id,
                                                   std::uint64_t target_player) const {
    const auto owner = state_.quest_progress.find(player.player_id);
    fw::Json payload = fw::Json::Object{};
    payload["quest_id"] = number(static_cast<std::int64_t>(quest_id));
    payload["objective_index"] = number(static_cast<std::int64_t>(0));
    payload["current"] = number(static_cast<std::int64_t>(0));
    payload["required"] = number(static_cast<std::int64_t>(1));

    if (owner != state_.quest_progress.end()) {
        const auto progress = owner->second.find(quest_id);
        if (progress != owner->second.end() && !progress->second.objectives.empty()) {
            const auto& objective = progress->second.objectives.front();
            payload["current"] = number(static_cast<std::int64_t>(objective.progress));
            payload["required"] = number(static_cast<std::int64_t>(objective.required));
        }
    }

    Notification notification = make_notification("quest.progress", std::move(payload));
    notification.target_player = target_player;
    return notification;
}

std::vector<Notification> GameplayUseCases::make_war_notifications(
    std::uint64_t target_player) const {
    fw::Json scores = fw::Json::Object{};
    scores["wei_score"] = number(static_cast<std::int64_t>(
        nation_score(state_.war, game::domain::Nation::Wei)));
    scores["shu_score"] = number(static_cast<std::int64_t>(
        nation_score(state_.war, game::domain::Nation::Shu)));
    scores["wu_score"] = number(static_cast<std::int64_t>(
        nation_score(state_.war, game::domain::Nation::Wu)));
    scores["phase"] = string(phase_name(state_.war.phase));
    scores["tick"] = number(static_cast<std::int64_t>(0));
    Notification score_notification =
        make_notification("war.score_snapshot", std::move(scores));
    score_notification.aoi_broadcast = true;

    std::vector<Notification> result;
    result.push_back(std::move(score_notification));

    for (const auto& objective : state_.war.objectives) {
        fw::Json payload = fw::Json::Object{};
        payload["objective_id"] = number(static_cast<std::int64_t>(objective.id));
        payload["owner"] = string(nation_name(objective.owner));
        payload["progress"] = number(static_cast<std::int64_t>(0));
        Notification notification = make_notification("war.objective_state", std::move(payload));
        notification.aoi_broadcast = true;
        result.push_back(std::move(notification));
    }
    (void)target_player;
    return result;
}

void GameplayUseCases::advance_kill_quests(game::server::PlayerRecord& player,
                                           game::domain::TemplateId monster_template,
                                           std::uint64_t target_player,
                                           std::vector<Notification>* out) {
    if (tables_.quests == nullptr || out == nullptr) {
        return;
    }
    auto owner = state_.quest_progress.find(player.player_id);
    if (owner == state_.quest_progress.end()) {
        return;
    }
    for (auto& entry : owner->second) {
        if (!tables_.quests->advance(entry.second,
                                     game::domain::ObjectiveKind::KillMonster,
                                     monster_template,
                                     1)) {
            continue;
        }
        out->push_back(make_quest_progress(player, entry.first, target_player));
    }
}

UseCaseOutcome GameplayUseCases::cast_skill(game::server::PlayerRecord& player,
                                            PlayerRuntime& runtime,
                                            game::domain::TemplateId skill_id,
                                            std::uint64_t target_entity_id,
                                            std::uint64_t tick) {
    if (tables_.skills == nullptr || tables_.combat == nullptr) {
        return fail("combat_config_missing");
    }
    const auto* skill = tables_.skills->find(skill_id);
    if (skill == nullptr || skill->kind != game::domain::SkillKind::Active) {
        return fail("skill_not_found");
    }
    auto monster_it = state_.monsters.find(target_entity_id);
    if (monster_it == state_.monsters.end()) {
        return fail("target_not_found");
    }
    auto& monster = monster_it->second;
    const auto distance = std::abs(static_cast<int>(player.x - monster.x)) +
                          std::abs(static_cast<int>(player.y - monster.y));
    const int range = std::max(skill->range, 1);
    if (distance > range) {
        return fail("target_out_of_range");
    }
    const auto cooldown = runtime.cooldown_until_tick.find(skill_id);
    if (cooldown != runtime.cooldown_until_tick.end() && cooldown->second > tick) {
        return fail("cooldown_active");
    }
    if (runtime.mp < skill->manaCost) {
        return fail("insufficient_mp");
    }

    const auto attacker_bundle = build_combatant(player);
    if (!attacker_bundle.valid) {
        return fail("player_attributes_invalid");
    }
    game::domain::Combatant defender;
    defender.id = monster.id;
    defender.level = monster.level;
    defender.attributes.set(game::domain::StatType::PhysDefense, monster.defense);
    defender.attributes.set(game::domain::StatType::MaxHp, monster.max_hp);

    const auto damage = game::domain::resolveDamage(attacker_bundle.combatant,
                                                   defender,
                                                   skill->coefficient,
                                                   monster.hp,
                                                   *tables_.combat,
                                                   rng_);
    runtime.mp -= skill->manaCost;
    runtime.cooldown_until_tick[skill_id] =
        tick + static_cast<std::uint64_t>(cooldown_ticks(skill->cooldownMs));

    UseCaseOutcome outcome;
    outcome.ok = true;
    outcome.persist = damage.killed;

    fw::Json cast = fw::Json::Object{};
    cast["skill_id"] = number(static_cast<std::int64_t>(skill_id));
    cast["accepted"] = fw::Json(true);
    outcome.notifications.push_back(make_notification("combat.cast_result", std::move(cast)));

    fw::Json damage_payload = fw::Json::Object{};
    damage_payload["source_id"] = number(player.player_id);
    damage_payload["target_id"] = number(monster.id);
    damage_payload["damage"] = number(static_cast<std::int64_t>(damage.amount));
    damage_payload["critical"] = fw::Json(damage.crit);
    Notification damage_notification =
        make_notification("combat.damage", std::move(damage_payload));
    damage_notification.aoi_broadcast = true;
    outcome.notifications.push_back(std::move(damage_notification));

    if (!damage.dodged) {
        monster.hp = std::max(monster.hp - damage.amount, 0);
    }
    if (damage.killed) {
        // 掉落来自配置的掉落表（而非把怪物模板 ID 误当装备模板）。
        const auto* monster_templ = find_monster_template(
            static_cast<game::domain::MonsterId>(monster.template_id));
        if (monster_templ != nullptr) {
            for (const auto& rolled : game::domain::roll_monster_drops(*monster_templ, rng_)) {
                DropState drop;
                drop.id = state_.next_entity_id++;
                drop.template_id = rolled.item_template;
                drop.x = monster.x;
                drop.y = monster.y;
                state_.drops.emplace(drop.id, drop);
            }
        } else {
            // 无配置时回退：选择第一个存在的装备模板，保证链路不断。
            if (tables_.equipment_templates != nullptr &&
                !tables_.equipment_templates->empty()) {
                DropState drop;
                drop.id = state_.next_entity_id++;
                drop.template_id = (*tables_.equipment_templates)[0].id;
                drop.x = monster.x;
                drop.y = monster.y;
                state_.drops.emplace(drop.id, drop);
            }
        }

        // 击杀奖励：经验/银两按配置结算，触发升级（M5「打怪升级」）。
        int new_level = player.level;
        int new_exp = static_cast<int>(player.experience);
        int attribute_points = 0;
        int skill_points = 0;
        if (tables_.progression != nullptr) {
            game::domain::addExperience(player.level,
                                        static_cast<int>(player.experience),
                                        monster.experience_reward,
                                        *tables_.progression,
                                        new_level, new_exp,
                                        attribute_points, skill_points);
        } else {
            new_exp += monster.experience_reward;
        }
        player.level = new_level;
        player.experience = new_exp;
        player.silver += monster.silver_reward;
        outcome.persist = true;

        fw::Json reward = fw::Json::Object{};
        reward["experience"] = number(static_cast<std::int64_t>(monster.experience_reward));
        reward["silver"] = number(static_cast<std::int64_t>(monster.silver_reward));
        reward["level"] = number(static_cast<std::int64_t>(player.level));
        Notification reward_notification = make_notification("combat.kill_reward", std::move(reward));
        reward_notification.target_player = player.player_id;
        outcome.notifications.push_back(std::move(reward_notification));

        // 怪物进入 Dead + 延迟重生，而不是从世界消失——保证可重复击杀与稳定验收。
        monster.ai_state = game::domain::MonsterAiState::Dead;
        monster.target_player = 0;
        monster.respawn_tick = tick + kMonsterRespawnTicks;
        // 实体集合变了（死怪不再出现在快照里、掉落新增），必须立刻推一次快照。
        state_.entity_dirty = true;

        fw::Json leave = fw::Json::Object{};
        fw::Json ids = fw::Json::Array{};
        ids.push_back(number(static_cast<std::int64_t>(target_entity_id)));
        leave["entity_ids"] = std::move(ids);
        Notification leave_notification = make_notification("aoi.leave", std::move(leave));
        leave_notification.aoi_broadcast = true;
        outcome.notifications.push_back(std::move(leave_notification));
        advance_kill_quests(player, monster.template_id, player.player_id,
                            &outcome.notifications);
        // 击杀后立刻重发实体快照：掉落出现 + 目标消失，客户端即时可见。
        outcome.notifications.push_back(make_entity_snapshot(player.player_id));
    }
    return outcome;
}

UseCaseOutcome GameplayUseCases::tick_monsters(
    std::uint64_t tick,
    const std::vector<game::domain::PlayerObservation>& players,
    std::uint64_t player_hp_base) {
    UseCaseOutcome outcome;
    // 重生与玩家复活每 tick 检查；AI 推进与实体快照按间隔节流。
    const bool advance_ai = (tick % kEntitySnapshotIntervalTicks == 0);

    outcome.ok = true;
    bool any_moved = false;
    // 攻击事件：(玩家 ID, 伤害, 攻击者怪物 ID, 攻击者位置)
    // 记录怪物位置是为了按"谁看得见这只怪物"投递伤害消息。
    struct MonsterAttack {
        std::uint64_t player_id{0};
        int damage{0};
        std::uint64_t monster_id{0};
        std::int32_t monster_x{0};
        std::int32_t monster_y{0};
    };
    std::vector<MonsterAttack> attacks;

    for (auto& entry : state_.monsters) {
        MonsterState& monster = entry.second;

        // 死亡重生：到点恢复满血并回到出生点，不重新分配实体 ID。
        if (monster.ai_state == game::domain::MonsterAiState::Dead) {
            if (monster.respawn_tick != 0 && tick >= monster.respawn_tick) {
                monster.hp = monster.max_hp;
                monster.x = monster.home_x;
                monster.y = monster.home_y;
                monster.patrol_x = monster.x;
                monster.patrol_y = monster.y;
                monster.ai_state = game::domain::MonsterAiState::Idle;
                monster.target_player = 0;
                monster.respawn_tick = 0;
                // 重生回到出生点：旧路径可能通向上次击杀者的位置，必须作废。
                monster.path_memory = game::domain::MonsterPathMemory{};
                any_moved = true;
            }
            continue;
        }
        if (!advance_ai) continue;
        const auto* templ = find_monster_template(
            static_cast<game::domain::MonsterId>(monster.template_id));
        if (templ == nullptr) continue;

        // 把应用层的 MonsterState 映射为领域实例，复用纯逻辑 AI 状态机。
        game::domain::MonsterInstance instance;
        instance.entity_id = monster.id;
        instance.template_id = monster.template_id;
        instance.hp = monster.hp;
        instance.max_hp = monster.max_hp;
        instance.x = static_cast<std::int32_t>(monster.x);
        instance.y = static_cast<std::int32_t>(monster.y);
        instance.home_x = monster.home_x;
        instance.home_y = monster.home_y;
        instance.state = monster.ai_state;
        instance.target_player = monster.target_player;
        instance.attack_ready_tick = monster.attack_ready_tick;
        instance.patrol_x = monster.patrol_x;
        instance.patrol_y = monster.patrol_y;
        instance.patrol_pick_tick = monster.patrol_pick_tick;

        // 路径记忆跨 tick 存活：拷入临时实例，推进后回写。若直接传空记忆，
        // 每次 AI 推进都会重新规划，既浪费预算又无法延续绕墙路径。
        game::domain::MonsterPathMemory path_memory = monster.path_memory;
        const auto action = game::domain::advance_monster_ai(
            instance, *templ, players, tick, rng_,
            tables_.pathfinder, &path_memory);

        // 领域状态回写。
        monster.x = instance.x;
        monster.y = instance.y;
        monster.ai_state = instance.state;
        monster.target_player = instance.target_player;
        monster.attack_ready_tick = instance.attack_ready_tick;
        monster.patrol_x = instance.patrol_x;
        monster.patrol_y = instance.patrol_y;
        monster.patrol_pick_tick = instance.patrol_pick_tick;
        monster.path_memory = std::move(path_memory);
        if (action.moved) any_moved = true;
        if (action.attacked_player != 0) {
            attacks.push_back(MonsterAttack{action.attacked_player, action.attack_damage,
                                            monster.id, monster.x, monster.y});
        }
    }

    // 复活到期：恢复满血。
    for (auto& entry : state_.runtimes) {
        auto& runtime = entry.second;
        if (runtime.respawn_tick != 0 && tick >= runtime.respawn_tick) {
            runtime.hp = runtime.max_hp > 0 ? runtime.max_hp : static_cast<int>(player_hp_base);
            runtime.respawn_tick = 0;
        }
    }

    // 位置变化或本帧有攻击：构造权威实体快照，按【轮转批次】投递给观察者。
    //
    // 关键在于投递策略，而不是快照内容：
    //   * 快照只构造一条、只序列化一次（避免 500× 序列化 + 500× 堆分配）。
    //   * 收件人是「能看见任一怪物」的玩家，按玩家 ID 排序后用游标轮转。
    //
    // 为什么必须轮转：500 人同屏且玩家聚集在怪物附近时，观察者可达上百人。
    // 一次性全发会让单个 tick 产生上百条出站消息 + 上百次 JSON 解析，
    // 把广播阶段推到 25ms（超出 16.6ms 预算，容量门禁直接失败）。
    // 轮转投递后，单 tick 消息数 = ceil(观察者数 / 窗口批次数)，
    // 与总在线人数解耦；而每个观察者最迟在 kEntityRefreshWindowTicks
    // 内收到一次刷新，客户端靠插值补足中间过程。

    // 1) 收集观察者：能看见任一存活怪物的玩家。按 ID 排序保证确定性
    //    （同样输入必须产生同样输出，否则无法复现）。
    std::vector<std::uint64_t> observers;
    observers.reserve(players.size());
    for (const auto& observation : players) {
        for (const auto& entry : state_.monsters) {
            const MonsterState& monster = entry.second;
            if (monster.ai_state == game::domain::MonsterAiState::Dead) continue;
            const int distance = std::abs(static_cast<int>(observation.x) -
                                          static_cast<int>(monster.x)) +
                                 std::abs(static_cast<int>(observation.y) -
                                          static_cast<int>(monster.y));
            if (distance <= kEntityViewRadius) {
                observers.push_back(observation.player_id);
                break;
            }
        }
    }
    if (!observers.empty()) {
        std::sort(observers.begin(), observers.end());
        observers.erase(std::unique(observers.begin(), observers.end()), observers.end());
    }

    // 2) 计算本轮批次大小：受【刷新窗口】与【单帧广播预算】双重约束。
    //    - 窗口约束：窗口内要把所有观察者轮完一遍（保证不饿死）。
    //    - 预算约束：单帧最多发 kEntitySnapshotBudgetPerTick 条，多出的顺延。
    //
    //    批次大小还要看「有没有变化」：怪物移动或重生时，位置与血量
    //    都是新信息，应当尽快送达，因此用满预算；无变化时只需维持轮转
    //    覆盖，用窗口算出的较小批次即可。
    //
    //    注意：「变化」只指实体集合本身变了（位置/血量/增减）。
    //    怪物发动攻击并不会改变它自己的位置与血量——变的是玩家的血量，
    //    走的是 combat.damage 通道。把攻击算成「实体有变化」会让快照
    //    在战斗期间持续按最高频率推送，纯属浪费带宽。
    const std::uint64_t batches_per_window =
        std::max<std::uint64_t>(1, kEntityRefreshWindowTicks / kEntitySnapshotIntervalTicks);
    const std::size_t by_window = observers.empty()
                                       ? 0
                                       : std::max<std::size_t>(
                                             1, (observers.size() +
                                                 static_cast<std::size_t>(batches_per_window) - 1) /
                                                    static_cast<std::size_t>(batches_per_window));
    const bool has_change = any_moved || state_.entity_dirty;
    // 观察者人数不超过单帧预算时，一次快照就能覆盖所有人。
    // 这种情况下若实体没有变化，就没必要按最高频率反复推同样的内容——
    // 按刷新窗口兜底发一次即可（客户端已有的内容本来就是对的）。
    const bool cover_all = observers.size() <= kEntitySnapshotBudgetPerTick;
    const std::size_t batch_size =
        observers.empty() ? 0
                          : (has_change ? std::min(observers.size(),
                                                   kEntitySnapshotBudgetPerTick)
                                        : (cover_all ? observers.size()
                                                      : std::min(by_window,
                                                                 kEntitySnapshotBudgetPerTick)));

    // 3) 取本轮批次（游标环回）。
    //    注意：游标只在【真正投递】时推进。如果每次调用都推进，那么在
    //    「怪物无变化、不发快照」的 tick 上游标会空转前进，观察者被跳过，
    //    可能在整个刷新窗口内都收不到一次快照——轮转保证就失效了。
    std::vector<std::uint64_t> batch;
    if (!observers.empty()) {
        const std::size_t total = observers.size();
        const std::size_t start = state_.entity_cursor % total;
        batch.reserve(batch_size);
        for (std::size_t i = 0; i < batch_size; ++i) {
            batch.push_back(observers[(start + i) % total]);
        }
        state_.entity_cursor = (start + batch_size) % total;
    }

    // 4) 怪物攻击玩家：扣减运行时 HP，回 combat.damage 供客户端飘字/血条。
    //    投递范围 = 本轮批次中【能看见这只怪物】的玩家（战斗飘字只对看得见
    //    战斗的人有意义），再加上被打者本人（他必须看到自己的掉血）。
    for (const auto& hit : attacks) {
        auto runtime_it = state_.runtimes.find(hit.player_id);
        if (runtime_it == state_.runtimes.end()) continue;
        auto& runtime = runtime_it->second;
        if (runtime.respawn_tick != 0) continue;  // 已死亡等待复活。
        if (runtime.max_hp <= 0) {
            runtime.max_hp = static_cast<int>(player_hp_base);
            runtime.hp = runtime.max_hp;
        }
        runtime.hp = std::max(runtime.hp - hit.damage, 0);

        fw::Json damage = fw::Json::Object{};
        damage["source_id"] = number(static_cast<std::int64_t>(0));
        damage["target_id"] = number(static_cast<std::int64_t>(hit.player_id));
        damage["damage"] = number(static_cast<std::int64_t>(hit.damage));
        damage["critical"] = fw::Json(false);
        Notification notification = make_notification("combat.damage", std::move(damage));
        // 只投递给"看得见这只怪物"的玩家（含被打者本人）。
        // 全体广播在 500 人同屏下每次攻击会产生 500 条消息 + 500 次 JSON
        // 解析，直接把 tick P99 推入 50ms；按可见范围投递后收件人降到个位数。
        const auto visible = collect_visible_players(players, hit.monster_x, hit.monster_y);
        notification.recipients.reserve(visible.size());
        for (const auto player_id : visible) {
            if (std::find(batch.begin(), batch.end(), player_id) != batch.end()) {
                notification.recipients.push_back(player_id);
            }
        }
        // 被打者一定要收到（即使他刚好不在视野计算结果或本轮批次里）。
        if (std::find(notification.recipients.begin(), notification.recipients.end(),
                      hit.player_id) == notification.recipients.end()) {
            notification.recipients.push_back(hit.player_id);
        }
        outcome.notifications.push_back(std::move(notification));

        if (runtime.hp == 0) {
            // 死亡：记录复活 tick，通知客户端（后续由组合根回城）。
            runtime.respawn_tick = tick + kMonsterRespawnTicks;
            fw::Json dead = fw::Json::Object{};
            dead["player_id"] = number(static_cast<std::int64_t>(hit.player_id));
            dead["respawn_tick"] = number(static_cast<std::int64_t>(runtime.respawn_tick));
            Notification dead_notification = make_notification("player.dead", std::move(dead));
            dead_notification.target_player = hit.player_id;
            outcome.notifications.push_back(std::move(dead_notification));
        }
    }

    // 5) 构造一条权威实体快照，按批次投递。
    //
    //    投递条件：
    //    - 怪物有变化（移动/攻击）时立即发，保证战斗与移动的实时性；
    //    - 无变化时也按批次间隔兜底发，保证轮转能覆盖到每一个观察者
    //      （若只在变化时发，怪物静止的窗口里观察者会一直收不到刷新，
    //       游标空转前进导致有人被跳过）。
    //    位置未变同样是有效状态——客户端据此确认视野内的实体集合与血量
    //    仍然有效。
    //
    //    发送节奏：
    //    * 实体有变化：按 kEntitySnapshotIntervalTicks 发，保证移动/战斗实时性；
    //    * 实体无变化且一次能覆盖全部观察者：按 kEntityRefreshWindowTicks
    //      兜底发一次即可——客户端手上的内容本来就是对的，反复推送同一份
    //      数据只是白耗带宽（也会放大弱网/注入环境的连接风险）。
    //    * 实体无变化且观察者超过单帧预算：仍按间隔轮转发送，
    //      否则窗口内会有观察者拿不到刷新，轮转保证失效。
    const std::uint64_t snapshot_interval =
        (!has_change && cover_all) ? kEntityRefreshWindowTicks
                                    : kEntitySnapshotIntervalTicks;
    const bool batch_due =
        state_.last_snapshot_tick == 0 ||
        (tick - state_.last_snapshot_tick) >= snapshot_interval;
    if (!batch.empty() && batch_due) {
        state_.last_snapshot_tick = tick;
        // 脏标记随快照一起清除：新快照已经包含最新的实体集合。
        state_.entity_dirty = false;
        Notification snapshot = make_entity_snapshot(kBroadcastToAll);
        snapshot.target_player = 0;         // 交由组合根按收件人列表分发。
        snapshot.aoi_broadcast = false;
        snapshot.recipients = std::move(batch);
        outcome.notifications.push_back(std::move(snapshot));
    }
    return outcome;
}

UseCaseOutcome GameplayUseCases::pickup_item(game::server::PlayerRecord& player,
                                             std::uint64_t entity_id) {
    auto it = state_.drops.find(entity_id);
    if (it == state_.drops.end()) {
        return fail("not_a_drop");
    }
    const auto distance = std::abs(static_cast<int>(player.x - it->second.x)) +
                          std::abs(static_cast<int>(player.y - it->second.y));
    if (distance > kPickupRange) {
        return fail("target_out_of_range");
    }
    const auto* templ = find_equipment_template(it->second.template_id);
    if (templ == nullptr) {
        return fail("item_template_not_found");
    }

    auto instance = game::domain::rollEquipment(*templ, state_.next_entity_id++,
                                                tables_.equipment != nullptr ? *tables_.equipment
                                                                            : game::domain::EquipmentRules{},
                                                rng_);
    instance.owner = player.player_id;
    player.equipment.push_back(to_record(instance));
    state_.drops.erase(it);
    // 掉落被拾走：实体集合变了，快照要立刻更新，否则掉落物会残留在屏幕上。
    state_.entity_dirty = true;

    UseCaseOutcome outcome;
    outcome.ok = true;
    outcome.persist = true;

    fw::Json result = fw::Json::Object{};
    result["entity_id"] = number(entity_id);
    result["success"] = fw::Json(true);
    Notification result_notification = make_notification("item.pickup_result", std::move(result));
    result_notification.target_player = player.player_id;
    outcome.notifications.push_back(std::move(result_notification));

    fw::Json leave = fw::Json::Object{};
    fw::Json ids = fw::Json::Array{};
    ids.push_back(number(entity_id));
    leave["entity_ids"] = std::move(ids);
    Notification leave_notification = make_notification("aoi.leave", std::move(leave));
    leave_notification.aoi_broadcast = true;
    outcome.notifications.push_back(std::move(leave_notification));
    outcome.notifications.push_back(make_inventory_snapshot(player, player.player_id));
    return outcome;
}

UseCaseOutcome GameplayUseCases::equip_item(game::server::PlayerRecord& player,
                                            std::uint64_t item_id,
                                            const std::string& slot_name) {
    auto slot = game::domain::equipmentSlotFromName(slot_name);
    if (!slot.has_value()) {
        return fail("invalid_slot");
    }
    auto it = std::find_if(player.equipment.begin(), player.equipment.end(),
                           [item_id](const auto& record) { return record.item_id == item_id; });
    if (it == player.equipment.end()) {
        return fail("item_not_owned");
    }
    const auto* templ = find_equipment_template(it->template_id);
    if (templ == nullptr) {
        return fail("item_template_not_found");
    }
    if (templ->slot != *slot) {
        return fail("slot_mismatch");
    }
    if (tables_.classes != nullptr &&
        !game::domain::canEquip(*templ,
                                player.level,
                                static_cast<game::domain::ClassId>(player.class_id),
                                game::domain::Nation::Neutral)) {
        return fail("equip_requirements_not_met");
    }
    for (auto& record : player.equipment) {
        if (record.slot == static_cast<std::uint8_t>(*slot)) {
            record.slot = 0;
        }
    }
    it = std::find_if(player.equipment.begin(), player.equipment.end(),
                      [item_id](const auto& record) { return record.item_id == item_id; });
    it->slot = static_cast<std::uint8_t>(*slot);

    UseCaseOutcome outcome;
    outcome.ok = true;
    outcome.persist = true;
    outcome.notifications.push_back(make_inventory_snapshot(player, player.player_id));
    return outcome;
}

UseCaseOutcome GameplayUseCases::unequip_item(game::server::PlayerRecord& player,
                                              std::uint64_t item_id) {
    auto it = std::find_if(player.equipment.begin(), player.equipment.end(),
                           [item_id](const auto& record) { return record.item_id == item_id; });
    if (it == player.equipment.end() || it->slot == 0) {
        return fail("item_not_equipped");
    }
    it->slot = 0;

    UseCaseOutcome outcome;
    outcome.ok = true;
    outcome.persist = true;
    outcome.notifications.push_back(make_inventory_snapshot(player, player.player_id));
    return outcome;
}

UseCaseOutcome GameplayUseCases::upgrade_item(game::server::PlayerRecord& player,
                                              std::uint64_t item_id,
                                              std::uint32_t target_star) {
    if (tables_.equipment == nullptr) {
        return fail("equipment_config_missing");
    }
    auto it = std::find_if(player.equipment.begin(), player.equipment.end(),
                           [item_id](const auto& record) { return record.item_id == item_id; });
    if (it == player.equipment.end()) {
        return fail("item_not_owned");
    }
    if (target_star != static_cast<std::uint32_t>(it->star) + 1) {
        return fail("invalid_target_star");
    }
    const auto* templ = find_equipment_template(it->template_id);
    if (templ == nullptr) {
        return fail("item_template_not_found");
    }
    auto instance = to_instance(*it, *templ);
    int silver_cost = 0;
    int material_cost = 0;
    const bool upgraded = game::domain::upgradeStar(instance, *tables_.equipment,
                                                    silver_cost, material_cost, rng_);
    if (player.silver < silver_cost) {
        return fail("insufficient_funds");
    }
    player.silver -= silver_cost;
    it->star = static_cast<std::uint8_t>(instance.star);

    UseCaseOutcome outcome;
    outcome.ok = true;
    outcome.persist = true;

    fw::Json result = fw::Json::Object{};
    result["item_id"] = number(item_id);
    result["upgraded"] = fw::Json(upgraded);
    result["silver_cost"] = number(static_cast<std::int64_t>(silver_cost));
    result["material_cost"] = number(static_cast<std::int64_t>(material_cost));
    Notification result_notification = make_notification("item.upgrade_result", std::move(result));
    result_notification.target_player = player.player_id;
    outcome.notifications.push_back(std::move(result_notification));
    outcome.notifications.push_back(make_inventory_snapshot(player, player.player_id));
    return outcome;
}

UseCaseOutcome GameplayUseCases::accept_quest(game::server::PlayerRecord& player,
                                              game::domain::TemplateId quest_id) {
    if (tables_.quests == nullptr) {
        return fail("quest_config_missing");
    }
    const auto* definition = tables_.quests->findDefinition(quest_id);
    if (definition == nullptr) {
        return fail("quest_not_found");
    }
    std::string reason;
    if (!tables_.quests->canAccept(*definition, player.level, nullptr, &reason)) {
        return fail(reason.empty() ? "quest_requirement_not_met" : reason);
    }
    auto& player_quests = state_.quest_progress[player.player_id];
    if (player_quests.find(quest_id) != player_quests.end()) {
        return fail("already_active");
    }
    player_quests.emplace(quest_id,
                          tables_.quests->startProgress(*definition, player.level));
    player.active_quests.push_back(quest_id);

    UseCaseOutcome outcome;
    outcome.ok = true;
    outcome.persist = true;
    outcome.notifications.push_back(make_quest_progress(player, quest_id, player.player_id));
    return outcome;
}

UseCaseOutcome GameplayUseCases::submit_quest(game::server::PlayerRecord& player,
                                              game::domain::TemplateId quest_id) {
    if (tables_.quests == nullptr || tables_.progression == nullptr) {
        return fail("quest_config_missing");
    }
    auto owner = state_.quest_progress.find(player.player_id);
    if (owner == state_.quest_progress.end()) {
        return fail("quest_not_active");
    }
    auto progress = owner->second.find(quest_id);
    if (progress == owner->second.end()) {
        return fail("quest_not_active");
    }
    if (!tables_.quests->canTurnIn(progress->second)) {
        return fail("objective_incomplete");
    }
    game::domain::QuestReward reward;
    if (!tables_.quests->turnIn(progress->second, reward)) {
        return fail("quest_already_turned_in");
    }

    int new_level = player.level;
    int new_exp = static_cast<int>(player.experience);
    int attribute_points = 0;
    int skill_points = 0;
    game::domain::addExperience(player.level,
                                static_cast<int>(player.experience),
                                reward.experience,
                                *tables_.progression,
                                new_level,
                                new_exp,
                                attribute_points,
                                skill_points);
    player.level = new_level;
    player.experience = new_exp;
    player.silver += reward.silver;
    player.active_quests.erase(
        std::remove(player.active_quests.begin(), player.active_quests.end(), quest_id),
        player.active_quests.end());

    UseCaseOutcome outcome;
    outcome.ok = true;
    outcome.persist = true;

    fw::Json complete = fw::Json::Object{};
    complete["quest_id"] = number(static_cast<std::int64_t>(quest_id));
    complete["experience"] = number(static_cast<std::int64_t>(reward.experience));
    complete["silver"] = number(static_cast<std::int64_t>(reward.silver));
    complete["level"] = number(static_cast<std::int64_t>(player.level));
    Notification complete_notification =
        make_notification("quest.complete", std::move(complete));
    complete_notification.target_player = player.player_id;
    outcome.notifications.push_back(std::move(complete_notification));
    outcome.notifications.push_back(make_inventory_snapshot(player, player.player_id));
    return outcome;
}

UseCaseOutcome GameplayUseCases::send_chat(const game::server::PlayerRecord& player,
                                           const std::string& channel,
                                           const std::string& text,
                                           std::uint64_t now_ms) {
    if (channel.empty() || text.empty() ||
        text.size() > kMaximumChatTextLength) {
        return fail("invalid_chat_payload");
    }
    fw::Json payload = fw::Json::Object{};
    payload["channel"] = fw::Json(channel);
    payload["sender_name"] = fw::Json(player.account);
    payload["text"] = fw::Json(text);
    Notification notification = make_notification("chat.broadcast", std::move(payload));
    notification.aoi_broadcast = true;

    UseCaseOutcome outcome;
    outcome.ok = true;
    (void)now_ms;
    outcome.notifications.push_back(std::move(notification));
    return outcome;
}

UseCaseOutcome GameplayUseCases::war_contribute(game::server::PlayerRecord& player,
                                                PlayerRuntime& runtime,
                                                std::uint64_t target_id,
                                                const std::string& action,
                                                std::uint64_t now_ms) {
    if (tables_.war == nullptr) {
        return fail("war_config_missing");
    }
    if (state_.war.phase != game::domain::WarPhase::Battle) {
        return fail("war_not_in_battle");
    }
    if (runtime.nation == game::domain::Nation::Neutral) {
        return fail("nation_not_selected");
    }
    const auto objective_it = std::find_if(
        state_.war.objectives.begin(), state_.war.objectives.end(),
        [target_id](const auto& objective) {
            return static_cast<std::uint64_t>(objective.id) == target_id;
        });
    if (objective_it == state_.war.objectives.end()) {
        return fail("objective_not_found");
    }

    int contribution = 0;
    if (action == kWarActionAttack || action == kWarActionAssist) {
        contribution = action == kWarActionAttack ? tables_.war->killContribution
                                                  : tables_.war->assistContribution;
        if (action == kWarActionAttack) {
            game::domain::recordKill(state_.war, *tables_.war, player.player_id,
                                     runtime.nation, contribution);
        } else {
            game::domain::recordAssist(state_.war, *tables_.war, player.player_id,
                                       runtime.nation, contribution);
        }
    } else if (action == kWarActionCapture) {
        contribution = tables_.war->killContribution;
        objective_it->owner = runtime.nation;
        // recordCapture 只给已登记的参战者记贡献；先确保占领者有参战记录，
        // 否则纯占领路径不会产生个人贡献，结算奖励会为空。
        const auto found = std::find_if(
            state_.war.participants.begin(), state_.war.participants.end(),
            [&player](const game::domain::WarParticipant& entry) {
                return entry.playerId == player.player_id;
            });
        if (found == state_.war.participants.end()) {
            game::domain::WarParticipant participant;
            participant.playerId = player.player_id;
            participant.nation = runtime.nation;
            state_.war.participants.push_back(participant);
        }
        game::domain::recordCapture(state_.war, *tables_.war,
                                    objective_it->id, runtime.nation);
    } else {
        return fail("invalid_war_action");
    }

    // war_started_ms 惰性初始化：首次贡献时刻作为国战计时起点。
    // 不能用 0 作为起点，否则与 Unix 毫秒时钟相减会得到荒谬的 duration。
    if (state_.war_started_ms == 0) {
        state_.war_started_ms = now_ms;
    }

    // 结算判定先于通知生成：占领触发结算时，快照里的阶段必须是 settled。
    // war.result 由组合根按在线玩家逐个构造（参战者带个人贡献，其他人为 0），
    // 用例层只返回结算快照，不感知会话在线状态。
    UseCaseOutcome outcome;
    outcome.ok = true;
    outcome.persist = true;
    outcome.settlement = settle_war_if_ready(now_ms);
    outcome.notifications = make_war_notifications(player.player_id);
    return outcome;
}

std::optional<WarSettlement> GameplayUseCases::settle_war_if_ready(std::uint64_t now_ms) {
    if (state_.settled.has_value() ||
        state_.war.phase != game::domain::WarPhase::Battle ||
        state_.war.objectives.empty()) {
        return std::nullopt;
    }

    // 结算条件：全部目标都已被某一方占领；中立目标存在时不结算。
    const bool all_captured = std::all_of(
        state_.war.objectives.begin(), state_.war.objectives.end(),
        [](const game::domain::WarObjective& objective) {
            return objective.owner != game::domain::Nation::Neutral;
        });
    if (!all_captured) {
        return std::nullopt;
    }

    WarSettlement settlement;
    std::vector<int> nation_scores;
    settlement.winner = game::domain::settleWar(state_.war, nation_scores);
    settlement.duration_ms = now_ms >= state_.war_started_ms
                                 ? now_ms - state_.war_started_ms
                                 : 0;

    const bool is_winner = settlement.winner != game::domain::Nation::Neutral;
    for (const auto& participant : state_.war.participants) {
        if (participant.contribution <= 0) {
            continue;
        }
        const bool winner_side = is_winner && participant.nation == settlement.winner;
        WarSettlement::Reward reward;
        reward.player_id = participant.playerId;
        reward.contribution = participant.contribution;
        reward.silver = static_cast<std::int64_t>(participant.contribution) *
                        kWarRewardSilverPerContribution / (winner_side ? 1 : 2);
        settlement.rewards.push_back(reward);
    }

    // 阶段推进与结算快照一次性完成，避免并发重复发奖。
    game::domain::advancePhase(state_.war, game::domain::WarPhase::Battle,
                               game::domain::WarPhase::Settling);
    game::domain::advancePhase(state_.war, game::domain::WarPhase::Settling,
                               game::domain::WarPhase::Closed);
    state_.settled = settlement;
    return settlement;
}

} // namespace game::application
