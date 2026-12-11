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

std::string_view phase_name(game::domain::WarPhase phase) {
    switch (phase) {
    case game::domain::WarPhase::Idle:
        return kPhaseIdle;
    case game::domain::WarPhase::Signup:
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
    state_.settled.reset();
    state_.war_started_ms = 0;
    state_.next_entity_id = 1;

    for (int index = 0; index < kSeedMonsterCount; ++index) {
        MonsterState monster;
        monster.id = state_.next_entity_id++;
        monster.template_id = kSeedMonsterTemplateBase + static_cast<game::domain::TemplateId>(index);
        monster.level = kSeedMonsterLevel;
        monster.hp = kSeedMonsterHp;
        monster.max_hp = kSeedMonsterHp;
        monster.x = index + 1;
        monster.y = index + 1;
        monster.attack = kSeedMonsterAttack;
        monster.defense = kSeedMonsterDefense;
        state_.monsters.emplace(monster.id, monster);
    }

    if (tables_.equipment_templates != nullptr && !tables_.equipment_templates->empty()) {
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
        DropState drop;
        drop.id = state_.next_entity_id++;
        drop.template_id = monster.template_id;
        drop.x = monster.x;
        drop.y = monster.y;
        state_.drops.emplace(drop.id, drop);
        state_.monsters.erase(target_entity_id);

        fw::Json leave = fw::Json::Object{};
        fw::Json ids = fw::Json::Array{};
        ids.push_back(number(target_entity_id));
        leave["entity_ids"] = std::move(ids);
        Notification leave_notification = make_notification("aoi.leave", std::move(leave));
        leave_notification.aoi_broadcast = true;
        outcome.notifications.push_back(std::move(leave_notification));
        advance_kill_quests(player, monster.template_id, player.player_id,
                            &outcome.notifications);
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
