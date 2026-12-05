#pragma once

// 任务系统：目标追踪与状态机。
// 需求 3.5：接取/进度/提交全走服务端；自动寻路、自动完成交接。
// 领域层只维护状态转换，不做 IO 与寻路。

#include <string>
#include <vector>

#include "game/domain/value_types.hpp"

namespace game::domain {

// 单个任务目标。
struct QuestObjective {
    ObjectiveKind kind{ObjectiveKind::KillMonster};
    // 目标 id：怪物模板 id / 道具模板 id / 等级 / NPC id。
    TemplateId target{0};
    // 需要完成的数量。
    int required{1};
    // 已完成数量。
    int progress{0};

    bool complete() const { return progress >= required; }
};

// 任务奖励。
struct QuestReward {
    int experience{0};
    int silver{0};
    // 道具模板 id 与数量。
    std::vector<std::pair<TemplateId, int>> items;
    // 装备模板 id。
    std::vector<TemplateId> equipment;
    // 声望。
    int reputation{0};
};

// 任务模板。
struct QuestDefinition {
    TemplateId id{0};
    std::string name;
    QuestType type{QuestType::Main};
    // 需求等级。
    int requiredLevel{1};
    // 前置任务 id，0 表示无。
    TemplateId prerequisite{0};
    // 是否自动交接（需求：自动完成交接）。
    bool autoTurnIn{true};
    std::vector<QuestObjective> objectives;
    QuestReward reward;
};

// 玩家任务进度。
struct QuestProgress {
    TemplateId id{0};
    // 是否已接取。
    bool accepted{false};
    // 是否已提交（已领取奖励）。
    bool turnedIn{false};
    std::vector<QuestObjective> objectives;
    // 接取时的等级，用于奖励结算。
    int acceptedLevel{1};
};

// 任务状态机。
// 只持有任务定义（配置表）；玩家进度由上层持有并传入。
class QuestStateMachine {
public:
    // 注册任务定义。同 id 覆盖。
    void addDefinition(const QuestDefinition& definition);
    const QuestDefinition* findDefinition(TemplateId id) const;
    std::size_t size() const { return definitions_.size(); }
    // 全部任务定义（供配置校验遍历前置引用）。
    const std::vector<QuestDefinition>& all() const { return definitions_; }

    // 接取前置校验：等级、前置任务。
    bool canAccept(const QuestDefinition& definition,
                   int characterLevel,
                   const QuestProgress* prerequisiteProgress,
                   std::string* reason) const;

    // 构造初始进度：接取时目标进度归零。调用方负责保存。
    QuestProgress startProgress(const QuestDefinition& definition, int characterLevel) const;

    // 推进目标进度。返回 true 表示本次有变化。
    // 只对已接取且未提交的任务生效。
    bool advance(QuestProgress& progress, ObjectiveKind kind, TemplateId target, int amount) const;

    // 是否所有目标已完成。
    bool objectivesComplete(const QuestProgress& progress) const;

    // 是否可提交：已接取、未提交、目标全完成。
    bool canTurnIn(const QuestProgress& progress) const;

    // 提交并结算奖励。重复提交返回 false。
    bool turnIn(QuestProgress& progress, QuestReward& granted) const;

private:
    std::vector<QuestDefinition> definitions_;
};

} // namespace game::domain
