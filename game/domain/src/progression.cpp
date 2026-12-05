#include "game/domain/progression.hpp"

#include <algorithm>
#include <string>

namespace game::domain {

LevelUpResult addExperience(int currentLevel,
                            int currentExp,
                            int expGain,
                            const ProgressionRules& rules,
                            int& newLevel,
                            int& newExp,
                            int& attributePointsGained,
                            int& skillPointsGained) {
    LevelUpResult result;
    result.fromLevel = currentLevel;
    result.gainedExp = expGain;

    if (currentLevel < 1) {
        currentLevel = 1;
    }
    if (expGain < 0) {
        expGain = 0;
    }

    int level = currentLevel;
    int exp = currentExp + expGain;
    int attrPoints = 0;
    int skillPoints = 0;

    const int maxLevel = rules.curve.maxLevel > 0 ? rules.curve.maxLevel : 1;
    // 连升：只要经验够且未达等级上限就继续升级。
    while (level < maxLevel) {
        const std::size_t index = static_cast<std::size_t>(level - 1);
        if (index >= rules.curve.expToNext.size()) {
            break;
        }
        const int needed = rules.curve.expToNext[index];
        if (needed <= 0 || exp < needed) {
            break;
        }
        exp -= needed;
        level += 1;
        attrPoints += rules.attributePointsPerLevel;
        skillPoints += rules.skillPointsPerLevel;
    }

    // 达到等级上限后经验不再累积（清零，避免下次升级瞬间溢出）。
    if (level >= maxLevel) {
        exp = 0;
    }

    result.toLevel = level;
    result.levelsGained = level - currentLevel;
    result.leftoverExp = exp;
    result.attributePointsGained = attrPoints;
    result.skillPointsGained = skillPoints;

    newLevel = level;
    newExp = exp;
    attributePointsGained = attrPoints;
    skillPointsGained = skillPoints;
    return result;
}

int allocateAttributePoints(AttributeSet& attributes,
                            StatType stat,
                            int points,
                            int remainingPoints) {
    if (points <= 0 || remainingPoints <= 0) {
        return 0;
    }
    const int usable = std::min(points, remainingPoints);
    attributes.set(stat, attributes.get(stat) + usable);
    return usable;
}

std::string autoAllocate(AttributeSet& attributes,
                          int points,
                          const std::vector<std::pair<StatType, int>>& weights) {
    if (points <= 0 || weights.empty()) {
        return std::string{};
    }

    int totalWeight = 0;
    for (const auto& entry : weights) {
        if (entry.second > 0) {
            totalWeight += entry.second;
        }
    }
    if (totalWeight <= 0) {
        return std::string{};
    }

    int remaining = points;
    std::string detail;
    for (const auto& entry : weights) {
        if (entry.second <= 0 || remaining <= 0) {
            continue;
        }
        // 按权重分配，整除向下取整，余数在最后一步补齐。
        const int share = (remaining * entry.second) / totalWeight;
        if (share <= 0) {
            continue;
        }
        attributes.set(entry.first, attributes.get(entry.first) + share);
        remaining -= share;
        if (!detail.empty()) {
            detail += ',';
        }
        detail += statTypeName(entry.first);
        detail += "+";
        detail += std::to_string(share);
    }

    // 余数补给第一个有权重的属性，保证点数不浪费。
    if (remaining > 0) {
        for (const auto& entry : weights) {
            if (entry.second > 0) {
                attributes.set(entry.first, attributes.get(entry.first) + remaining);
                if (!detail.empty()) {
                    detail += ',';
                }
                detail += statTypeName(entry.first);
                detail += "+";
                detail += std::to_string(remaining);
                break;
            }
        }
    }
    return detail;
}

} // namespace game::domain
