#include "game/domain/skill.hpp"

namespace game::domain {

void SkillTable::add(const SkillConfig& config) {
    for (auto& existing : configs_) {
        if (existing.id == config.id) {
            existing = config;
            return;
        }
    }
    configs_.push_back(config);
}

const SkillConfig* SkillTable::find(TemplateId id) const {
    for (const auto& config : configs_) {
        if (config.id == id) {
            return &config;
        }
    }
    return nullptr;
}

bool SkillTable::validate(std::string* error) const {
    for (const auto& config : configs_) {
        for (const TemplateId prerequisite : config.prerequisites) {
            const SkillConfig* prereq = find(prerequisite);
            if (prereq == nullptr) {
                if (error != nullptr) {
                    *error = "技能 " + config.name + " 的前置技能 " +
                             std::to_string(prerequisite) + " 不存在";
                }
                return false;
            }
            if (prereq->ownerClass != config.ownerClass) {
                if (error != nullptr) {
                    *error = "技能 " + config.name + " 的前置技能不属于同一职业";
                }
                return false;
            }
        }
        if (config.maxRank <= 0) {
            if (error != nullptr) {
                *error = "技能 " + config.name + " 的等级上限非法";
            }
            return false;
        }
        // rankCosts 的长度必须等于 maxRank：从 1 级学到满级共需 maxRank 次消耗。
        if (static_cast<int>(config.rankCosts.size()) != config.maxRank) {
            if (error != nullptr) {
                *error = "技能 " + config.name + " 的 rankCosts 数量(" +
                         std::to_string(config.rankCosts.size()) + ")与 maxRank(" +
                         std::to_string(config.maxRank) + ")不一致";
            }
            return false;
        }
        for (const int cost : config.rankCosts) {
            if (cost < 0) {
                if (error != nullptr) {
                    *error = "技能 " + config.name + " 的 rankCosts 含非法数值";
                }
                return false;
            }
        }
    }
    return true;
}

bool SkillTree::canLearn(const SkillTable& table,
                         const LearnedSkill* existing,
                         TemplateId skillId,
                         int availableSkillPoints,
                         std::string* reason) const {
    const SkillConfig* config = table.find(skillId);
    if (config == nullptr) {
        if (reason != nullptr) {
            *reason = "技能不存在";
        }
        return false;
    }

    const int currentRank = existing != nullptr ? existing->rank : 0;
    if (currentRank >= config->maxRank) {
        if (reason != nullptr) {
            *reason = "技能已满级";
        }
        return false;
    }

    // 前置技能必须都已学到对应等级（前置至少 1 级）。
    for (const TemplateId prerequisite : config->prerequisites) {
        const int prereqRank = rankOf(prerequisite);
        if (prereqRank < 1) {
            if (reason != nullptr) {
                *reason = "缺少前置技能 " + std::to_string(prerequisite);
            }
            return false;
        }
    }

    // 消耗：第 1 级用 rankCosts[0]，升到第 N 级用 rankCosts[N-1]。
    const std::size_t costIndex = static_cast<std::size_t>(currentRank);
    if (costIndex >= config->rankCosts.size()) {
        if (reason != nullptr) {
            *reason = "技能等级配置缺失";
        }
        return false;
    }
    const int cost = config->rankCosts[costIndex];
    if (availableSkillPoints < cost) {
        if (reason != nullptr) {
            *reason = "技能点不足";
        }
        return false;
    }
    return true;
}

int SkillTree::learn(const SkillTable& table, TemplateId skillId) {
    const SkillConfig* config = table.find(skillId);
    if (config == nullptr) {
        return 0;
    }
    const int currentRank = rankOf(skillId);
    if (currentRank >= config->maxRank) {
        return 0;
    }
    const std::size_t costIndex = static_cast<std::size_t>(currentRank);
    if (costIndex >= config->rankCosts.size()) {
        return 0;
    }
    const int cost = config->rankCosts[costIndex];
    for (auto& learned : learned_) {
        if (learned.id == skillId) {
            learned.rank += 1;
            return cost;
        }
    }
    LearnedSkill learned;
    learned.id = skillId;
    learned.rank = 1;
    learned_.push_back(learned);
    return cost;
}

int SkillTree::rankOf(TemplateId skillId) const {
    for (const auto& learned : learned_) {
        if (learned.id == skillId) {
            return learned.rank;
        }
    }
    return 0;
}

AttributeSet SkillTree::passiveBonus(const SkillTable& table) const {
    AttributeSet total;
    for (const auto& learned : learned_) {
        const SkillConfig* config = table.find(learned.id);
        if (config == nullptr || config->kind != SkillKind::Passive) {
            continue;
        }
        // 被动加成按技能等级线性叠加。
        for (int i = 0; i < learned.rank; ++i) {
            total += config->passiveBonus;
        }
    }
    return total;
}

} // namespace game::domain
