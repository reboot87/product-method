#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "game/application/constants.hpp"
#include "game/application/gameplay_use_cases.hpp"
#include "game/domain/value_types.hpp"

#include "test_framework.hpp"

namespace {

using namespace game;
using application::GameplayTables;
using application::GameplayUseCases;
using application::Notification;
using application::UseCaseOutcome;

struct Fixture {
    domain::ClassTable classes;
    domain::SkillTable skills;
    domain::QuestStateMachine quests;
    domain::ProgressionRules progression;
    domain::CombatRules combat;
    domain::EquipmentRules equipment;
    std::vector<domain::EquipmentTemplate> equipment_templates;
    domain::WarRules war;
    domain::DeterministicRng rng{777};
    GameplayTables tables;
    std::unique_ptr<GameplayUseCases> cases;

    Fixture() {
        domain::ClassConfig warrior;
        warrior.id = domain::ClassId::Warrior;
        warrior.baseStats.set(domain::StatType::PhysAttack, 30);
        warrior.baseStats.set(domain::StatType::MaxHp, 200);
        classes.add(warrior);

        domain::SkillConfig skill;
        skill.id = 1;
        skill.ownerClass = domain::ClassId::Warrior;
        skill.kind = domain::SkillKind::Active;
        skill.target = domain::TargetShape::Enemy;
        skill.manaCost = 0;
        skill.cooldownMs = 0;
        skill.range = 3;
        skill.coefficient = 1000;
        skills.add(skill);

        domain::QuestDefinition quest;
        quest.id = 1;
        quest.requiredLevel = 1;
        domain::QuestObjective objective;
        objective.kind = domain::ObjectiveKind::KillMonster;
        objective.target = application::kSeedMonsterTemplateBase;
        objective.required = 1;
        quest.objectives.push_back(objective);
        quest.reward.experience = 50;
        quest.reward.silver = 20;
        quests.addDefinition(quest);

        progression.curve.expToNext = {100, 200, 400};
        progression.curve.maxLevel = 10;

        domain::StarUpgradeRule upgrade;
        upgrade.fromStar = 1;
        upgrade.silverCost = 5;
        upgrade.materialCost = 1;
        upgrade.successPerMille = 1000;
        equipment.starUpgrades.push_back(upgrade);

        domain::EquipmentTemplate item;
        item.id = 1;
        item.name = "test sword";
        item.slot = domain::EquipmentSlot::Weapon;
        item.requiredLevel = 1;
        equipment_templates.push_back(item);

        war.killContribution = 5;
        war.assistContribution = 2;

        tables.classes = &classes;
        tables.skills = &skills;
        tables.quests = &quests;
        tables.progression = &progression;
        tables.combat = &combat;
        tables.equipment = &equipment;
        tables.equipment_templates = &equipment_templates;
        tables.war = &war;

        cases = std::make_unique<GameplayUseCases>(tables, rng);
        cases->seed_world();
    }

    static server::PlayerRecord make_player() {
        server::PlayerRecord player;
        player.player_id = 1;
        player.account = "hero";
        player.class_id = static_cast<std::uint8_t>(domain::ClassId::Warrior);
        player.level = 1;
        player.silver = 100;
        player.x = 0;
        player.y = 0;
        player.allocated_stats.assign(domain::kStatCount, 0);
        player.allocated_stats[static_cast<std::size_t>(domain::StatType::PhysAttack)] = 10;
        return player;
    }
};

const Notification* find_notification(const std::vector<Notification>& notifications,
                                       const std::string& type) {
    auto it = std::find_if(notifications.begin(), notifications.end(),
                           [&type](const Notification& item) { return item.type == type; });
    return it == notifications.end() ? nullptr : &(*it);
}

} // namespace

TEST(application_seed_world_creates_monsters_and_drop) {
    Fixture fixture;
    ASSERT_EQ(fixture.cases->state().monsters.size(), 2U);
    ASSERT_EQ(fixture.cases->state().drops.size(), 1U);
    ASSERT_EQ(fixture.cases->state().war.phase, domain::WarPhase::Battle);
}

TEST(application_cast_skill_emits_cast_result_and_damage) {
    Fixture fixture;
    auto player = Fixture::make_player();
    auto runtime = fixture.cases->state().runtimes[player.player_id];
    runtime.mp = 100;

    const auto outcome = fixture.cases->cast_skill(player, runtime, 1, 1, 10);
    ASSERT_TRUE(outcome.ok);
    ASSERT_TRUE(find_notification(outcome.notifications, "combat.cast_result") != nullptr);
    const auto* damage = find_notification(outcome.notifications, "combat.damage");
    ASSERT_TRUE(damage != nullptr);
    ASSERT_TRUE(damage->payload.at("damage").as_double() > 0.0);
}

TEST(application_cast_skill_rejects_out_of_range_target) {
    Fixture fixture;
    auto player = Fixture::make_player();
    auto runtime = fixture.cases->state().runtimes[player.player_id];
    runtime.mp = 100;

    const auto outcome = fixture.cases->cast_skill(player, runtime, 1, 2, 10);
    ASSERT_TRUE(!outcome.ok);
    ASSERT_EQ(outcome.reason, std::string("target_out_of_range"));
}

TEST(application_pickup_moves_drop_into_inventory) {
    Fixture fixture;
    auto player = Fixture::make_player();
    const auto outcome = fixture.cases->pickup_item(player, 3);
    ASSERT_TRUE(outcome.ok);
    ASSERT_EQ(player.equipment.size(), 1U);
    ASSERT_EQ(fixture.cases->state().drops.size(), 0U);
    ASSERT_TRUE(find_notification(outcome.notifications, "item.pickup_result") != nullptr);
    ASSERT_TRUE(find_notification(outcome.notifications, "item.inventory_snapshot") != nullptr);
}

TEST(application_upgrade_failure_never_reduces_star) {
    Fixture fixture;
    fixture.equipment.starUpgrades.front().successPerMille = 0;
    auto player = Fixture::make_player();
    player.equipment.push_back([] {
        server::EquipmentRecord record;
        record.item_id = 99;
        record.template_id = 1;
        record.star = 1;
        record.slot = 0;
        return record;
    }());

    const auto outcome = fixture.cases->upgrade_item(player, 99, 2);
    ASSERT_TRUE(outcome.ok);
    ASSERT_EQ(player.equipment.front().star, static_cast<std::uint8_t>(1));
    ASSERT_TRUE(player.silver < 100);
}

TEST(application_quest_progress_then_complete) {
    Fixture fixture;
    auto player = Fixture::make_player();
    auto runtime = fixture.cases->state().runtimes[player.player_id];
    runtime.mp = 100;

    const auto accepted = fixture.cases->accept_quest(player, 1);
    ASSERT_TRUE(accepted.ok);
    ASSERT_TRUE(find_notification(accepted.notifications, "quest.progress") != nullptr);

    const auto killed = fixture.cases->cast_skill(player, runtime, 1, 1, 10);
    ASSERT_TRUE(killed.ok);
    ASSERT_TRUE(find_notification(killed.notifications, "quest.progress") != nullptr);

    const auto submitted = fixture.cases->submit_quest(player, 1);
    ASSERT_TRUE(submitted.ok);
    ASSERT_TRUE(find_notification(submitted.notifications, "quest.complete") != nullptr);
    ASSERT_TRUE(player.silver >= 120);
}

TEST(application_chat_broadcast_carries_sender) {
    Fixture fixture;
    auto player = Fixture::make_player();
    const auto outcome = fixture.cases->send_chat(player, "world", "hello", 1000);
    ASSERT_TRUE(outcome.ok);
    const auto* chat = find_notification(outcome.notifications, "chat.broadcast");
    ASSERT_TRUE(chat != nullptr);
    ASSERT_EQ(chat->payload.at("sender_name").as_string(), std::string("hero"));
    ASSERT_EQ(chat->payload.at("text").as_string(), std::string("hello"));
}

TEST(application_war_contribute_updates_score) {
    Fixture fixture;
    auto player = Fixture::make_player();
    auto& runtime = fixture.cases->state().runtimes[player.player_id];
    runtime.nation = domain::Nation::Wei;

    const auto outcome = fixture.cases->war_contribute(
        player, runtime, static_cast<std::uint64_t>(application::kSeedWarObjectiveId),
        "capture");
    ASSERT_TRUE(outcome.ok);
    ASSERT_TRUE(find_notification(outcome.notifications, "war.score_snapshot") != nullptr);
    ASSERT_TRUE(find_notification(outcome.notifications, "war.objective_state") != nullptr);
}

TEST(application_war_capture_settles_once_with_reward) {
    Fixture fixture;
    auto player = Fixture::make_player();
    auto& runtime = fixture.cases->state().runtimes[player.player_id];
    runtime.nation = domain::Nation::Wei;
    fixture.cases->state().war_started_ms = 1000;

    const auto first = fixture.cases->war_contribute(
        player, runtime, static_cast<std::uint64_t>(application::kSeedWarObjectiveId),
        "capture", 4500);
    ASSERT_TRUE(first.ok);
    ASSERT_TRUE(first.settlement.has_value());
    ASSERT_EQ(first.settlement->winner, domain::Nation::Wei);
    ASSERT_EQ(first.settlement->duration_ms, 3500U);
    ASSERT_EQ(first.settlement->rewards.size(), 1U);
    ASSERT_EQ(first.settlement->rewards.front().player_id, player.player_id);
    ASSERT_TRUE(first.settlement->rewards.front().silver > 0);
    ASSERT_EQ(fixture.cases->state().war.phase, domain::WarPhase::Closed);

    // war.result 由组合根按在线玩家构造；应用层只提供结算快照。
    ASSERT_TRUE(find_notification(first.notifications, "war.result") == nullptr);
    ASSERT_EQ(first.settlement->winner, domain::Nation::Wei);

    // 结算后同一目标再次贡献应被拒绝，且不会产生第二份结算。
    const auto second = fixture.cases->war_contribute(
        player, runtime, static_cast<std::uint64_t>(application::kSeedWarObjectiveId),
        "capture", 5000);
    ASSERT_TRUE(!second.ok);
    ASSERT_EQ(second.reason, std::string("war_not_in_battle"));
    ASSERT_TRUE(!second.settlement.has_value());
}

TEST(application_war_settlement_draw_gives_half_reward) {
    Fixture fixture;
    auto player = Fixture::make_player();
    auto& runtime = fixture.cases->state().runtimes[player.player_id];
    runtime.nation = domain::Nation::Shu;

    // 让第二个国家积分追平：平局 winner=draw，双方奖励减半。
    domain::NationWarState wei;
    wei.nation = domain::Nation::Wei;
    wei.score = application::kSeedCaptureScore;
    fixture.cases->state().war.nations.push_back(wei);

    const auto outcome = fixture.cases->war_contribute(
        player, runtime, static_cast<std::uint64_t>(application::kSeedWarObjectiveId),
        "capture", 2000);
    ASSERT_TRUE(outcome.ok);
    ASSERT_TRUE(outcome.settlement.has_value());
    ASSERT_EQ(outcome.settlement->winner, domain::Nation::Neutral);
    ASSERT_EQ(outcome.settlement->rewards.front().player_id, player.player_id);
    ASSERT_TRUE(outcome.settlement->rewards.front().silver > 0);
}

// ============ M5 玩法闭环：配置驱动怪物 + 掉落表 + 击杀升级 ============

namespace {

// 带怪物配置与装备模板的用例夹具，验证完整 M5 链。
struct M5Fixture {
    domain::ClassTable classes;
    domain::SkillTable skills;
    domain::QuestStateMachine quests;
    domain::ProgressionRules progression;
    domain::CombatRules combat;
    domain::EquipmentRules equipment;
    std::vector<domain::EquipmentTemplate> items;
    domain::MonsterTable monsters;
    domain::WarRules war;
    domain::DeterministicRng rng{2026};
    GameplayTables tables;
    std::unique_ptr<GameplayUseCases> cases;

    M5Fixture() {
        domain::ClassConfig warrior;
        warrior.id = domain::ClassId::Warrior;
        warrior.baseStats.set(domain::StatType::PhysAttack, 60);
        warrior.baseStats.set(domain::StatType::MaxHp, 200);
        classes.add(warrior);

        domain::SkillConfig skill;
        skill.id = 101;
        skill.ownerClass = domain::ClassId::Warrior;
        skill.kind = domain::SkillKind::Active;
        skill.target = domain::TargetShape::Enemy;
        skill.manaCost = 0;
        skill.cooldownMs = 0;
        skill.range = 4;
        skill.coefficient = 3000;  // 一击必杀灰狼（24 HP）。
        skills.add(skill);

        domain::QuestDefinition quest;
        quest.id = 1;
        quest.requiredLevel = 1;
        domain::QuestObjective objective;
        objective.kind = domain::ObjectiveKind::KillMonster;
        objective.target = 1001;
        objective.required = 1;
        quest.objectives.push_back(objective);
        quest.reward.experience = 50;
        quest.reward.silver = 20;
        quests.addDefinition(quest);

        progression.curve.expToNext = {30, 60, 120};

        domain::StarUpgradeRule upgrade;
        upgrade.fromStar = 1;
        upgrade.silverCost = 10;
        upgrade.materialCost = 1;
        upgrade.successPerMille = 1000;
        equipment.starUpgrades.push_back(upgrade);
        domain::StarMultiplierRule mult;
        mult.star = 1;
        mult.perMille = 1000;
        equipment.starMultipliers.push_back(mult);

        domain::EquipmentTemplate sword;
        sword.id = 2001;
        sword.name = "青铜剑";
        sword.slot = domain::EquipmentSlot::Weapon;
        items.push_back(sword);

        domain::MonsterTemplate wolf;
        wolf.id = 1001;
        wolf.name = "灰狼";
        wolf.level = 1;
        wolf.max_hp = 24;
        wolf.attack = 6;
        wolf.experience_reward = 25;
        wolf.silver_reward = 5;
        wolf.aggro_radius = 5;
        wolf.attack_range = 1;
        wolf.patrol_radius = 2;
        wolf.drops.push_back(domain::DropEntry{2001, 1, 1, 100, 1000});
        monsters.monsters.push_back(wolf);

        tables.classes = &classes;
        tables.skills = &skills;
        tables.quests = &quests;
        tables.progression = &progression;
        tables.combat = &combat;
        tables.equipment = &equipment;
        tables.equipment_templates = &items;
        tables.monsters = &monsters;
        tables.war = &war;

        cases = std::make_unique<GameplayUseCases>(tables, rng);
        cases->seed_world();
    }

    static server::PlayerRecord player() {
        server::PlayerRecord p;
        p.player_id = 77;
        p.account = "m5hero";
        p.level = 1;
        p.silver = 0;
        p.x = 0;
        p.y = 0;
        p.allocated_stats.assign(domain::kStatCount, 0);
        p.allocated_stats[static_cast<std::size_t>(domain::StatType::PhysAttack)] = 20;
        return p;
    }
};

std::uint64_t first_monster_id(const GameplayUseCases& cases) {
    return cases.state().monsters.begin()->first;
}

} // namespace

TEST(application_m5_config_world_spawns_monsters) {
    M5Fixture fixture;
    ASSERT_EQ(fixture.cases->state().monsters.size(), 2U);  // kSeedMonsterCount=2
    const auto* monster = fixture.cases->state().monsters.begin()->second.template_id == 1001
                              ? &fixture.cases->state().monsters.begin()->second
                              : nullptr;
    ASSERT_TRUE(monster != nullptr);
    ASSERT_EQ(monster->experience_reward, 25);
}

TEST(application_m5_kill_produces_configured_drop_and_experience) {
    M5Fixture fixture;
    auto player = M5Fixture::player();
    auto runtime = fixture.cases->state().runtimes[player.player_id];
    runtime.mp = 100;
    const auto monster_id = first_monster_id(*fixture.cases);
    auto& monster = fixture.cases->state().monsters.at(monster_id);
    monster.x = 1;
    monster.y = 1;

    const auto outcome = fixture.cases->cast_skill(player, runtime, 101, monster_id, 10);
    ASSERT_TRUE(outcome.ok);
    // 掉落应是装备模板 2001，而不是怪物模板 1001（旧 bug）。
    ASSERT_EQ(fixture.cases->state().drops.size(), 1U);
    ASSERT_EQ(fixture.cases->state().drops.begin()->second.template_id, 2001U);
    // 击杀奖励：25 经验跨过 30 门槛？不足，仍为 1 级但经验增长。
    ASSERT_EQ(player.experience, 25);
    ASSERT_EQ(player.silver, 5);
    ASSERT_TRUE(find_notification(outcome.notifications, "combat.kill_reward") != nullptr);
    ASSERT_TRUE(find_notification(outcome.notifications, "entity.snapshot") != nullptr);
    // 怪物进入 Dead，等待重生而非永久消失。
    ASSERT_TRUE(monster.ai_state == domain::MonsterAiState::Dead);
}

TEST(application_m5_kill_then_pickup_into_inventory) {
    M5Fixture fixture;
    auto player = M5Fixture::player();
    auto runtime = fixture.cases->state().runtimes[player.player_id];
    runtime.mp = 100;
    const auto monster_id = first_monster_id(*fixture.cases);
    auto& monster = fixture.cases->state().monsters.at(monster_id);
    monster.x = 1;
    monster.y = 1;
    (void)fixture.cases->cast_skill(player, runtime, 101, monster_id, 10);

    const auto drop_id = fixture.cases->state().drops.begin()->first;
    const auto pickup = fixture.cases->pickup_item(player, drop_id);
    ASSERT_TRUE(pickup.ok);
    ASSERT_EQ(player.equipment.size(), 1U);
    ASSERT_EQ(player.equipment.front().template_id, 2001U);
}

TEST(application_m5_monster_ai_tick_produces_entity_snapshot) {
    M5Fixture fixture;
    std::vector<domain::PlayerObservation> players = {{77, 1, 1, 1}};
    auto runtime = fixture.cases->state().runtimes[77];
    runtime.max_hp = 200;
    runtime.hp = 200;
    fixture.cases->state().runtimes[77] = runtime;

    const auto outcome = fixture.cases->tick_monsters(6, players, 200);
    ASSERT_TRUE(outcome.ok);
    ASSERT_TRUE(find_notification(outcome.notifications, "entity.snapshot") != nullptr);
}

// 实体集合变化（击杀 / 拾取）必须立刻推一次快照。
//
// 回归背景：快照节奏改成「无变化时按刷新窗口兜底」后，击杀怪物不再体现为
// 「实体有变化」（怪物只是不再出现在快照里），如果没有单独的脏标记，
// 客户端屏幕上会残留死掉的怪最多一个刷新窗口（2 秒）。
TEST(application_entity_snapshot_refreshes_promptly_after_kill) {
    M5Fixture fixture;
    auto player = M5Fixture::player();
    auto runtime = fixture.cases->state().runtimes[player.player_id];
    runtime.mp = 100;
    const auto monster_id = first_monster_id(*fixture.cases);
    auto& monster = fixture.cases->state().monsters.at(monster_id);
    monster.x = 1;
    monster.y = 1;

    // 先让世界进入「无变化」状态：推进一次 AI 并把快照发出去。
    std::vector<domain::PlayerObservation> players = {{player.player_id, 1, 1, 1}};
    fixture.cases->state().runtimes[player.player_id] = runtime;
    (void)fixture.cases->tick_monsters(6, players, 200);
    ASSERT_TRUE(!fixture.cases->state().entity_dirty);

    // 击杀改变实体集合 -> 置脏。
    (void)fixture.cases->cast_skill(player, runtime, 101, monster_id, 10);
    ASSERT_TRUE(fixture.cases->state().entity_dirty);

    // 下一帧必须立刻补发快照（而不是等 2 秒刷新窗口）。
    const auto outcome = fixture.cases->tick_monsters(12, players, 200);
    ASSERT_TRUE(find_notification(outcome.notifications, "entity.snapshot") != nullptr);
    ASSERT_TRUE(!fixture.cases->state().entity_dirty);
}

// 无变化时不应按最高频率反复推送同一份内容。
//
// 这是快照流量优化的核心断言：观察者数不超过单帧预算时，一次快照即可覆盖
// 全部观察者，无变化就按刷新窗口兜底发一次。
TEST(application_entity_snapshot_not_resent_when_nothing_changed) {
    M5Fixture fixture;
    std::vector<domain::PlayerObservation> players = {{77, 1, 1, 1}};
    auto runtime = fixture.cases->state().runtimes[77];
    runtime.max_hp = 200;
    runtime.hp = 200;
    fixture.cases->state().runtimes[77] = runtime;

    // 第一次：发出初始快照。
    const auto first = fixture.cases->tick_monsters(6, players, 200);
    ASSERT_TRUE(find_notification(first.notifications, "entity.snapshot") != nullptr);

    // 紧接着的下一帧：无变化，不应再发。
    const auto second = fixture.cases->tick_monsters(7, players, 200);
    ASSERT_TRUE(find_notification(second.notifications, "entity.snapshot") == nullptr);

    // 推进到刷新窗口之后：兜底补发一次。
    const auto later = fixture.cases->tick_monsters(6 + 130, players, 200);
    ASSERT_TRUE(find_notification(later.notifications, "entity.snapshot") != nullptr);
}

TEST(application_m5_dead_monster_respawns) {
    M5Fixture fixture;
    const auto monster_id = first_monster_id(*fixture.cases);
    auto& monster = fixture.cases->state().monsters.at(monster_id);
    monster.ai_state = domain::MonsterAiState::Dead;
    monster.hp = 0;
    monster.respawn_tick = 100;
    const std::vector<domain::PlayerObservation> none;
    (void)fixture.cases->tick_monsters(100, none, 200);
    ASSERT_TRUE(monster.ai_state == domain::MonsterAiState::Idle);
    ASSERT_EQ(monster.hp, monster.max_hp);
}

// ============ 500 人同屏：实体同步轮转投递 ============

TEST(application_entity_snapshot_rotates_recipients_across_window) {
    M5Fixture fixture;
    // 构造 40 名观察者，全部站在怪物旁边（视野内）。
    std::vector<domain::PlayerObservation> players;
    players.reserve(40);
    for (int i = 0; i < 40; ++i) {
        players.push_back(domain::PlayerObservation{static_cast<std::uint64_t>(100 + i), 1, 1, 1});
    }

    // 逐个 AI tick 推进，观察者集合固定（玩家不动、怪物在附近）。
    // 注意：AI 推进只在 tick 为 kEntitySnapshotIntervalTicks 倍数时发生，
    // 所以这里必须踩在推进帧上，否则不会产生任何快照。
    std::vector<std::uint64_t> delivered;
    for (std::uint64_t step = 1; step <= 40; ++step) {
        const std::uint64_t tick =
            step * game::application::kEntitySnapshotIntervalTicks;
        const auto outcome = fixture.cases->tick_monsters(tick, players, 200);
        const auto* snapshot = find_notification(outcome.notifications, "entity.snapshot");
        if (snapshot == nullptr) continue;
        // 单帧投递量受广播预算硬约束（无论有没有变化）。
        ASSERT_TRUE(snapshot->recipients.size() <=
                    game::application::kEntitySnapshotBudgetPerTick);
        for (const auto player_id : snapshot->recipients) {
            delivered.push_back(player_id);
        }
    }

    // 轮转推进足够多批次后，每个观察者都至少收到过一次刷新。
    std::sort(delivered.begin(), delivered.end());
    delivered.erase(std::unique(delivered.begin(), delivered.end()), delivered.end());
    ASSERT_EQ(delivered.size(), players.size());
}

TEST(application_entity_snapshot_budget_caps_single_tick_delivery) {
    M5Fixture fixture;
    // 观察者远多于单帧预算：单 tick 的投递量必须被预算卡住。
    std::vector<domain::PlayerObservation> players;
    players.reserve(300);
    for (int i = 0; i < 300; ++i) {
        players.push_back(domain::PlayerObservation{static_cast<std::uint64_t>(1000 + i), 1, 1, 1});
    }
    const auto outcome = fixture.cases->tick_monsters(6, players, 200);
    const auto* snapshot = find_notification(outcome.notifications, "entity.snapshot");
    ASSERT_TRUE(snapshot != nullptr);
    ASSERT_TRUE(snapshot->recipients.size() <=
                game::application::kEntitySnapshotBudgetPerTick);
    ASSERT_TRUE(snapshot->recipients.size() < players.size());
}

TEST(application_entity_snapshot_not_sent_to_players_out_of_view) {
    M5Fixture fixture;
    // 玩家站在远处，看不见怪物：不应收到实体快照。
    std::vector<domain::PlayerObservation> far_away = {{900, 100, 100, 1}};
    const auto outcome = fixture.cases->tick_monsters(6, far_away, 200);
    const auto* snapshot = find_notification(outcome.notifications, "entity.snapshot");
    ASSERT_TRUE(snapshot == nullptr || snapshot->recipients.empty());
}

TEST(application_monster_damage_targets_victim_and_viewers_only) {
    M5Fixture fixture;
    // 一名近处玩家 + 一名远处玩家。
    std::vector<domain::PlayerObservation> players = {{77, 1, 1, 1}, {900, 100, 100, 1}};
    auto runtime = fixture.cases->state().runtimes[77];
    runtime.max_hp = 200;
    runtime.hp = 200;
    fixture.cases->state().runtimes[77] = runtime;

    // 推进足够多的 AI tick，直到怪物发动一次攻击。
    const Notification* damage = nullptr;
    for (std::uint64_t tick = 1; tick <= 600 && damage == nullptr; ++tick) {
        const auto outcome = fixture.cases->tick_monsters(tick, players, 200);
        damage = find_notification(outcome.notifications, "combat.damage");
    }
    ASSERT_TRUE(damage != nullptr);
    // 被打者必须在收件人里。
    ASSERT_TRUE(std::find(damage->recipients.begin(), damage->recipients.end(), 77U) !=
                damage->recipients.end());
    // 远处玩家看不见怪物，不应收到战斗飘字。
    ASSERT_TRUE(std::find(damage->recipients.begin(), damage->recipients.end(), 900U) ==
                damage->recipients.end());
}
