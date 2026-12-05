#include "game/domain/equipment.hpp"

#include <algorithm>

namespace game::domain {

namespace {

int starMultiplierFor(const EquipmentRules& rules, int star) {
    for (const auto& rule : rules.starMultipliers) {
        if (rule.star == star) {
            return rule.perMille;
        }
    }
    // 未配置的星级按 100%（不额外加成）处理。
    return kPerMille;
}

const StarUpgradeRule* starRuleFor(const EquipmentRules& rules, int fromStar) {
    for (const auto& rule : rules.starUpgrades) {
        if (rule.fromStar == fromStar) {
            return &rule;
        }
    }
    return nullptr;
}

// 按权重抽取一个词条池条目。
const AffixPool* pickAffixPool(const std::vector<AffixPool>& pool, Rng& rng) {
    int totalWeight = 0;
    for (const auto& entry : pool) {
        if (entry.weight > 0) {
            totalWeight += entry.weight;
        }
    }
    if (totalWeight <= 0) {
        return nullptr;
    }
    int roll = rng.range_inclusive(1, totalWeight);
    for (const auto& entry : pool) {
        if (entry.weight <= 0) {
            continue;
        }
        roll -= entry.weight;
        if (roll <= 0) {
            return &entry;
        }
    }
    return &pool.back();
}

} // namespace

AttributeSet equipmentStats(const EquipmentInstance& instance,
                             const EquipmentTemplate& templateDef,
                             const EquipmentRules& rules) {
    // 基础属性随星级乘算（高星差距明显）与精炼线性叠加。
    const int multiplier = starMultiplierFor(rules, instance.star);
    AttributeSet total = templateDef.baseStats.scaled(multiplier);

    if (instance.refine > 0) {
        const int capped = std::min(instance.refine, rules.maxRefine);
        total += templateDef.baseStats.scaled(rules.refinePerMille * capped);
    }

    for (const auto& affix : instance.affixes) {
        if (affix.percentage) {
            // 百分比词条按基础属性乘算。
            total += templateDef.baseStats.scaled(affix.value);
        } else {
            total.set(affix.stat, total.get(affix.stat) + affix.value);
        }
    }
    return total;
}

bool canEquip(const EquipmentTemplate& templateDef,
              int characterLevel,
              ClassId characterClass,
              Nation characterNation) {
    if (characterLevel < templateDef.requiredLevel) {
        return false;
    }
    if (!templateDef.requiredClasses.empty()) {
        const bool matched = std::any_of(
            templateDef.requiredClasses.begin(),
            templateDef.requiredClasses.end(),
            [characterClass](ClassId allowed) { return allowed == characterClass; });
        if (!matched) {
            return false;
        }
    }
    if (!templateDef.requiredNations.empty()) {
        const bool matched = std::any_of(
            templateDef.requiredNations.begin(),
            templateDef.requiredNations.end(),
            [characterNation](Nation allowed) { return allowed == characterNation; });
        if (!matched) {
            return false;
        }
    }
    return true;
}

EquipmentInstance rollEquipment(const EquipmentTemplate& templateDef,
                                ItemId instanceId,
                                const EquipmentRules& rules,
                                Rng& rng) {
    EquipmentInstance instance;
    instance.instanceId = instanceId;
    instance.templateId = templateDef.id;
    instance.star = 1;
    instance.refine = 0;
    instance.slot = templateDef.slot;
    instance.quality = templateDef.quality;
    instance.setId = templateDef.setId;

    // 词条数量受品质限制，且不超过池子大小。
    const std::size_t maxAffixes = std::min(static_cast<std::size_t>(templateDef.affixCount),
                                             templateDef.affixPool.size());
    for (std::size_t i = 0; i < maxAffixes; ++i) {
        const AffixPool* pool = pickAffixPool(templateDef.affixPool, rng);
        if (pool == nullptr) {
            break;
        }
        Affix affix;
        affix.stat = pool->stat;
        affix.percentage = pool->percentage;
        affix.value = rng.range_inclusive(pool->minValue, pool->maxValue);
        instance.affixes.push_back(affix);
    }
    (void)rules;
    return instance;
}

bool upgradeStar(EquipmentInstance& instance,
                 const EquipmentRules& rules,
                 int& silverCost,
                 int& materialCost,
                 Rng& rng) {
    silverCost = 0;
    materialCost = 0;

    if (instance.star >= rules.maxStar) {
        return false;
    }
    const StarUpgradeRule* rule = starRuleFor(rules, instance.star);
    if (rule == nullptr) {
        return false;
    }

    silverCost = rule->silverCost;
    materialCost = rule->materialCost;

    // 升星失败不掉星（需求 3.4）：材料已消耗，星级保持不变。
    if (!rng.chance(rule->successPerMille)) {
        return false;
    }
    instance.star += 1;
    return true;
}

AttributeSet setBonusFor(const std::vector<EquipmentInstance>& equipped,
                         const std::vector<SetDefinition>& sets) {
    // 统计每个套装已装备件数。
    std::vector<std::pair<int, int>> counts;
    for (const auto& instance : equipped) {
        if (instance.setId <= 0) {
            continue;
        }
        bool found = false;
        for (auto& entry : counts) {
            if (entry.first == instance.setId) {
                entry.second += 1;
                found = true;
                break;
            }
        }
        if (!found) {
            counts.emplace_back(instance.setId, 1);
        }
    }

    AttributeSet total;
    for (const auto& set : sets) {
        int pieces = 0;
        for (const auto& entry : counts) {
            if (entry.first == set.id) {
                pieces = entry.second;
                break;
            }
        }
        if (pieces <= 0) {
            continue;
        }
        // 取所有已达成档位的加成并累加（2 件档 + 4 件档同时生效）。
        for (const auto& bonus : set.bonuses) {
            if (pieces >= bonus.first) {
                total += bonus.second;
            }
        }
    }
    return total;
}

int gemSlotCount(const EquipmentRules& rules, int star) {
    int slots = 0;
    for (const auto& entry : rules.gemSlotsByStar) {
        if (star >= entry.first && entry.second > slots) {
            slots = entry.second;
        }
    }
    return slots;
}

} // namespace game::domain
