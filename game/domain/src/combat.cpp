#include "game/domain/combat.hpp"

#include <algorithm>

namespace game::domain {

namespace {

// 取攻击方对应类型的攻击力与防御方对应类型的防御力。
// 魔法攻击对应魔法防御，物理攻击对应物理防御。
int attackValue(const Combatant& combatant) {
    return combatant.magicBased ? combatant.attributes.get(StatType::MagicAttack)
                                : combatant.attributes.get(StatType::PhysAttack);
}

int defenseValue(const Combatant& combatant) {
    return combatant.magicBased ? combatant.attributes.get(StatType::MagicDefense)
                                : combatant.attributes.get(StatType::PhysDefense);
}

// 防御削减：防御不能完全抵消攻击，最多抵消 maxDefenseReduction 比例的攻击力。
// 避免堆防导致零伤害的负反馈，同时保留防御价值。
int effectiveDamage(int attack, int defense, const CombatRules& rules) {
    if (attack <= 0) {
        return rules.minDamage;
    }
    if (defense < 0) {
        defense = 0;
    }
    // 削减上限基于攻击力而非防御值：防御再高也至少留下上限比例的伤害。
    const int capped = (attack * rules.maxDefenseReduction) / kPerMille;
    int after = attack - defense;
    if (after < attack - capped) {
        after = attack - capped;
    }
    return after > rules.minDamage ? after : rules.minDamage;
}

} // namespace

DamageResult resolveDamage(const Combatant& attacker,
                            const Combatant& defender,
                            int skillCoefficient,
                            int currentHp,
                            const CombatRules& rules,
                            Rng& rng) {
    DamageResult result;

    // 命中/闪避判定：命中点 - 闪避点，得到千分比命中率。
    const int hit = attacker.attributes.get(StatType::Hit);
    const int dodge = defender.attributes.get(StatType::Dodge);
    const int hitChance = rules.baseHit + hit - dodge;
    if (hitChance < 0) {
        result.dodged = true;
        result.amount = 0;
        return result;
    }
    if (!rng.chance(hitChance > kPerMille ? kPerMille : hitChance)) {
        result.dodged = true;
        result.amount = 0;
        return result;
    }

    const int attack = attackValue(attacker);
    const int defense = defenseValue(defender);
    const int afterDefense = effectiveDamage(attack, defense, rules);
    result.defenseAbsorbed = attack > afterDefense ? attack - afterDefense : 0;

    // 等级压制：等级每高 1 点提升伤害，等级每低 1 点降低伤害。
    const int levelDiff = attacker.level - defender.level;
    int levelFactor = kPerMille + levelDiff * rules.levelPenalty;
    if (levelFactor < 0) {
        levelFactor = 0;
    }

    // 基础伤害 = (攻击 - 防御) × 技能系数 × 等级修正
    long long base = (static_cast<long long>(afterDefense) * skillCoefficient * levelFactor) / (kPerMille * kPerMille);
    if (base < rules.minDamage) {
        base = rules.minDamage;
    }
    result.rawBeforeVariance = static_cast<int>(base);

    // 随机浮动：区间收窄以保证爽感（需求 3.2）。
    const int variance = rng.range_inclusive(rules.minVariance, rules.maxVariance);
    long long amount = (base * variance) / kPerMille;

    // 暴击独立判定。
    const int critChance = attacker.attributes.get(StatType::Crit);
    if (critChance > 0 && rng.chance(critChance > kPerMille ? kPerMille : critChance)) {
        result.crit = true;
        amount = (amount * rules.critMultiplier) / kPerMille;
    }

    if (amount < rules.minDamage) {
        amount = rules.minDamage;
    }
    if (amount > INT32_MAX) {
        amount = INT32_MAX;
    }
    result.amount = static_cast<int>(amount);
    result.killed = currentHp > 0 && result.amount >= currentHp;
    return result;
}

std::vector<DamageResult> resolveAreaDamage(const Combatant& attacker,
                                             const std::vector<Combatant>& targets,
                                             const std::vector<int>& currentHps,
                                             int skillCoefficient,
                                             const CombatRules& rules,
                                             Rng& rng) {
    std::vector<DamageResult> results;
    results.reserve(targets.size());
    for (std::size_t i = 0; i < targets.size(); ++i) {
        const int hp = i < currentHps.size() ? currentHps[i] : 0;
        results.push_back(resolveDamage(attacker, targets[i], skillCoefficient, hp, rules, rng));
    }
    return results;
}

int resolveHeal(const Combatant& healer, const Combatant& target, int skillCoefficient) {
    const int magicAttack = healer.attributes.get(StatType::MagicAttack);
    long long amount = (static_cast<long long>(magicAttack) * skillCoefficient) / kPerMille;
    if (amount < 0) {
        amount = 0;
    }
    // 治疗不超过目标最大生命。
    const int maxHp = target.attributes.get(StatType::MaxHp);
    if (amount > maxHp) {
        amount = maxHp;
    }
    return static_cast<int>(amount);
}

} // namespace game::domain
