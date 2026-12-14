#include "game/domain/attribute_set.hpp"
#include "game/domain/class_table.hpp"
#include "game/domain/combat.hpp"
#include "game/domain/enum_names.hpp"
#include "game/domain/equipment.hpp"
#include "game/domain/monster.hpp"
#include "game/domain/nation_war.hpp"
#include "game/domain/progression.hpp"
#include "game/domain/quest.hpp"
#include "game/domain/rng.hpp"
#include "game/domain/skill.hpp"

#include "test_framework.hpp"

using namespace game::domain;

// ============ 随机源 ============

TEST(rng_is_deterministic_for_same_seed) {
    DeterministicRng a(12345);
    DeterministicRng b(12345);
    for (int i = 0; i < 100; ++i) {
        ASSERT_EQ(a.next_u64(), b.next_u64());
    }
}

TEST(rng_range_inclusive_respects_bounds) {
    DeterministicRng rng(999);
    for (int i = 0; i < 500; ++i) {
        const int value = rng.range_inclusive(10, 20);
        ASSERT_TRUE(value >= 10 && value <= 20);
    }
}

TEST(rng_range_handles_degenerate_interval) {
    DeterministicRng rng(1);
    ASSERT_EQ(rng.range_inclusive(5, 5), 5);
    ASSERT_EQ(rng.range_inclusive(5, 3), 5);
}

TEST(rng_chance_boundaries_are_exact) {
    DeterministicRng rng(42);
    // 千分比 0 永不命中，1000 必然命中。
    for (int i = 0; i < 100; ++i) {
        ASSERT_TRUE(!rng.chance(0));
        ASSERT_TRUE(rng.chance(1000));
    }
}

// ============ 属性系统 ============

TEST(attribute_set_adds_element_wise) {
    AttributeSet a;
    a.set(StatType::MaxHp, 100);
    a.set(StatType::Crit, 50);
    AttributeSet b;
    b.set(StatType::MaxHp, 30);
    b.set(StatType::Hit, 20);

    a += b;
    ASSERT_EQ(a.get(StatType::MaxHp), 130);
    ASSERT_EQ(a.get(StatType::Crit), 50);
    ASSERT_EQ(a.get(StatType::Hit), 20);
}

TEST(attribute_set_scaled_clamps_negative_to_zero) {
    AttributeSet a;
    a.set(StatType::PhysDefense, 100);
    a.set(StatType::PhysAttack, 50);

    const AttributeSet scaled = a.scaled(500); // 50%
    ASSERT_EQ(scaled.get(StatType::PhysDefense), 50);
    ASSERT_EQ(scaled.get(StatType::PhysAttack), 25);

    const AttributeSet negative = a.scaled(-100);
    ASSERT_EQ(negative.get(StatType::PhysDefense), 0);
    ASSERT_EQ(negative.get(StatType::PhysAttack), 0);
}

TEST(attribute_set_power_is_weighted_sum) {
    AttributeSet a;
    a.set(StatType::MaxHp, 100);
    a.set(StatType::PhysAttack, 10);

    const int weights[kStatCount] = {1, 0, 2, 0, 0, 0, 0, 0, 0, 0};
    ASSERT_EQ(AttributeSet::computePower(a, weights), 120);
}

// ============ 职业表 ============

TEST(class_table_scales_attributes_by_level) {
    ClassTable table;
    ClassConfig config;
    config.id = ClassId::Warrior;
    config.name = "战士";
    config.baseStats.set(StatType::MaxHp, 100);
    config.growthPerLevel.set(StatType::MaxHp, 10);
    table.add(config);

    const AttributeSet level1 = table.attributesAt(ClassId::Warrior, 1);
    ASSERT_EQ(level1.get(StatType::MaxHp), 100);

    const AttributeSet level5 = table.attributesAt(ClassId::Warrior, 5);
    ASSERT_EQ(level5.get(StatType::MaxHp), 140); // 100 + 10*4

    // 非法等级按 1 级处理，不越界。
    const AttributeSet level0 = table.attributesAt(ClassId::Warrior, 0);
    ASSERT_EQ(level0.get(StatType::MaxHp), 100);
}

TEST(class_table_returns_empty_for_unknown_class) {
    ClassTable table;
    const AttributeSet attributes = table.attributesAt(ClassId::Mage, 10);
    ASSERT_EQ(attributes.get(StatType::MaxHp), 0);
}

TEST(class_table_add_overwrites_same_id) {
    ClassTable table;
    ClassConfig config;
    config.id = ClassId::Mage;
    config.name = "法师";
    table.add(config);

    ClassConfig updated;
    updated.id = ClassId::Mage;
    updated.name = "法师改";
    table.add(updated);

    ASSERT_EQ(table.size(), std::size_t(1));
    ASSERT_EQ(table.find(ClassId::Mage)->name, std::string("法师改"));
}

// ============ 战斗 ============

namespace {

Combatant makeCombatant(EntityId id, int level, int physAttack, int physDefense, int hit, int dodge, int crit) {
    Combatant combatant;
    combatant.id = id;
    combatant.level = level;
    combatant.attributes.set(StatType::PhysAttack, physAttack);
    combatant.attributes.set(StatType::PhysDefense, physDefense);
    combatant.attributes.set(StatType::Hit, hit);
    combatant.attributes.set(StatType::Dodge, dodge);
    combatant.attributes.set(StatType::Crit, crit);
    combatant.attributes.set(StatType::MaxHp, 1000);
    return combatant;
}

CombatRules defaultRules() {
    CombatRules rules;
    rules.minVariance = 900;
    rules.maxVariance = 1100;
    rules.critMultiplier = 1500;
    rules.minDamage = 1;
    rules.baseHit = 1000; // 测试中禁用闪避干扰
    rules.maxDefenseReduction = 800;
    rules.levelPenalty = 50;
    return rules;
}

} // namespace

TEST(combat_damage_follows_attack_minus_defense_formula) {
    const CombatRules rules = defaultRules();
    const Combatant attacker = makeCombatant(1, 1, 100, 0, 0, 0, 0);
    const Combatant defender = makeCombatant(2, 1, 0, 40, 0, 0, 0);

    DeterministicRng rng(1);
    const DamageResult result = resolveDamage(attacker, defender, 1000, 1000, rules, rng);

    // 需求公式：(攻击 - 防御) = 100 - 40 = 60；系数 1000 即 100%。
    // 防御削减上限 80% 基于攻击力（=80），40 点防御未触顶。
    ASSERT_EQ(result.rawBeforeVariance, 60);
    // 浮动区间 [900,1100]，结果落在该区间内。
    ASSERT_TRUE(result.amount >= 60 * 900 / 1000);
    ASSERT_TRUE(result.amount <= 60 * 1100 / 1000);
    ASSERT_TRUE(!result.dodged);
}

TEST(combat_dodge_uses_hit_versus_dodge) {
    CombatRules rules = defaultRules();
    rules.baseHit = 900;

    // 目标闪避 100 点 → 命中率 800‰。
    const Combatant attacker = makeCombatant(1, 1, 100, 0, 0, 0, 0);
    const Combatant defender = makeCombatant(2, 1, 0, 0, 0, 100, 0);

    int dodged = 0;
    const int rounds = 1000;
    DeterministicRng rng(7);
    for (int i = 0; i < rounds; ++i) {
        if (resolveDamage(attacker, defender, 1000, 1000, rules, rng).dodged) {
            ++dodged;
        }
    }
    // 期望 200 次闪避（20%），容忍统计波动。
    ASSERT_TRUE(dodged > 120 && dodged < 280);
}

TEST(combat_crit_is_independent_multiplier) {
    CombatRules rules = defaultRules();
    const Combatant attacker = makeCombatant(1, 1, 100, 0, 0, 0, 500); // 50% 暴击
    const Combatant defender = makeCombatant(2, 1, 0, 0, 0, 0, 0);

    int crits = 0;
    const int rounds = 1000;
    DeterministicRng rng(11);
    for (int i = 0; i < rounds; ++i) {
        if (resolveDamage(attacker, defender, 1000, 1000, rules, rng).crit) {
            ++crits;
        }
    }
    ASSERT_TRUE(crits > 400 && crits < 600);
}

TEST(combat_defense_cannot_reduce_damage_below_minimum) {
    CombatRules rules = defaultRules();
    // 超高防御：削减上限 80%，至少留下 20% 伤害。
    const Combatant attacker = makeCombatant(1, 1, 100, 0, 0, 0, 0);
    const Combatant defender = makeCombatant(2, 1, 0, 10000, 0, 0, 0);

    DeterministicRng rng(3);
    const DamageResult result = resolveDamage(attacker, defender, 1000, 1000, rules, rng);
    ASSERT_EQ(result.rawBeforeVariance, 20);
    ASSERT_TRUE(result.amount >= 1);
}

TEST(combat_reports_kill_when_damage_exceeds_current_hp) {
    const CombatRules rules = defaultRules();
    const Combatant attacker = makeCombatant(1, 1, 500, 0, 0, 0, 0);
    const Combatant defender = makeCombatant(2, 1, 0, 0, 0, 0, 0);

    DeterministicRng rng(5);
    const DamageResult result = resolveDamage(attacker, defender, 1000, 10, rules, rng);
    ASSERT_TRUE(result.killed);
}

TEST(combat_level_difference_applies_penalty) {
    CombatRules rules = defaultRules();
    rules.levelPenalty = 50; // 每级 5%
    const Combatant attacker = makeCombatant(1, 10, 100, 0, 0, 0, 0);
    const Combatant defender = makeCombatant(2, 5, 0, 0, 0, 0, 0);

    DeterministicRng rng(13);
    const DamageResult result = resolveDamage(attacker, defender, 1000, 1000, rules, rng);
    // 5 级差 → 125% 系数：100 * 1250 / 1000 = 125
    ASSERT_EQ(result.rawBeforeVariance, 125);
}

TEST(combat_area_damage_returns_result_per_target) {
    const CombatRules rules = defaultRules();
    const Combatant attacker = makeCombatant(1, 1, 100, 0, 0, 0, 0);
    std::vector<Combatant> targets{
        makeCombatant(2, 1, 0, 0, 0, 0, 0),
        makeCombatant(3, 1, 0, 0, 0, 0, 0),
        makeCombatant(4, 1, 0, 0, 0, 0, 0),
    };
    const std::vector<int> hps{100, 200, 300};

    DeterministicRng rng(17);
    const auto results = resolveAreaDamage(attacker, targets, hps, 1000, rules, rng);
    ASSERT_EQ(results.size(), std::size_t(3));
    for (const auto& result : results) {
        ASSERT_TRUE(result.amount > 0);
    }
}

TEST(combat_heal_never_exceeds_target_max_hp) {
    Combatant healer;
    healer.attributes.set(StatType::MagicAttack, 1000);
    Combatant target;
    target.attributes.set(StatType::MaxHp, 500);

    ASSERT_EQ(resolveHeal(healer, target, 1000), 500);
}

// ============ 成长系统 ============

TEST(progression_levels_up_when_exp_exceeds_threshold) {
    ProgressionRules rules;
    rules.curve.expToNext = {100, 200, 300};
    rules.curve.maxLevel = 4;
    rules.attributePointsPerLevel = 5;
    rules.skillPointsPerLevel = 1;

    int level = 1;
    int exp = 0;
    int attrPoints = 0;
    int skillPoints = 0;
    const LevelUpResult result = addExperience(1, 0, 350, rules, level, exp, attrPoints, skillPoints);

    ASSERT_EQ(result.fromLevel, 1);
    ASSERT_EQ(result.toLevel, 3);
    ASSERT_EQ(result.levelsGained, 2);
    ASSERT_EQ(exp, 50);       // 350 - 100 - 200 = 50
    ASSERT_EQ(attrPoints, 10); // 2 级 × 5 点
    ASSERT_EQ(skillPoints, 2);
}

TEST(progression_caps_at_max_level) {
    ProgressionRules rules;
    rules.curve.expToNext = {100, 200};
    rules.curve.maxLevel = 2;

    int level = 1;
    int exp = 0;
    int attrPoints = 0;
    int skillPoints = 0;
    addExperience(1, 0, 99999, rules, level, exp, attrPoints, skillPoints);

    ASSERT_EQ(level, 2);
    ASSERT_EQ(exp, 0); // 满级后经验清零，不累积
}

TEST(progression_ignores_negative_exp_gain) {
    ProgressionRules rules;
    rules.curve.expToNext = {100};
    rules.curve.maxLevel = 2;

    int level = 1;
    int exp = 0;
    int attrPoints = 0;
    int skillPoints = 0;
    addExperience(1, 0, -50, rules, level, exp, attrPoints, skillPoints);
    ASSERT_EQ(level, 1);
    ASSERT_EQ(exp, 0);
}

TEST(progression_allocates_attribute_points) {
    AttributeSet attributes;
    const int used = allocateAttributePoints(attributes, StatType::PhysAttack, 7, 10);
    ASSERT_EQ(used, 7);
    ASSERT_EQ(attributes.get(StatType::PhysAttack), 7);
}

TEST(progression_allocation_is_bounded_by_remaining_points) {
    AttributeSet attributes;
    const int used = allocateAttributePoints(attributes, StatType::MaxHp, 10, 3);
    ASSERT_EQ(used, 3);
    ASSERT_EQ(attributes.get(StatType::MaxHp), 3);
}

TEST(progression_auto_allocate_distributes_all_points) {
    AttributeSet attributes;
    const std::vector<std::pair<StatType, int>> weights{
        {StatType::MaxHp, 3}, {StatType::PhysAttack, 3}, {StatType::Hit, 1}};
    const std::string detail = autoAllocate(attributes, 7, weights);

    const int total = attributes.get(StatType::MaxHp) + attributes.get(StatType::PhysAttack) +
                      attributes.get(StatType::Hit);
    ASSERT_EQ(total, 7); // 点数不浪费
    ASSERT_TRUE(!detail.empty());
}

TEST(progression_auto_allocate_handles_zero_points) {
    AttributeSet attributes;
    const std::vector<std::pair<StatType, int>> weights{{StatType::MaxHp, 1}};
    ASSERT_TRUE(autoAllocate(attributes, 0, weights).empty());
    ASSERT_EQ(attributes.get(StatType::MaxHp), 0);
}

// ============ 技能树 ============

namespace {

SkillTable buildSkillTable() {
    SkillTable table;
    SkillConfig base;
    base.id = 1;
    base.name = "基础攻击";
    base.ownerClass = ClassId::Warrior;
    base.maxRank = 3;
    base.rankCosts = {1, 2, 3};
    table.add(base);

    SkillConfig advanced;
    advanced.id = 2;
    advanced.name = "进阶技能";
    advanced.ownerClass = ClassId::Warrior;
    advanced.maxRank = 2;
    advanced.rankCosts = {4, 5};
    advanced.prerequisites = {1};
    table.add(advanced);

    SkillConfig passive;
    passive.id = 3;
    passive.name = "被动";
    passive.ownerClass = ClassId::Warrior;
    passive.kind = SkillKind::Passive;
    passive.maxRank = 2;
    passive.rankCosts = {1, 2};
    passive.passiveBonus.set(StatType::PhysDefense, 5);
    table.add(passive);
    return table;
}

} // namespace

TEST(skill_table_validates_prerequisites_exist) {
    SkillTable table;
    SkillConfig config;
    config.id = 10;
    config.name = "孤立技能";
    config.ownerClass = ClassId::Mage;
    config.maxRank = 1;
    config.rankCosts = {1};
    config.prerequisites = {999};
    table.add(config);

    std::string error;
    ASSERT_TRUE(!table.validate(&error));
    ASSERT_TRUE(!error.empty());
}

TEST(skill_table_rejects_rankcost_count_mismatch) {
    SkillTable table;
    SkillConfig config;
    config.id = 11;
    config.name = "配置错位";
    config.ownerClass = ClassId::Mage;
    config.maxRank = 5;
    config.rankCosts = {1, 2};
    table.add(config);

    std::string error;
    ASSERT_TRUE(!table.validate(&error));
}

TEST(skill_tree_requires_prerequisite_before_learning) {
    const SkillTable table = buildSkillTable();
    SkillTree tree;
    std::string reason;

    ASSERT_TRUE(!tree.canLearn(table, nullptr, 2, 100, &reason));
    ASSERT_EQ(reason, std::string("缺少前置技能 1"));

    ASSERT_TRUE(tree.canLearn(table, nullptr, 1, 100, &reason));
}

TEST(skill_tree_rejects_learning_without_skill_points) {
    const SkillTable table = buildSkillTable();
    SkillTree tree;
    std::string reason;
    ASSERT_TRUE(!tree.canLearn(table, nullptr, 1, 0, &reason));
    ASSERT_EQ(reason, std::string("技能点不足"));
}

TEST(skill_tree_rejects_learning_beyond_max_rank) {
    const SkillTable table = buildSkillTable();
    SkillTree tree;
    tree.learn(table, 1);
    tree.learn(table, 1);
    tree.learn(table, 1); // 已达 maxRank=3

    LearnedSkill existing{1, 3};
    std::string reason;
    ASSERT_TRUE(!tree.canLearn(table, &existing, 1, 100, &reason));
    ASSERT_EQ(reason, std::string("技能已满级"));
}

TEST(skill_tree_learning_increments_rank_and_reports_cost) {
    const SkillTable table = buildSkillTable();
    SkillTree tree;
    ASSERT_EQ(tree.learn(table, 1), 1);
    ASSERT_EQ(tree.rankOf(1), 1);
    ASSERT_EQ(tree.learn(table, 1), 2);
    ASSERT_EQ(tree.rankOf(1), 2);
}

TEST(skill_tree_prerequisite_satisfied_after_learning) {
    const SkillTable table = buildSkillTable();
    SkillTree tree;
    tree.learn(table, 1);
    std::string reason;
    ASSERT_TRUE(tree.canLearn(table, nullptr, 2, 100, &reason));
}

TEST(skill_tree_passive_bonus_accumulates_by_rank) {
    const SkillTable table = buildSkillTable();
    SkillTree tree;
    tree.learn(table, 3);
    tree.learn(table, 3);

    const AttributeSet bonus = tree.passiveBonus(table);
    ASSERT_EQ(bonus.get(StatType::PhysDefense), 10); // 2 级 × 5
}

// ============ 装备系统 ============

namespace {

EquipmentRules buildEquipmentRules() {
    EquipmentRules rules;
    rules.maxStar = 15;
    rules.maxRefine = 10;
    rules.refinePerMille = 50;
    rules.starUpgrades.push_back({1, 1000, 1, 1000}); // 1→2 必定成功
    rules.starUpgrades.push_back({2, 2000, 2, 500});  // 2→3 半数成功
    rules.starMultipliers.push_back({1, 1000});
    rules.starMultipliers.push_back({2, 1100});
    rules.starMultipliers.push_back({3, 1300});
    rules.gemSlotsByStar.emplace_back(1, 0);
    rules.gemSlotsByStar.emplace_back(4, 2);
    return rules;
}

EquipmentTemplate buildSwordTemplate() {
    EquipmentTemplate weaponTemplate;
    weaponTemplate.id = 1001;
    weaponTemplate.name = "青铜剑";
    weaponTemplate.slot = EquipmentSlot::Weapon;
    weaponTemplate.quality = Quality::White;
    weaponTemplate.requiredLevel = 10;
    weaponTemplate.baseStats.set(StatType::PhysAttack, 20);
    weaponTemplate.baseStats.set(StatType::Hit, 30);
    weaponTemplate.affixCount = 1;
    AffixPool pool;
    pool.stat = StatType::Crit;
    pool.minValue = 10;
    pool.maxValue = 50;
    pool.weight = 100;
    weaponTemplate.affixPool.push_back(pool);
    return weaponTemplate;
}

} // namespace

TEST(equipment_upgrade_star_succeeds_and_multiplies_stats) {
    const EquipmentRules rules = buildEquipmentRules();
    const EquipmentTemplate templateDef = buildSwordTemplate();
    DeterministicRng rng(1);

    EquipmentInstance instance = rollEquipment(templateDef, 1, rules, rng);
    ASSERT_EQ(instance.star, 1);

    int silver = 0;
    int material = 0;
    ASSERT_TRUE(upgradeStar(instance, rules, silver, material, rng));
    ASSERT_EQ(instance.star, 2);
    ASSERT_EQ(silver, 1000);
    ASSERT_EQ(material, 1);

    const AttributeSet stats = equipmentStats(instance, templateDef, rules);
    // 2 星：20 * 1100 / 1000 = 22
    ASSERT_EQ(stats.get(StatType::PhysAttack), 22);
}

TEST(equipment_upgrade_star_failure_keeps_star_level) {
    // 需求 3.4：升星失败不掉星。
    const EquipmentRules rules = buildEquipmentRules();
    const EquipmentTemplate templateDef = buildSwordTemplate();

    // 构造一个必定失败的场景：成功率 0 的规则。
    EquipmentRules failingRules = rules;
    failingRules.starUpgrades.clear();
    failingRules.starUpgrades.push_back({1, 500, 1, 0});

    EquipmentInstance instance;
    instance.templateId = templateDef.id;
    instance.star = 1;
    instance.slot = templateDef.slot;

    int silver = 0;
    int material = 0;
    DeterministicRng failingRng(77);
    ASSERT_TRUE(!upgradeStar(instance, failingRules, silver, material, failingRng));
    ASSERT_EQ(instance.star, 1); // 星级不变
    ASSERT_EQ(material, 1);      // 材料已消耗
}

TEST(equipment_upgrade_star_rejects_beyond_max_star) {
    const EquipmentRules rules = buildEquipmentRules();
    EquipmentInstance instance;
    instance.star = rules.maxStar;

    int silver = 0;
    int material = 0;
    DeterministicRng maxRng(79);
    ASSERT_TRUE(!upgradeStar(instance, rules, silver, material, maxRng));
    ASSERT_EQ(instance.star, rules.maxStar);
}

TEST(equipment_can_equip_checks_level_and_class) {
    const EquipmentTemplate templateDef = buildSwordTemplate();
    ASSERT_TRUE(!canEquip(templateDef, 5, ClassId::Warrior, Nation::Neutral));
    ASSERT_TRUE(canEquip(templateDef, 10, ClassId::Warrior, Nation::Neutral));

    EquipmentTemplate mageTemplate = templateDef;
    mageTemplate.requiredClasses.push_back(ClassId::Mage);
    ASSERT_TRUE(!canEquip(mageTemplate, 20, ClassId::Warrior, Nation::Neutral));
    ASSERT_TRUE(canEquip(mageTemplate, 20, ClassId::Mage, Nation::Neutral));
}

TEST(equipment_can_equip_checks_nation_restriction) {
    EquipmentTemplate templateDef = buildSwordTemplate();
    templateDef.requiredNations.push_back(Nation::Wei);
    ASSERT_TRUE(!canEquip(templateDef, 20, ClassId::Warrior, Nation::Shu));
    ASSERT_TRUE(canEquip(templateDef, 20, ClassId::Warrior, Nation::Wei));
}

TEST(equipment_roll_produces_requested_affix_count) {
    const EquipmentRules rules = buildEquipmentRules();
    EquipmentTemplate templateDef = buildSwordTemplate();
    templateDef.affixCount = 3;
    for (int i = 0; i < 3; ++i) {
        AffixPool pool;
        pool.stat = StatType::Crit;
        pool.minValue = 10;
        pool.maxValue = 50;
        pool.weight = 100;
        templateDef.affixPool.push_back(pool);
    }

    DeterministicRng rng(31);
    const EquipmentInstance instance = rollEquipment(templateDef, 1, rules, rng);
    ASSERT_EQ(instance.affixes.size(), std::size_t(3));
    for (const auto& affix : instance.affixes) {
        ASSERT_TRUE(affix.value >= 10 && affix.value <= 50);
    }
}

TEST(equipment_roll_respects_affix_pool_size_limit) {
    const EquipmentRules rules = buildEquipmentRules();
    EquipmentTemplate templateDef = buildSwordTemplate();
    templateDef.affixCount = 5; // 池中只有 1 条

    DeterministicRng rng(37);
    const EquipmentInstance instance = rollEquipment(templateDef, 1, rules, rng);
    ASSERT_EQ(instance.affixes.size(), std::size_t(1));
}

TEST(equipment_set_bonus_accumulates_across_thresholds) {
    SetDefinition set;
    set.id = 1;
    set.name = "青铜套装";
    AttributeSet twoPiece;
    twoPiece.set(StatType::PhysDefense, 5);
    AttributeSet fourPiece;
    fourPiece.set(StatType::PhysAttack, 10);
    set.bonuses.emplace_back(2, twoPiece);
    set.bonuses.emplace_back(4, fourPiece);

    std::vector<EquipmentInstance> equipped;
    for (int i = 0; i < 3; ++i) {
        EquipmentInstance instance;
        instance.setId = 1;
        equipped.push_back(instance);
    }

    const AttributeSet bonus = setBonusFor(equipped, {set});
    // 3 件只满足 2 件档。
    ASSERT_EQ(bonus.get(StatType::PhysDefense), 5);
    ASSERT_EQ(bonus.get(StatType::PhysAttack), 0);

    equipped.push_back(equipped.front());
    const AttributeSet bonus4 = setBonusFor(equipped, {set});
    ASSERT_EQ(bonus4.get(StatType::PhysDefense), 5);
    ASSERT_EQ(bonus4.get(StatType::PhysAttack), 10);
}

TEST(equipment_gem_slots_unlock_with_star_level) {
    const EquipmentRules rules = buildEquipmentRules();
    ASSERT_EQ(gemSlotCount(rules, 1), 0);
    ASSERT_EQ(gemSlotCount(rules, 3), 0);
    ASSERT_EQ(gemSlotCount(rules, 4), 2);
    ASSERT_EQ(gemSlotCount(rules, 15), 2);
}

TEST(equipment_refine_adds_percentage_of_base_stats) {
    const EquipmentRules rules = buildEquipmentRules();
    const EquipmentTemplate templateDef = buildSwordTemplate();
    EquipmentInstance instance;
    instance.star = 1;
    instance.refine = 2;

    const AttributeSet stats = equipmentStats(instance, templateDef, rules);
    // 基础 20 + 精炼 2 级 × 50‰ × 20 = 2
    ASSERT_EQ(stats.get(StatType::PhysAttack), 22);
}

// ============ 怪物 AI 与掉落表 ============

namespace {

MonsterTemplate buildWolfTemplate() {
    MonsterTemplate templ;
    templ.id = 1001;
    templ.name = "灰狼";
    templ.level = 1;
    templ.max_hp = 30;
    templ.attack = 8;
    templ.defense = 2;
    templ.experience_reward = 25;
    templ.silver_reward = 3;
    templ.aggro_radius = 4;
    templ.attack_range = 1;
    templ.attack_cooldown_ms = 1500;
    templ.move_tiles_per_tick = 1;
    templ.patrol_radius = 2;
    templ.drops.push_back(DropEntry{2001, 1, 1, 80, 1000});
    templ.drops.push_back(DropEntry{2002, 1, 1, 20, 500});
    return templ;
}

MonsterInstance buildWolfInstance() {
    MonsterInstance m;
    m.entity_id = 501;
    m.template_id = 1001;
    m.hp = 30;
    m.max_hp = 30;
    m.x = 10;
    m.y = 10;
    m.home_x = 10;
    m.home_y = 10;
    m.patrol_x = 10;
    m.patrol_y = 10;
    m.state = MonsterAiState::Idle;
    return m;
}

// 竖墙 x=12, y=8..12：把 (10,10) 与 (14,10) 之间的直线截断，但上下可绕。
std::shared_ptr<NavGrid> wall_grid() {
    auto grid = std::make_shared<NavGrid>(24, 24);
    for (int y = 8; y <= 12; ++y) grid->setBlocked(12, y, true);
    return grid;
}

} // namespace

// 巡逻点重选必须受冷却约束，不能每次 AI 推进都重选。
//
// 回归背景：原实现用「tick % 3 == 0」判定重选，而 AI 状态机每 6 tick 推进一次，
// 6 的倍数必然也是 3 的倍数——条件恒成立，怪物永远走不到巡逻点而原地抖动，
// 并且让调用方的「实体有变化」标志恒为真，迫使服务端满速推送实体快照。
TEST(monster_ai_patrol_target_respects_repick_cooldown) {
    auto templ = buildWolfTemplate();
    auto monster = buildWolfInstance();
    DeterministicRng rng(7);
    const std::vector<PlayerObservation> none;

    // 第一次推进：重选巡逻点，并进入冷却。
    const auto first = advance_monster_ai(monster, templ, none, 1, rng);
    ASSERT_TRUE(monster.state == MonsterAiState::Patrol);
    ASSERT_TRUE(monster.patrol_pick_tick > 1);
    ASSERT_TRUE(first.moved);

    // 冷却期内继续推进：不能再次重选巡逻点。
    const auto patrol_x = monster.patrol_x;
    const auto patrol_y = monster.patrol_y;
    advance_monster_ai(monster, templ, none, 2, rng);
    advance_monster_ai(monster, templ, none, 3, rng);
    ASSERT_EQ(monster.patrol_x, patrol_x);
    ASSERT_EQ(monster.patrol_y, patrol_y);
    ASSERT_TRUE(monster.patrol_pick_tick > 3);

    // 冷却到期后允许重选。
    const auto expiry = monster.patrol_pick_tick;
    advance_monster_ai(monster, templ, none, expiry, rng);
    ASSERT_TRUE(monster.patrol_pick_tick > expiry);
}

TEST(monster_ai_idle_when_no_player_nearby) {
    auto templ = buildWolfTemplate();
    auto monster = buildWolfInstance();
    DeterministicRng rng(7);
    const std::vector<PlayerObservation> none;
    const auto action = advance_monster_ai(monster, templ, none, 1, rng);
    ASSERT_TRUE(monster.state == MonsterAiState::Idle ||
                monster.state == MonsterAiState::Patrol);
    ASSERT_EQ(action.attacked_player, 0U);
}

TEST(monster_ai_chases_player_into_range) {
    auto templ = buildWolfTemplate();
    auto monster = buildWolfInstance();
    DeterministicRng rng(7);
    std::vector<PlayerObservation> players = {{42, 13, 10, 1}};
    const auto action = advance_monster_ai(monster, templ, players, 1, rng);
    ASSERT_TRUE(monster.state == MonsterAiState::Chase ||
                monster.state == MonsterAiState::Attack);
    ASSERT_TRUE(action.moved);
    ASSERT_EQ(monster.x, 11);
    ASSERT_EQ(monster.y, 10);
}

TEST(monster_ai_attacks_on_cooldown) {
    auto templ = buildWolfTemplate();
    auto monster = buildWolfInstance();
    monster.x = 11;
    monster.y = 10;
    monster.state = MonsterAiState::Chase;
    DeterministicRng rng(7);
    std::vector<PlayerObservation> players = {{42, 12, 10, 1}};
    const auto first = advance_monster_ai(monster, templ, players, 10, rng);
    ASSERT_EQ(first.attacked_player, 42U);
    ASSERT_TRUE(first.attack_damage >= 6 && first.attack_damage <= 9);
    ASSERT_TRUE(monster.attack_ready_tick > 10);
    // 冷却内不再攻击。
    const auto second = advance_monster_ai(monster, templ, players, 11, rng);
    ASSERT_EQ(second.attacked_player, 0U);
}

TEST(monster_ai_dead_stays_dead) {
    auto templ = buildWolfTemplate();
    auto monster = buildWolfInstance();
    monster.hp = 0;
    DeterministicRng rng(7);
    std::vector<PlayerObservation> players = {{42, 10, 10, 1}};
    const auto action = advance_monster_ai(monster, templ, players, 1, rng);
    ASSERT_TRUE(monster.state == MonsterAiState::Dead);
    ASSERT_EQ(action.attacked_player, 0U);
    ASSERT_TRUE(!action.moved);
}

// 权威 A* 追击：墙后目标不可直线到达，怪物必须沿路径绕行，绝不进入阻挡格。
TEST(monster_ai_astar_chase_routes_around_wall) {
    auto templ = buildWolfTemplate();
    templ.aggro_radius = 12;  // 绕行途中曼哈顿距离会变大，避免脱战干扰断言
    auto monster = buildWolfInstance();
    auto grid = wall_grid();
    Pathfinder pathfinder(grid);
    MonsterPathMemory memory;
    DeterministicRng rng(7);
    const std::vector<PlayerObservation> players = {{42, 14, 10, 1}};

    bool replanned = false;
    bool detoured = false;
    for (std::uint64_t tick = 1; tick <= 40; ++tick) {
        const auto action = advance_monster_ai(monster, templ, players, tick, rng,
                                               &pathfinder, &memory);
        // 核心不变量：A* 追击的每一步都落在可通行格（禁止斜穿墙角、禁止穿墙）。
        ASSERT_TRUE(!grid->isBlocked(monster.x, monster.y));
        if (action.path_replanned) replanned = true;
        if (monster.y != 10) detoured = true;
        if (monster.state == MonsterAiState::Attack) break;
    }
    ASSERT_TRUE(replanned);
    ASSERT_TRUE(detoured);  // 确实绕了路，而不是直线穿过去
    ASSERT_TRUE(monster.state == MonsterAiState::Attack);
    ASSERT_TRUE(monster_manhattan(monster.x, monster.y, 14, 10) <= 1);
}

// 对照：不提供寻路器时退化为旧格点贪心，会直接穿过竖墙——反衬 A* 修复的必要性。
TEST(monster_ai_legacy_chase_crosses_wall_without_astar) {
    auto templ = buildWolfTemplate();
    templ.aggro_radius = 12;
    auto monster = buildWolfInstance();
    auto grid = wall_grid();
    DeterministicRng rng(7);
    const std::vector<PlayerObservation> players = {{42, 14, 10, 1}};

    bool entered_wall = false;
    for (std::uint64_t tick = 1; tick <= 8; ++tick) {
        advance_monster_ai(monster, templ, players, tick, rng);
        if (grid->isBlocked(monster.x, monster.y)) entered_wall = true;
    }
    ASSERT_TRUE(entered_wall);
}

// 地图阻挡变化后旧路径立即失效：下一次推进必须重新规划。
TEST(monster_ai_astar_replans_on_grid_version_change) {
    auto templ = buildWolfTemplate();
    templ.aggro_radius = 12;
    auto monster = buildWolfInstance();
    auto grid = wall_grid();
    Pathfinder pathfinder(grid);
    MonsterPathMemory memory;
    DeterministicRng rng(7);
    const std::vector<PlayerObservation> players = {{42, 14, 10, 1}};

    const auto first = advance_monster_ai(monster, templ, players, 1, rng,
                                          &pathfinder, &memory);
    ASSERT_TRUE(first.path_replanned);
    ASSERT_TRUE(memory.planned);

    grid->setBlocked(13, 10, true);
    grid->bumpVersion();
    const auto second = advance_monster_ai(monster, templ, players, 2, rng,
                                           &pathfinder, &memory);
    ASSERT_TRUE(second.path_replanned);
    ASSERT_EQ(memory.grid_version, grid->version());
}

// 切换锁定目标时旧路径作废（旧路径通往上一名玩家，继续走会绕远）。
TEST(monster_ai_astar_clears_path_on_target_switch) {
    auto templ = buildWolfTemplate();
    templ.aggro_radius = 12;
    auto monster = buildWolfInstance();
    auto grid = wall_grid();
    Pathfinder pathfinder(grid);
    MonsterPathMemory memory;
    DeterministicRng rng(7);

    const std::vector<PlayerObservation> far = {{42, 14, 10, 1}};
    advance_monster_ai(monster, templ, far, 1, rng, &pathfinder, &memory);
    ASSERT_TRUE(memory.planned);

    // 新目标就在邻格，锁定切换后应清空旧路径并进入攻击状态。
    const std::vector<PlayerObservation> near = {{43, 11, 10, 1}};
    const auto action = advance_monster_ai(monster, templ, near, 2, rng,
                                           &pathfinder, &memory);
    ASSERT_EQ(action.attacked_player, 43U);
    ASSERT_TRUE(!memory.planned);
}

// 目标脱离视野（脱战）时清空路径记忆，避免下个目标复用过期路径。
TEST(monster_ai_astar_clears_path_when_target_lost) {
    auto templ = buildWolfTemplate();
    templ.aggro_radius = 12;
    auto monster = buildWolfInstance();
    auto grid = wall_grid();
    Pathfinder pathfinder(grid);
    MonsterPathMemory memory;
    DeterministicRng rng(7);

    const std::vector<PlayerObservation> visible = {{42, 14, 10, 1}};
    advance_monster_ai(monster, templ, visible, 1, rng, &pathfinder, &memory);
    ASSERT_TRUE(memory.planned);

    const std::vector<PlayerObservation> none;
    advance_monster_ai(monster, templ, none, 2, rng, &pathfinder, &memory);
    ASSERT_TRUE(!memory.planned);
    ASSERT_TRUE(monster.state == MonsterAiState::Idle ||
                monster.state == MonsterAiState::Patrol);
}

// 用与 config/game/map.json 相同的两段墙布局（x=34..36，y=8..23 与 36..65）
// 验证权威坐标全程不穿墙：这是「追击绕墙」区别于渲染插值的核心不变量。
TEST(monster_ai_astar_respects_real_map_walls) {
    auto grid = std::make_shared<NavGrid>(256, 256);
    for (int x = 34; x <= 36; ++x) {
        for (int y = 8; y <= 23; ++y) grid->setBlocked(x, y, true);
        for (int y = 36; y <= 65; ++y) grid->setBlocked(x, y, true);
    }
    Pathfinder pathfinder(grid);
    auto templ = buildWolfTemplate();
    templ.aggro_radius = 40;  // 全程锁定，聚焦路径正确性而非脱战节奏
    auto monster = buildWolfInstance();
    monster.x = 17;
    monster.y = 17;
    monster.home_x = 17;
    monster.home_y = 17;
    MonsterPathMemory memory;
    DeterministicRng rng(7);
    const std::vector<PlayerObservation> players = {{42, 40, 16, 1}};

    for (std::uint64_t tick = 1; tick <= 80; ++tick) {
        advance_monster_ai(monster, templ, players, tick, rng, &pathfinder, &memory);
        ASSERT_TRUE(!grid->isBlocked(monster.x, monster.y));
        if (monster.state == MonsterAiState::Attack) break;
    }
    ASSERT_TRUE(monster.state == MonsterAiState::Attack);
    ASSERT_TRUE(monster_manhattan(monster.x, monster.y, 40, 16) <= 1);
}

// 权威 A* 巡逻：墙后的巡逻点必须沿路径绕行，绝不直线穿墙。
// 与追击测试同构，但驱动的是 Idle/Patrol 分支（players 为空）。
TEST(monster_ai_astar_patrol_routes_around_wall) {
    auto templ = buildWolfTemplate();
    templ.patrol_radius = 10;  // 放大活动半径，避免绕行途中被判「脱战回家」
    auto monster = buildWolfInstance();  // home=(10,10), pos=(10,10)
    auto grid = wall_grid();             // 竖墙 x=12, y=8..12
    Pathfinder pathfinder(grid);
    MonsterPathMemory memory;
    DeterministicRng rng(7);
    const std::vector<PlayerObservation> none;

    // 固定巡逻点到墙后 (14,10)：怪物尚未到达，不会触发重选。
    monster.patrol_x = 14;
    monster.patrol_y = 10;
    monster.patrol_pick_tick = 1000;  // 双保险：禁止到达后重选干扰

    bool replanned = false;
    bool detoured = false;
    bool arrived = false;
    for (std::uint64_t tick = 1; tick <= 40; ++tick) {
        const auto action = advance_monster_ai(monster, templ, none, tick, rng,
                                               &pathfinder, &memory);
        // 核心不变量：巡逻每一步都落在可通行格（禁止穿墙/斜穿墙角）。
        ASSERT_TRUE(!grid->isBlocked(monster.x, monster.y));
        if (action.path_replanned) replanned = true;
        if (monster.y != 10) detoured = true;
        if (monster.x == 14 && monster.y == 10) {
            arrived = true;
            break;
        }
    }
    ASSERT_TRUE(replanned);
    ASSERT_TRUE(detoured);  // 确实绕了墙缺口，而不是直线穿过
    ASSERT_TRUE(arrived);   // 最终抵达墙后的巡逻点
}

// 巡逻选点不得落在阻挡格：选到墙里会让 A* 判 InvalidTarget，怪物原地抖动。
TEST(monster_ai_astar_patrol_skips_blocked_goal) {
    auto templ = buildWolfTemplate();
    templ.patrol_radius = 4;  // 候选范围覆盖竖墙 x=12,y=8..12
    auto grid = wall_grid();
    Pathfinder pathfinder(grid);

    // 多种子重复：无论随机流落在哪，选中的巡逻点必须可通行。
    for (std::uint64_t seed = 1; seed <= 24; ++seed) {
        auto monster = buildWolfInstance();
        MonsterPathMemory memory;
        DeterministicRng rng(seed);
        const std::vector<PlayerObservation> none;
        advance_monster_ai(monster, templ, none, 1, rng, &pathfinder, &memory);
        ASSERT_TRUE(grid->inBounds(monster.patrol_x, monster.patrol_y));
        ASSERT_TRUE(!grid->isBlocked(monster.patrol_x, monster.patrol_y));
    }
}

// 脱战回家也走 A*：从墙右侧远点回家，途中不穿墙并抵达出生点。
TEST(monster_ai_astar_return_home_routes_around_wall) {
    auto templ = buildWolfTemplate();
    templ.patrol_radius = 2;
    auto monster = buildWolfInstance();
    monster.x = 16;
    monster.y = 10;               // 墙右侧
    monster.home_x = 10;
    monster.home_y = 10;          // 墙左侧（出生点）
    monster.patrol_x = 10;
    monster.patrol_y = 10;
    auto grid = wall_grid();
    Pathfinder pathfinder(grid);
    MonsterPathMemory memory;
    DeterministicRng rng(7);
    const std::vector<PlayerObservation> none;

    bool detoured = false;
    bool home_reached = false;
    for (std::uint64_t tick = 1; tick <= 40; ++tick) {
        advance_monster_ai(monster, templ, none, tick, rng, &pathfinder, &memory);
        ASSERT_TRUE(!grid->isBlocked(monster.x, monster.y));
        if (monster.y != 10) detoured = true;
        if (monster.x == 10 && monster.y == 10) {
            home_reached = true;
            break;
        }
    }
    ASSERT_TRUE(detoured);
    ASSERT_TRUE(home_reached);
}

TEST(monster_drops_are_deterministic_for_same_seed) {
    auto templ = buildWolfTemplate();
    DeterministicRng a(2026);
    DeterministicRng b(2026);
    const auto drops_a = roll_monster_drops(templ, a);
    const auto drops_b = roll_monster_drops(templ, b);
    ASSERT_EQ(drops_a.size(), drops_b.size());
    for (std::size_t i = 0; i < drops_a.size(); ++i) {
        ASSERT_EQ(drops_a[i].item_template, drops_b[i].item_template);
        ASSERT_EQ(drops_a[i].quantity, drops_b[i].quantity);
    }
}

TEST(monster_drops_respect_configured_templates) {
    auto templ = buildWolfTemplate();
    DeterministicRng rng(99);
    for (int i = 0; i < 200; ++i) {
        for (const auto& drop : roll_monster_drops(templ, rng)) {
            ASSERT_TRUE(drop.item_template == 2001 || drop.item_template == 2002);
            ASSERT_TRUE(drop.quantity >= 1 && drop.quantity <= 1);
        }
    }
}

TEST(monster_drops_empty_table_returns_empty) {
    MonsterTemplate templ;
    DeterministicRng rng(1);
    ASSERT_EQ(roll_monster_drops(templ, rng).size(), 0U);
}
