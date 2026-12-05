#pragma once

// 经验、升级、属性点分配。
// 需求 3.1：自动升级分配属性点，提供手动加点开关。

#include <string>
#include <utility>
#include <vector>

#include "game/domain/attribute_set.hpp"
#include "game/domain/value_types.hpp"

namespace game::domain {

// 等级曲线配置。
struct LevelCurve {
    // 升到 level+1 所需经验，索引 0 对应 1->2。
    std::vector<int> expToNext;
    // 等级上限。
    int maxLevel{100};
};

// 升级结果。
struct LevelUpResult {
    int fromLevel{0};
    int toLevel{0};
    int gainedExp{0};
    int leftoverExp{0};
    // 升级获得的属性点总数。
    int attributePointsGained{0};
    // 升级获得的技能点总数。
    int skillPointsGained{0};
    // 是否连升多级。
    int levelsGained{0};
};

// 经验与升级规则。
struct ProgressionRules {
    LevelCurve curve;
    // 每级属性点。
    int attributePointsPerLevel{5};
    // 每级技能点。
    int skillPointsPerLevel{1};
};

// 加上经验并处理连升。
// 溢出经验按曲线继续升级，直到等级上限；到达上限时经验不再累积。
LevelUpResult addExperience(int currentLevel,
                            int currentExp,
                            int expGain,
                            const ProgressionRules& rules,
                            int& newLevel,
                            int& newExp,
                            int& attributePointsGained,
                            int& skillPointsGained);

// 分配属性点：把 points 点加到指定属性上。
// 剩余点不足时返回实际分配数量。
int allocateAttributePoints(AttributeSet& attributes,
                            StatType stat,
                            int points,
                            int remainingPoints);

// 自动加点：按职业成长权重把点数分配到多个属性。
// 返回分配明细，便于日志与客户端展示。
std::string autoAllocate(AttributeSet& attributes,
                          int points,
                          const std::vector<std::pair<StatType, int>>& weights);

} // namespace game::domain
