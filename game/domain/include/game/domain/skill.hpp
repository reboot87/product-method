#pragma once

// 技能定义与技能树。
// 5 职业各有独立技能树，配置驱动，领域层只做「可学性判定 + 效果结算」。

#include <string>
#include <vector>

#include "game/domain/attribute_set.hpp"
#include "game/domain/value_types.hpp"

namespace game::domain {

// 单个技能的配置。
struct SkillConfig {
    TemplateId id{0};
    std::string name;
    ClassId ownerClass{ClassId::Warrior};
    SkillKind kind{SkillKind::Active};
    TargetShape target{TargetShape::Enemy};
    // 消耗魔法。
    int manaCost{0};
    // 冷却毫秒。
    int cooldownMs{0};
    // 施法距离（格子）。
    int range{0};
    // AOE 半径（格子），0 表示单体。
    int aoeRadius{0};
    // 伤害/治疗系数，千分比。1500 = 150%。
    int coefficient{1000};
    // 技能等级上限。
    int maxRank{10};
    // 升级到第 N 级所需技能点。
    std::vector<int> rankCosts;
    // 前置技能（同一技能树内的依赖）。
    std::vector<TemplateId> prerequisites;
    // 被动技能提供的属性加成。
    AttributeSet passiveBonus;
};

// 技能表：加载后按 id 索引。
class SkillTable {
public:
    void add(const SkillConfig& config);
    const SkillConfig* find(TemplateId id) const;
    bool contains(TemplateId id) const { return find(id) != nullptr; }
    std::size_t size() const { return configs_.size(); }
    const std::vector<SkillConfig>& all() const { return configs_; }

    // 校验引用完整性：前置技能必须存在且同职业。
    // 返回 false 时调用方应中止加载（缺字段或非法引用直接启动失败）。
    bool validate(std::string* error) const;

private:
    std::vector<SkillConfig> configs_;
};

// 已学习的技能及其等级。
struct LearnedSkill {
    TemplateId id{0};
    int rank{1};
};

// 技能树状态：玩家已学技能。
class SkillTree {
public:
    // 学习/升级前置校验。返回 false 表示条件不满足。
    // reasons 由调用方写入，用于给客户端明确提示。
    bool canLearn(const SkillTable& table,
                  const LearnedSkill* existing,
                  TemplateId skillId,
                  int availableSkillPoints,
                  std::string* reason) const;

    // 消耗技能点学习或升级。调用方需先通过 canLearn。
    // 返回实际消耗的技能点（0 表示未学习成功）；由调用方扣减点数。
    int learn(const SkillTable& table, TemplateId skillId);

    const std::vector<LearnedSkill>& learned() const { return learned_; }
    int rankOf(TemplateId skillId) const;

    // 汇总所有已学被动技能的属性加成。
    AttributeSet passiveBonus(const SkillTable& table) const;

private:
    std::vector<LearnedSkill> learned_;
};

} // namespace game::domain
