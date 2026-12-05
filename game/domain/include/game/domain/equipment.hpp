#pragma once

// 装备系统：部位、品质、词条、升星、精炼、宝石、套装、绑定。
// 关键设计要求（需求 3.4）：升星失败不掉星，降低挫败感；
// 高星装备战力差距明显，因此星级对属性的加成是乘算而非加算。

#include <string>
#include <vector>

#include "game/domain/attribute_set.hpp"
#include "game/domain/rng.hpp"
#include "game/domain/value_types.hpp"

namespace game::domain {

// 单条词条。
struct Affix {
    StatType stat{StatType::MaxHp};
    // 数值：加法词条为绝对值；百分比词条用千分比。
    int value{0};
    // 百分比词条按基础属性乘算。
    bool percentage{false};
};

// 一条词条的可掉落范围。
struct AffixPool {
    StatType stat{StatType::MaxHp};
    int minValue{0};
    int maxValue{0};
    bool percentage{false};
    // 权重，越大越常见。
    int weight{100};
};

// 装备模板（配置表条目）。
struct EquipmentTemplate {
    TemplateId id{0};
    std::string name;
    EquipmentSlot slot{EquipmentSlot::Weapon};
    Quality quality{Quality::White};
    // 需求等级。
    int requiredLevel{1};
    // 需求职业：空表示通用。
    std::vector<ClassId> requiredClasses;
    // 需求国家：空表示通用。
    std::vector<Nation> requiredNations;
    // 基础属性（白色底值）。
    AttributeSet baseStats;
    // 该品质可附带的词条数量。
    int affixCount{0};
    // 词条池。
    std::vector<AffixPool> affixPool;
    // 套装 id，0 表示不属于套装。
    int setId{0};
    // 是否可交易。
    bool tradable{true};
    // 武器标签，用于职业限制。
    std::string weaponTag;
};

// 套装定义。
struct SetDefinition {
    int id{0};
    std::string name;
    // 件数 -> 属性加成。
    std::vector<std::pair<int, AttributeSet>> bonuses;
};

// 升星消耗与成功率配置。
struct StarUpgradeRule {
    // 目标星级索引：规则 N 对应从 N 升到 N+1。
    int fromStar{1};
    // 消耗银两。
    int silverCost{0};
    // 消耗材料数量。
    int materialCost{0};
    // 成功率千分比。
    int successPerMille{1000};
};

// 升星后的属性倍率表：星级 N 的乘数（千分比）。
// 高星差距明显 → 乘数随星级递增且非线性。
struct StarMultiplierRule {
    int star{1};
    int perMille{1000};
};

// 装备实例（玩家持有的一件装备）。
struct EquipmentInstance {
    ItemId instanceId{0};
    TemplateId templateId{0};
    // 当前星级，1..15。
    int star{1};
    // 精炼等级，0 起。
    int refine{0};
    // 随机词条。
    std::vector<Affix> affixes;
    // 绑定状态：已绑定不可交易。
    bool bound{false};
    // 装备者（未装备时为 0）。
    PlayerId owner{0};
    EquipmentSlot slot{EquipmentSlot::Weapon};
    Quality quality{Quality::White};
    // 所属套装 id，0 表示不属于任何套装。
    int setId{0};
};

// 装备系统的规则集合（配置驱动）。
struct EquipmentRules {
    int maxStar{15};
    std::vector<StarUpgradeRule> starUpgrades;
    std::vector<StarMultiplierRule> starMultipliers;
    // 精炼每级加成（千分比），精炼等级上限。
    int maxRefine{10};
    int refinePerMille{50};
    // 宝石槽位数随星级解锁：{星级: 槽位数}。
    std::vector<std::pair<int, int>> gemSlotsByStar;
};

// 汇总一件装备的全部属性贡献（含星级乘算与精炼）。
AttributeSet equipmentStats(const EquipmentInstance& instance,
                             const EquipmentTemplate& templateDef,
                             const EquipmentRules& rules);

// 判定装备能否被指定角色穿戴：等级、职业、国家、部位。
bool canEquip(const EquipmentTemplate& templateDef,
              int characterLevel,
              ClassId characterClass,
              Nation characterNation);

// 生成一件装备实例：随机词条（按品质决定数量）。
EquipmentInstance rollEquipment(const EquipmentTemplate& templateDef,
                                ItemId instanceId,
                                const EquipmentRules& rules,
                                Rng& rng);

// 升星。失败不掉星：返回 false 但星级不变，材料已消耗。
bool upgradeStar(EquipmentInstance& instance,
                 const EquipmentRules& rules,
                 int& silverCost,
                int& materialCost,
                Rng& rng);

// 套装加成汇总：按已装备件数匹配档位，累加。
AttributeSet setBonusFor(const std::vector<EquipmentInstance>& equipped,
                         const std::vector<SetDefinition>& sets);

// 宝石槽位数量（按星级）。
int gemSlotCount(const EquipmentRules& rules, int star);

} // namespace game::domain
