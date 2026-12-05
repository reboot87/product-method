#include "game/domain/nation_war.hpp"
#include "game/domain/quest.hpp"

#include "test_framework.hpp"

using namespace game::domain;

// ============ 任务系统 ============

namespace {

QuestDefinition buildKillQuest() {
    QuestDefinition definition;
    definition.id = 1;
    definition.name = "剿灭山贼";
    definition.type = QuestType::Main;
    definition.requiredLevel = 5;
    definition.autoTurnIn = true;

    QuestObjective objective;
    objective.kind = ObjectiveKind::KillMonster;
    objective.target = 1001;
    objective.required = 3;
    definition.objectives.push_back(objective);

    definition.reward.experience = 500;
    definition.reward.silver = 200;
    definition.reward.reputation = 10;
    return definition;
}

} // namespace

TEST(quest_rejects_accept_when_level_too_low) {
    const QuestDefinition definition = buildKillQuest();
    QuestStateMachine machine;
    std::string reason;
    ASSERT_TRUE(!machine.canAccept(definition, 3, nullptr, &reason));
    ASSERT_EQ(reason, std::string("等级不足"));
    ASSERT_TRUE(machine.canAccept(definition, 5, nullptr, &reason));
}

TEST(quest_requires_prerequisite_quest_turned_in) {
    QuestDefinition definition = buildKillQuest();
    definition.prerequisite = 99;

    QuestStateMachine machine;
    std::string reason;
    ASSERT_TRUE(!machine.canAccept(definition, 10, nullptr, &reason));

    QuestProgress prerequisite;
    prerequisite.id = 99;
    prerequisite.accepted = true;
    prerequisite.turnedIn = true;
    ASSERT_TRUE(machine.canAccept(definition, 10, &prerequisite, &reason));

    QuestProgress unfinished;
    unfinished.id = 99;
    unfinished.accepted = true;
    unfinished.turnedIn = false;
    ASSERT_TRUE(!machine.canAccept(definition, 10, &unfinished, &reason));
}

TEST(quest_progress_increments_only_matching_objective) {
    const QuestDefinition definition = buildKillQuest();
    QuestStateMachine machine;
    QuestProgress progress = machine.startProgress(definition, 10);
    ASSERT_EQ(progress.objectives.size(), std::size_t(1));
    ASSERT_EQ(progress.objectives[0].progress, 0);

    ASSERT_TRUE(machine.advance(progress, ObjectiveKind::KillMonster, 1001, 2));
    ASSERT_EQ(progress.objectives[0].progress, 2);

    // 目标 id 不匹配则不推进。
    ASSERT_TRUE(!machine.advance(progress, ObjectiveKind::KillMonster, 2002, 5));
    ASSERT_EQ(progress.objectives[0].progress, 2);
}

TEST(quest_progress_is_capped_at_required_count) {
    const QuestDefinition definition = buildKillQuest();
    QuestStateMachine machine;
    QuestProgress progress = machine.startProgress(definition, 10);

    machine.advance(progress, ObjectiveKind::KillMonster, 1001, 99);
    ASSERT_EQ(progress.objectives[0].progress, 3);
    ASSERT_TRUE(progress.objectives[0].complete());
}

TEST(quest_cannot_turn_in_before_objectives_complete) {
    const QuestDefinition definition = buildKillQuest();
    QuestStateMachine machine;
    QuestProgress progress = machine.startProgress(definition, 10);

    ASSERT_TRUE(!machine.canTurnIn(progress));
    machine.advance(progress, ObjectiveKind::KillMonster, 1001, 3);
    ASSERT_TRUE(machine.canTurnIn(progress));
}

TEST(quest_turn_in_grants_reward_once) {
    const QuestDefinition definition = buildKillQuest();
    QuestStateMachine machine;
    machine.addDefinition(definition);

    QuestProgress progress = machine.startProgress(definition, 10);
    machine.advance(progress, ObjectiveKind::KillMonster, 1001, 3);

    QuestReward granted;
    ASSERT_TRUE(machine.turnIn(progress, granted));
    ASSERT_EQ(granted.experience, 500);
    ASSERT_EQ(granted.silver, 200);
    ASSERT_EQ(granted.reputation, 10);
    ASSERT_TRUE(progress.turnedIn);

    // 重复提交无效。
    QuestReward second;
    ASSERT_TRUE(!machine.turnIn(progress, second));
}

TEST(quest_advance_ignores_unaccepted_progress) {
    const QuestDefinition definition = buildKillQuest();
    QuestStateMachine machine;
    QuestProgress progress = machine.startProgress(definition, 10);
    progress.accepted = false;

    ASSERT_TRUE(!machine.advance(progress, ObjectiveKind::KillMonster, 1001, 3));
    ASSERT_EQ(progress.objectives[0].progress, 0);
}

TEST(quest_advance_ignores_turned_in_progress) {
    const QuestDefinition definition = buildKillQuest();
    QuestStateMachine machine;
    QuestProgress progress = machine.startProgress(definition, 10);
    progress.turnedIn = true;

    ASSERT_TRUE(!machine.advance(progress, ObjectiveKind::KillMonster, 1001, 3));
}

TEST(quest_with_no_objectives_is_not_complete) {
    QuestDefinition definition;
    definition.id = 5;
    definition.name = "空任务";
    QuestStateMachine machine;
    const QuestProgress progress = machine.startProgress(definition, 1);
    ASSERT_TRUE(!machine.objectivesComplete(progress));
}

// ============ 国战 ============

namespace {

WarRules buildWarRules() {
    WarRules rules;
    rules.contributionToScore = 1;
    rules.killScore = 10;
    rules.assistScore = 5;
    rules.killContribution = 10;
    rules.assistContribution = 3;
    rules.officeSoldier = 100;
    rules.officeCaptain = 500;
    rules.officeGeneral = 2000;
    rules.officeKing = 10000;
    return rules;
}

WarState buildWarState() {
    WarState state;
    state.phase = WarPhase::Battle;

    WarObjective gate;
    gate.id = 5001;
    gate.name = "东门";
    gate.kind = ObjectiveKind2::Gate;
    gate.captureScore = 50;
    gate.killScore = 20;
    state.objectives.push_back(gate);

    for (const Nation nation : {Nation::Wei, Nation::Shu, Nation::Wu}) {
        NationWarState nationState;
        nationState.nation = nation;
        state.nations.push_back(nationState);
    }
    return state;
}

} // namespace

TEST(war_kill_adds_score_and_contribution) {
    const WarRules rules = buildWarRules();
    WarState state = buildWarState();

    recordKill(state, rules, 1, Nation::Wei, 10);
    ASSERT_EQ(state.nations[0].score, 10);
    ASSERT_EQ(state.participants.size(), std::size_t(1));
    ASSERT_EQ(state.participants[0].kills, 1);
    ASSERT_EQ(state.participants[0].contribution, 10);
}

TEST(war_kill_ignores_neutral_nation) {
    const WarRules rules = buildWarRules();
    WarState state = buildWarState();

    recordKill(state, rules, 1, Nation::Neutral, 10);
    ASSERT_EQ(state.nations[0].score, 0);
    ASSERT_EQ(state.participants.size(), std::size_t(0));
}

TEST(war_assist_adds_smaller_score_than_kill) {
    const WarRules rules = buildWarRules();
    WarState state = buildWarState();

    recordAssist(state, rules, 1, Nation::Shu, 5);
    ASSERT_EQ(state.nations[1].score, 5);
    ASSERT_EQ(state.participants[0].assists, 1);
    ASSERT_EQ(state.participants[0].contribution, 3);
}

TEST(war_capture_transfers_ownership_and_deducts_previous_owner) {
    const WarRules rules = buildWarRules();
    WarState state = buildWarState();

    recordCapture(state, rules, 5001, Nation::Wei);
    ASSERT_EQ(state.nations[0].score, 50);
    ASSERT_EQ(state.nations[0].ownedObjectives.size(), std::size_t(1));

    // 吴国抢占：魏国失去目标并扣分，吴国加分。
    recordCapture(state, rules, 5001, Nation::Wu);
    ASSERT_EQ(state.nations[0].score, 0);
    ASSERT_EQ(state.nations[0].ownedObjectives.size(), std::size_t(0));
    ASSERT_EQ(state.nations[2].score, 50);
    ASSERT_EQ(state.nations[2].ownedObjectives.size(), std::size_t(1));
}

TEST(war_capture_of_unknown_objective_is_ignored) {
    const WarRules rules = buildWarRules();
    WarState state = buildWarState();

    recordCapture(state, rules, 9999, Nation::Wei);
    ASSERT_EQ(state.nations[0].score, 0);
}

TEST(war_office_follows_contribution_thresholds) {
    const WarRules rules = buildWarRules();
    ASSERT_EQ(officeForContribution(rules, 0), Office::None);
    ASSERT_EQ(officeForContribution(rules, 100), Office::Soldier);
    ASSERT_EQ(officeForContribution(rules, 499), Office::Soldier);
    ASSERT_EQ(officeForContribution(rules, 500), Office::Captain);
    ASSERT_EQ(officeForContribution(rules, 2000), Office::General);
    ASSERT_EQ(officeForContribution(rules, 10000), Office::King);
    ASSERT_EQ(officeForContribution(rules, 999999), Office::King);
}

TEST(war_settlement_picks_highest_scoring_nation) {
    WarState state = buildWarState();
    state.nations[0].score = 120;
    state.nations[1].score = 300;
    state.nations[2].score = 50;

    std::vector<int> scores;
    const Nation winner = settleWar(state, scores);
    ASSERT_EQ(winner, Nation::Shu);
    ASSERT_EQ(scores.size(), std::size_t(3));
    ASSERT_EQ(scores[1], 300);
}

TEST(war_settlement_returns_neutral_on_tie) {
    WarState state = buildWarState();
    state.nations[0].score = 100;
    state.nations[1].score = 100;
    state.nations[2].score = 50;

    std::vector<int> scores;
    ASSERT_EQ(settleWar(state, scores), Nation::Neutral);
}

TEST(war_phase_advance_requires_expected_phase) {
    WarState state = buildWarState();
    ASSERT_TRUE(!advancePhase(state, WarPhase::Signup, WarPhase::Battle));
    ASSERT_EQ(state.phase, WarPhase::Battle);

    ASSERT_TRUE(advancePhase(state, WarPhase::Battle, WarPhase::Settling));
    ASSERT_EQ(state.phase, WarPhase::Settling);
}

TEST(war_contribution_score_scales_with_rules) {
    WarRules rules = buildWarRules();
    rules.contributionToScore = 2;
    ASSERT_EQ(contributionScore(rules, 50), 100);
    ASSERT_EQ(contributionScore(rules, 0), 0);
    ASSERT_EQ(contributionScore(rules, -10), 0);
}
