#include "game/domain/nation_war.hpp"

#include <algorithm>

namespace game::domain {

namespace {

WarParticipant* findParticipant(WarState& state, PlayerId playerId) {
    for (auto& participant : state.participants) {
        if (participant.playerId == playerId) {
            return &participant;
        }
    }
    return nullptr;
}

NationWarState* findNation(WarState& state, Nation nation) {
    for (auto& nationState : state.nations) {
        if (nationState.nation == nation) {
            return &nationState;
        }
    }
    return nullptr;
}

const WarObjective* findObjective(const WarState& state, TemplateId id) {
    for (const auto& objective : state.objectives) {
        if (objective.id == id) {
            return &objective;
        }
    }
    return nullptr;
}

} // namespace

int contributionScore(const WarRules& rules, int contribution) {
    if (contribution <= 0) {
        return 0;
    }
    return contribution * rules.contributionToScore;
}

void recordKill(WarState& state,
                const WarRules& rules,
                PlayerId killer,
                Nation killerNation,
                int killerContribution) {
    if (killerNation == Nation::Neutral) {
        return;
    }
    WarParticipant* participant = findParticipant(state, killer);
    if (participant == nullptr) {
        participant = &state.participants.emplace_back();
        participant->playerId = killer;
        participant->nation = killerNation;
    }
    participant->kills += 1;
    participant->contribution += rules.killContribution;

    NationWarState* nationState = findNation(state, killerNation);
    if (nationState != nullptr) {
        nationState->score += rules.killScore;
    }
    (void)killerContribution;
}

void recordAssist(WarState& state,
                  const WarRules& rules,
                  PlayerId killer,
                  Nation killerNation,
                  int contribution) {
    if (killerNation == Nation::Neutral) {
        return;
    }
    WarParticipant* participant = findParticipant(state, killer);
    if (participant == nullptr) {
        participant = &state.participants.emplace_back();
        participant->playerId = killer;
        participant->nation = killerNation;
    }
    participant->assists += 1;
    participant->contribution += rules.assistContribution;

    NationWarState* nationState = findNation(state, killerNation);
    if (nationState != nullptr) {
        nationState->score += rules.assistScore;
    }
    (void)contribution;
}

void recordCapture(WarState& state,
                   const WarRules& rules,
                   TemplateId objectiveId,
                   Nation capturingNation) {
    if (capturingNation == Nation::Neutral) {
        return;
    }
    const WarObjective* objective = findObjective(state, objectiveId);
    if (objective == nullptr) {
        return;
    }

    NationWarState* nationState = findNation(state, capturingNation);
    if (nationState == nullptr) {
        return;
    }

    // 目标已有归属：原归属国家失去该目标并扣回占领分。
    for (auto& other : state.nations) {
        if (other.nation == capturingNation) {
            continue;
        }
        const auto owned = std::find(other.ownedObjectives.begin(),
                                     other.ownedObjectives.end(),
                                     objectiveId);
        if (owned != other.ownedObjectives.end()) {
            other.ownedObjectives.erase(owned);
            other.score -= objective->captureScore;
            if (other.score < 0) {
                other.score = 0;
            }
        }
    }

    const bool alreadyOwned = std::find(nationState->ownedObjectives.begin(),
                                         nationState->ownedObjectives.end(),
                                         objectiveId) != nationState->ownedObjectives.end();
    if (!alreadyOwned) {
        nationState->ownedObjectives.push_back(objectiveId);
    }
    nationState->score += objective->captureScore;

    // 占领也计入个人贡献。
    for (auto& participant : state.participants) {
        if (participant.nation == capturingNation) {
            participant.captures += 1;
            participant.contribution += rules.assistContribution;
            break;
        }
    }
}

Office officeForContribution(const WarRules& rules, int contribution) {
    if (contribution >= rules.officeKing) {
        return Office::King;
    }
    if (contribution >= rules.officeGeneral) {
        return Office::General;
    }
    if (contribution >= rules.officeCaptain) {
        return Office::Captain;
    }
    if (contribution >= rules.officeSoldier) {
        return Office::Soldier;
    }
    return Office::None;
}

Nation settleWar(const WarState& state, std::vector<int>& nationScores) {
    nationScores.clear();
    int best = -1;
    Nation winner = Nation::Neutral;
    bool tie = false;

    for (const auto& nationState : state.nations) {
        nationScores.push_back(nationState.score);
        if (nationState.score > best) {
            best = nationState.score;
            winner = nationState.nation;
            tie = false;
        } else if (nationState.score == best) {
            tie = true;
        }
    }
    // 平分时无胜者。
    if (tie) {
        return Nation::Neutral;
    }
    return winner;
}

bool advancePhase(WarState& state, WarPhase expected, WarPhase next) {
    if (state.phase != expected) {
        return false;
    }
    state.phase = next;
    return true;
}

} // namespace game::domain
