#pragma once

// 战斗结算：伤害公式、命中闪避、暴击、属性克制。
// 纯函数 + 注入随机源，无 IO、无副作用。
//
// 伤害公式（对齐需求 3.2）：
//   基础伤害 = (攻击力 - 防御力) * 技能系数
//   浮动     = 基础伤害 * [minVar, maxVar] 千分比区间
//   暴击     = 独立判定，命中则乘暴击倍率
// 浮动区间收窄以保证「爽感」，同时保留随机性避免战斗可被完全预测。

#include <vector>

#include "game/domain/attribute_set.hpp"
#include "game/domain/rng.hpp"
#include "game/domain/value_types.hpp"

namespace game::domain {

// 战斗全局规则（配置驱动）。
struct CombatRules {
    // 伤害浮动下限/上限，千分比。默认 [900, 1100] 即 ±10%。
    int minVariance{900};
    int maxVariance{1100};
    // 暴击倍率，千分比。1500 = 150%。
    int critMultiplier{1500};
    // 最低伤害保底，避免高防目标完全免疫导致的负反馈。
    int minDamage{1};
    // 命中基础值，千分点。角色命中与目标闪避做差后换算。
    int baseHit{950};
    // 防御减伤上限系数：防御最多只能抵消attack 的这个比例（千分比）。
    int maxDefenseReduction{800};
    // 等级压制：每级差带来的伤害修正，千分比。
    int levelPenalty{50};
};

// 一次攻击的完整上下文。
struct Combatant {
    EntityId id{0};
    int level{1};
    AttributeSet attributes;
    // 元素/物理攻击类型标记，用于防御类型选择。
    bool magicBased{false};
};

// 伤害结算结果。
struct DamageResult {
    int amount{0};
    bool crit{false};
    bool dodged{false};
    bool killed{false};
    // 保留中间量，供战斗日志与飘字展示。
    int rawBeforeVariance{0};
    int defenseAbsorbed{0};
};

// 单次伤害结算。
// attacker/defender 为输入，currentHp 为目标当前血量（用于判定击杀）。
DamageResult resolveDamage(const Combatant& attacker,
                            const Combatant& defender,
                            int skillCoefficient,
                            int currentHp,
                            const CombatRules& rules,
                            Rng& rng);

// 范围伤害：对一组目标逐一结算，返回与输入同序的结果。
std::vector<DamageResult> resolveAreaDamage(const Combatant& attacker,
                                             const std::vector<Combatant>& targets,
                                             const std::vector<int>& currentHps,
                                             int skillCoefficient,
                                             const CombatRules& rules,
                                             Rng& rng);

// 治疗结算：治疗量受技能系数与法攻影响，不受浮动影响（避免"奶量抖动"）。
int resolveHeal(const Combatant& healer, const Combatant& target, int skillCoefficient);

} // namespace game::domain
