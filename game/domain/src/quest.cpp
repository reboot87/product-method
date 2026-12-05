#include "game/domain/quest.hpp"

#include <algorithm>

namespace game::domain {

void QuestStateMachine::addDefinition(const QuestDefinition& definition) {
    for (auto& existing : definitions_) {
        if (existing.id == definition.id) {
            existing = definition;
            return;
        }
    }
    definitions_.push_back(definition);
}

const QuestDefinition* QuestStateMachine::findDefinition(TemplateId id) const {
    for (const auto& definition : definitions_) {
        if (definition.id == id) {
            return &definition;
        }
    }
    return nullptr;
}

bool QuestStateMachine::canAccept(const QuestDefinition& definition,
                                  int characterLevel,
                                  const QuestProgress* prerequisiteProgress,
                                  std::string* reason) const {
    if (characterLevel < definition.requiredLevel) {
        if (reason != nullptr) {
            *reason = "等级不足";
        }
        return false;
    }
    // 有前置任务时，前置必须已提交。
    if (definition.prerequisite != 0) {
        if (prerequisiteProgress == nullptr || !prerequisiteProgress->turnedIn) {
            if (reason != nullptr) {
                *reason = "前置任务未完成";
            }
            return false;
        }
    }
    return true;
}

QuestProgress QuestStateMachine::startProgress(const QuestDefinition& definition,
                                               int characterLevel) const {
    QuestProgress progress;
    progress.id = definition.id;
    progress.accepted = true;
    progress.turnedIn = false;
    progress.acceptedLevel = characterLevel;
    for (const auto& objective : definition.objectives) {
        QuestObjective copy = objective;
        copy.progress = 0;
        progress.objectives.push_back(copy);
    }
    return progress;
}

bool QuestStateMachine::advance(QuestProgress& progress,
                                ObjectiveKind kind,
                                TemplateId target,
                                int amount) const {
    if (!progress.accepted || progress.turnedIn || amount <= 0) {
        return false;
    }
    bool changed = false;
    for (auto& objective : progress.objectives) {
        if (objective.kind != kind || objective.target != target) {
            continue;
        }
        if (objective.complete()) {
            continue;
        }
        const int before = objective.progress;
        objective.progress = std::min(objective.required, objective.progress + amount);
        if (objective.progress != before) {
            changed = true;
        }
    }
    return changed;
}

bool QuestStateMachine::objectivesComplete(const QuestProgress& progress) const {
    if (progress.objectives.empty()) {
        return false;
    }
    for (const auto& objective : progress.objectives) {
        if (!objective.complete()) {
            return false;
        }
    }
    return true;
}

bool QuestStateMachine::canTurnIn(const QuestProgress& progress) const {
    return progress.accepted && !progress.turnedIn && objectivesComplete(progress);
}

bool QuestStateMachine::turnIn(QuestProgress& progress, QuestReward& granted) const {
    if (!canTurnIn(progress)) {
        return false;
    }
    const QuestDefinition* definition = findDefinition(progress.id);
    if (definition == nullptr) {
        return false;
    }
    granted = definition->reward;
    progress.turnedIn = true;
    return true;
}

} // namespace game::domain
