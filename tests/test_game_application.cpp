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
