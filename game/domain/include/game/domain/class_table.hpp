#pragma once

// 职业定义与成长曲线。
// 5 职业一次性完整实现，数值全部来自配置表（config/game/*.json），
// 领域层只负责「按等级算属性」这一纯函数。

#include <string>
#include <vector>

#include "game/domain/attribute_set.hpp"
#include "game/domain/value_types.hpp"

namespace game::domain {

// 职业配置。
struct ClassConfig {
    ClassId id{ClassId::Warrior};
    std::string name;
    std::string description;
    // 允许使用的武器标签（如 "sword"/"staff"）；空表示不限制。
    std::vector<std::string> weaponTags;
    // 1 级时的基础属性（固定部分，不随等级变化）。
    AttributeSet baseStats;
    // 每级成长属性：level N 的属性 = baseStats + growthPerLevel * (N - 1)。
    AttributeSet growthPerLevel;
    // 每级自动获得的属性点数量。
    int attributePointsPerLevel{0};
    // 每级获得的技能点数量。
    int skillPointsPerLevel{0};
    // 初始技能（职业技能树的根节点）。
    std::vector<TemplateId> initialSkills;
    // 自动加点的权重（属性 -> 权重）。权重为 0 的属性不会被自动分配。
    std::vector<std::pair<StatType, int>> autoAllocateWeights;
};

// 职业表：加载后按 id 索引。
class ClassTable {
public:
    void add(const ClassConfig& config);
    // 返回 nullptr 表示未定义。
    const ClassConfig* find(ClassId id) const;
    bool contains(ClassId id) const { return find(id) != nullptr; }
    std::size_t size() const { return configs_.size(); }
    const std::vector<ClassConfig>& all() const { return configs_; }

    // 按等级计算职业基础属性（不含装备、不含加点）。
    // 等级 < 1 视为 1 级；职业未定义时返回全零。
    AttributeSet attributesAt(ClassId id, int level) const;

private:
    std::vector<ClassConfig> configs_;
};

} // namespace game::domain
