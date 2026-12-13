#include "game/infrastructure/config_loader.hpp"

#include <fstream>
#include <sstream>

#include "framework/serial/json.hpp"

#include "game/domain/constants.hpp"

namespace game::infrastructure {

namespace {

using fw::ErrorCode;
using fw::Json;
using fw::make_error;
using fw::Result;

Result<Json> readJsonFile(const std::string& filePath) {
    std::ifstream in(filePath, std::ios::binary);
    if (!in) {
        return make_error(ErrorCode::NotFound, "无法打开配置文件: " + filePath);
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    auto parsed = Json::parse(buffer.str());
    if (!parsed.ok()) {
        return make_error(ErrorCode::ProtocolError, "配置文件 JSON 解析失败: " + filePath);
    }
    return parsed.value();
}

// 读取必需字段：缺失即失败，不使用默认值兜底（配置错误必须暴露）。
Result<int> requireInt(const Json& node, const char* key, const std::string& context) {
    if (!node.has(key)) {
        return make_error(ErrorCode::ProtocolError, context + " 缺少字段: " + key);
    }
    const int value = node.at(key).as_int();
    if (!node.at(key).is_number()) {
        return make_error(ErrorCode::ProtocolError, context + " 字段类型错误: " + key);
    }
    return value;
}

Result<std::string> requireString(const Json& node, const char* key, const std::string& context) {
    if (!node.has(key) || !node.at(key).is_string()) {
        return make_error(ErrorCode::ProtocolError, context + " 缺少字符串字段: " + key);
    }
    return node.at(key).as_string();
}

game::domain::AttributeSet parseAttributeSet(const Json& node) {
    game::domain::AttributeSet attributes;
    const auto& object = node.as_object();
    for (const auto& entry : object) {
        const auto stat = game::domain::statTypeFromName(entry.first);
        if (!stat.has_value()) {
            continue;
        }
        attributes.set(*stat, entry.second.as_int());
    }
    return attributes;
}

} // namespace

Result<game::domain::ClassTable> loadClassTable(const std::string& filePath) {
    auto root = readJsonFile(filePath);
    if (!root.ok()) {
        return make_error(root.error().code, root.error().message);
    }
    const Json& json = root.value();
    if (!json.has("classes") || !json.at("classes").is_array()) {
        return make_error(ErrorCode::ProtocolError, "classes 配置缺少 classes 数组");
    }

    game::domain::ClassTable table;
    for (const auto& entry : json.at("classes").as_array()) {
        const std::string context = "职业配置";
        auto idText = requireString(entry, "id", context);
        if (!idText.ok()) {
            return idText.error();
        }
        auto name = requireString(entry, "name", context);
        if (!name.ok()) {
            return name.error();
        }

        game::domain::ClassConfig config;
        const auto id = game::domain::classIdFromName(idText.value());
        if (!id.has_value()) {
            return make_error(ErrorCode::ProtocolError, "未知职业 id: " + idText.value());
        }
        config.id = *id;
        config.name = name.value();
        config.description = entry.has("description") ? entry.at("description").as_string() : "";

        if (entry.has("baseStats")) {
            config.baseStats = parseAttributeSet(entry.at("baseStats"));
        }
        if (entry.has("growthPerLevel")) {
            config.growthPerLevel = parseAttributeSet(entry.at("growthPerLevel"));
        }

        auto attrPoints = requireInt(entry, "attributePointsPerLevel", context);
        if (!attrPoints.ok()) {
            return attrPoints.error();
        }
        config.attributePointsPerLevel = attrPoints.value();

        auto skillPoints = requireInt(entry, "skillPointsPerLevel", context);
        if (!skillPoints.ok()) {
            return skillPoints.error();
        }
        config.skillPointsPerLevel = skillPoints.value();

        if (entry.has("weaponTags") && entry.at("weaponTags").is_array()) {
            for (const auto& tag : entry.at("weaponTags").as_array()) {
                config.weaponTags.push_back(tag.as_string());
            }
        }
        if (entry.has("initialSkills") && entry.at("initialSkills").is_array()) {
            for (const auto& skill : entry.at("initialSkills").as_array()) {
                config.initialSkills.push_back(static_cast<game::domain::TemplateId>(skill.as_int()));
            }
        }
        if (entry.has("autoAllocate") && entry.at("autoAllocate").is_object()) {
            for (const auto& weight : entry.at("autoAllocate").as_object()) {
                const auto stat = game::domain::statTypeFromName(weight.first);
                if (stat.has_value()) {
                    config.autoAllocateWeights.emplace_back(*stat, weight.second.as_int());
                }
            }
        }
        table.add(config);
    }

    // 5 职业必须齐全（方案：5 个职业一次性实现）。
    if (table.size() != game::domain::kClassCount) {
        return make_error(ErrorCode::ProtocolError,
                          "职业配置数量必须为 " + std::to_string(game::domain::kClassCount) +
                              "，实际 " + std::to_string(table.size()));
    }
    return table;
}

Result<game::domain::SkillTable> loadSkillTable(const std::string& filePath) {
    auto root = readJsonFile(filePath);
    if (!root.ok()) {
        return make_error(root.error().code, root.error().message);
    }
    const Json& json = root.value();
    if (!json.has("skills") || !json.at("skills").is_array()) {
        return make_error(ErrorCode::ProtocolError, "skills 配置缺少 skills 数组");
    }

    game::domain::SkillTable table;
    for (const auto& entry : json.at("skills").as_array()) {
        const std::string context = "技能配置";
        auto id = requireInt(entry, "id", context);
        if (!id.ok()) {
            return id.error();
        }
        auto name = requireString(entry, "name", context);
        if (!name.ok()) {
            return name.error();
        }
        auto classText = requireString(entry, "class", context);
        if (!classText.ok()) {
            return classText.error();
        }
        const auto classId = game::domain::classIdFromName(classText.value());
        if (!classId.has_value()) {
            return make_error(ErrorCode::ProtocolError, "未知技能职业: " + classText.value());
        }

        game::domain::SkillConfig config;
        config.id = static_cast<game::domain::TemplateId>(id.value());
        config.name = name.value();
        config.ownerClass = *classId;
        config.kind = entry.has("kind") && entry.at("kind").as_string() == "passive"
                          ? game::domain::SkillKind::Passive
                          : game::domain::SkillKind::Active;
        const auto targetName = entry.has("target") ? entry.at("target").as_string() : "enemy";
        const auto target = game::domain::targetShapeFromName(targetName);
        if (!target.has_value()) {
            return make_error(ErrorCode::ProtocolError, "未知技能目标类型: " + targetName);
        }
        config.target = *target;
        config.manaCost = entry.has("manaCost") ? entry.at("manaCost").as_int() : 0;
        config.cooldownMs = entry.has("cooldownMs") ? entry.at("cooldownMs").as_int() : 0;
        config.range = entry.has("range") ? entry.at("range").as_int() : 0;
        config.aoeRadius = entry.has("aoeRadius") ? entry.at("aoeRadius").as_int() : 0;
        config.coefficient = entry.has("coefficient") ? entry.at("coefficient").as_int() : game::domain::kPerMille;
        config.maxRank = entry.has("maxRank") ? entry.at("maxRank").as_int() : 1;
        if (entry.has("rankCosts") && entry.at("rankCosts").is_array()) {
            for (const auto& cost : entry.at("rankCosts").as_array()) {
                config.rankCosts.push_back(cost.as_int());
            }
        }
        if (entry.has("prerequisites") && entry.at("prerequisites").is_array()) {
            for (const auto& prereq : entry.at("prerequisites").as_array()) {
                config.prerequisites.push_back(static_cast<game::domain::TemplateId>(prereq.as_int()));
            }
        }
        if (entry.has("passiveBonus")) {
            config.passiveBonus = parseAttributeSet(entry.at("passiveBonus"));
        }
        table.add(config);
    }

    std::string error;
    if (!table.validate(&error)) {
        return make_error(ErrorCode::ProtocolError, "技能配置校验失败: " + error);
    }
    return table;
}

Result<game::domain::EquipmentRules> loadEquipmentRules(const std::string& filePath) {
    auto root = readJsonFile(filePath);
    if (!root.ok()) {
        return make_error(root.error().code, root.error().message);
    }
    const Json& json = root.value();
    game::domain::EquipmentRules rules;
    rules.maxStar = json.has("maxStar") ? json.at("maxStar").as_int() : game::domain::kMaxStar;
    rules.maxRefine = json.has("maxRefine") ? json.at("maxRefine").as_int() : game::domain::kMaxRefine;
    rules.refinePerMille = json.has("refinePerMille") ? json.at("refinePerMille").as_int() : game::domain::kRefinePerMille;

    if (json.has("starUpgrades") && json.at("starUpgrades").is_array()) {
        for (const auto& entry : json.at("starUpgrades").as_array()) {
            game::domain::StarUpgradeRule rule;
            rule.fromStar = entry.at("fromStar").as_int();
            rule.silverCost = entry.at("silverCost").as_int();
            rule.materialCost = entry.at("materialCost").as_int();
            rule.successPerMille = entry.at("successPerMille").as_int();
            rules.starUpgrades.push_back(rule);
        }
    }
    if (json.has("starMultipliers") && json.at("starMultipliers").is_array()) {
        for (const auto& entry : json.at("starMultipliers").as_array()) {
            game::domain::StarMultiplierRule rule;
            rule.star = entry.at("star").as_int();
            rule.perMille = entry.at("perMille").as_int();
            rules.starMultipliers.push_back(rule);
        }
    }
    if (json.has("gemSlotsByStar") && json.at("gemSlotsByStar").is_array()) {
        for (const auto& entry : json.at("gemSlotsByStar").as_array()) {
            rules.gemSlotsByStar.emplace_back(entry.at("star").as_int(), entry.at("slots").as_int());
        }
    }
    return rules;
}

Result<game::domain::ProgressionRules> loadProgressionRules(const std::string& filePath) {
    auto root = readJsonFile(filePath);
    if (!root.ok()) {
        return make_error(root.error().code, root.error().message);
    }
    const Json& json = root.value();
    game::domain::ProgressionRules rules;
    if (json.has("expToNext") && json.at("expToNext").is_array()) {
        for (const auto& exp : json.at("expToNext").as_array()) {
            rules.curve.expToNext.push_back(exp.as_int());
        }
    }
    rules.curve.maxLevel = json.has("maxLevel") ? json.at("maxLevel").as_int() : game::domain::kMaxLevel;
    rules.attributePointsPerLevel = json.has("attributePointsPerLevel") ? json.at("attributePointsPerLevel").as_int() : game::domain::kDefaultAttributePointsPerLevel;
    rules.skillPointsPerLevel = json.has("skillPointsPerLevel") ? json.at("skillPointsPerLevel").as_int() : game::domain::kDefaultSkillPointsPerLevel;

    if (rules.curve.expToNext.empty()) {
        return make_error(ErrorCode::ProtocolError, "progression 配置缺少 expToNext");
    }
    if (static_cast<int>(rules.curve.expToNext.size()) < rules.curve.maxLevel) {
        return make_error(ErrorCode::ProtocolError, "expToNext 数量不足以覆盖到等级上限");
    }
    return rules;
}

Result<game::domain::CombatRules> loadCombatRules(const std::string& filePath) {
    auto root = readJsonFile(filePath);
    if (!root.ok()) {
        return make_error(root.error().code, root.error().message);
    }
    const Json& json = root.value();
    game::domain::CombatRules rules;
    rules.minVariance = json.has("minVariance") ? json.at("minVariance").as_int() : game::domain::kDefaultMinVariance;
    rules.maxVariance = json.has("maxVariance") ? json.at("maxVariance").as_int() : game::domain::kDefaultMaxVariance;
    rules.critMultiplier = json.has("critMultiplier") ? json.at("critMultiplier").as_int() : game::domain::kDefaultCritMultiplier;
    rules.minDamage = json.has("minDamage") ? json.at("minDamage").as_int() : game::domain::kDefaultMinDamage;
    rules.baseHit = json.has("baseHit") ? json.at("baseHit").as_int() : game::domain::kDefaultBaseHit;
    rules.maxDefenseReduction = json.has("maxDefenseReduction") ? json.at("maxDefenseReduction").as_int() : game::domain::kDefaultMaxDefenseReduction;
    rules.levelPenalty = json.has("levelPenalty") ? json.at("levelPenalty").as_int() : game::domain::kDefaultLevelPenalty;

    if (rules.minVariance > rules.maxVariance) {
        return make_error(ErrorCode::ProtocolError, "combat 配置 minVariance 大于 maxVariance");
    }
    if (rules.minVariance <= 0 || rules.maxVariance <= 0) {
        return make_error(ErrorCode::ProtocolError, "combat 配置浮动区间必须为正");
    }
    return rules;
}

Result<game::domain::WarRules> loadWarRules(const std::string& filePath) {
    auto root = readJsonFile(filePath);
    if (!root.ok()) {
        return make_error(root.error().code, root.error().message);
    }
    const Json& json = root.value();
    game::domain::WarRules rules;
    rules.contributionToScore = json.has("contributionToScore") ? json.at("contributionToScore").as_int() : game::domain::kDefaultContributionToScore;
    rules.killScore = json.has("killScore") ? json.at("killScore").as_int() : game::domain::kDefaultKillScore;
    rules.assistScore = json.has("assistScore") ? json.at("assistScore").as_int() : game::domain::kDefaultAssistScore;
    rules.killContribution = json.has("killContribution") ? json.at("killContribution").as_int() : game::domain::kDefaultKillContribution;
    rules.assistContribution = json.has("assistContribution") ? json.at("assistContribution").as_int() : game::domain::kDefaultAssistContribution;
    rules.officeSoldier = json.has("officeSoldier") ? json.at("officeSoldier").as_int() : game::domain::kDefaultOfficeSoldier;
    rules.officeCaptain = json.has("officeCaptain") ? json.at("officeCaptain").as_int() : game::domain::kDefaultOfficeCaptain;
    rules.officeGeneral = json.has("officeGeneral") ? json.at("officeGeneral").as_int() : game::domain::kDefaultOfficeGeneral;
    rules.officeKing = json.has("officeKing") ? json.at("officeKing").as_int() : game::domain::kDefaultOfficeKing;
    return rules;
}

Result<game::domain::QuestStateMachine> loadQuestTable(const std::string& filePath) {
    auto root = readJsonFile(filePath);
    if (!root.ok()) {
        return make_error(root.error().code, root.error().message);
    }
    const Json& json = root.value();
    if (!json.has("quests") || !json.at("quests").is_array()) {
        return make_error(ErrorCode::ProtocolError, "quests 配置缺少 quests 数组");
    }

    game::domain::QuestStateMachine machine;
    for (const auto& entry : json.at("quests").as_array()) {
        const std::string context = "任务配置";
        auto id = requireInt(entry, "id", context);
        if (!id.ok()) {
            return id.error();
        }
        auto name = requireString(entry, "name", context);
        if (!name.ok()) {
            return name.error();
        }
        auto typeText = requireString(entry, "type", context);
        if (!typeText.ok()) {
            return typeText.error();
        }

        game::domain::QuestDefinition definition;
        definition.id = static_cast<game::domain::TemplateId>(id.value());
        definition.name = name.value();

        const std::string& type = typeText.value();
        if (type == "main") {
            definition.type = game::domain::QuestType::Main;
        } else if (type == "side") {
            definition.type = game::domain::QuestType::Side;
        } else if (type == "daily") {
            definition.type = game::domain::QuestType::Daily;
        } else if (type == "activity") {
            definition.type = game::domain::QuestType::Activity;
        } else if (type == "guild") {
            definition.type = game::domain::QuestType::Guild;
        } else {
            return make_error(ErrorCode::ProtocolError, "未知任务类型: " + type);
        }

        auto requiredLevel = requireInt(entry, "requiredLevel", context);
        if (!requiredLevel.ok()) {
            return requiredLevel.error();
        }
        definition.requiredLevel = requiredLevel.value();
        definition.prerequisite = static_cast<game::domain::TemplateId>(
            entry.has("prerequisite") ? entry.at("prerequisite").as_int() : 0);
        definition.autoTurnIn = entry.has("autoTurnIn") ? entry.at("autoTurnIn").as_bool() : true;

        // 目标列表：至少一个，否则任务永远无法完成。
        if (!entry.has("objectives") || !entry.at("objectives").is_array() ||
            entry.at("objectives").as_array().empty()) {
            return make_error(ErrorCode::ProtocolError,
                              context + " " + definition.name + " 缺少 objectives");
        }
        for (const auto& objectiveNode : entry.at("objectives").as_array()) {
            auto kindText = requireString(objectiveNode, "kind", "任务目标");
            if (!kindText.ok()) {
                return kindText.error();
            }
            auto target = requireInt(objectiveNode, "target", "任务目标");
            if (!target.ok()) {
                return target.error();
            }
            auto required = requireInt(objectiveNode, "required", "任务目标");
            if (!required.ok()) {
                return required.error();
            }
            if (required.value() <= 0) {
                return make_error(ErrorCode::ProtocolError, "任务目标 required 必须为正");
            }

            const std::string& kind = kindText.value();
            game::domain::ObjectiveKind objectiveKind;
            if (kind == "kill_monster") {
                objectiveKind = game::domain::ObjectiveKind::KillMonster;
            } else if (kind == "collect_item") {
                objectiveKind = game::domain::ObjectiveKind::CollectItem;
            } else if (kind == "reach_level") {
                objectiveKind = game::domain::ObjectiveKind::ReachLevel;
            } else if (kind == "talk_npc") {
                objectiveKind = game::domain::ObjectiveKind::TalkNpc;
            } else {
                return make_error(ErrorCode::ProtocolError, "未知任务目标类型: " + kind);
            }

            game::domain::QuestObjective objective;
            objective.kind = objectiveKind;
            objective.target = static_cast<game::domain::TemplateId>(target.value());
            objective.required = required.value();
            definition.objectives.push_back(objective);
        }

        // 奖励：全部字段可选，缺省为 0/空。
        if (entry.has("reward")) {
            const Json& reward = entry.at("reward");
            if (reward.has("experience")) definition.reward.experience = reward.at("experience").as_int();
            if (reward.has("silver")) definition.reward.silver = reward.at("silver").as_int();
            if (reward.has("reputation")) definition.reward.reputation = reward.at("reputation").as_int();
            if (reward.has("items") && reward.at("items").is_array()) {
                for (const auto& itemNode : reward.at("items").as_array()) {
                    // 物品奖励格式：[templateId, count]
                    if (!itemNode.is_array() || itemNode.as_array().size() != 2) {
                        return make_error(ErrorCode::ProtocolError, "任务奖励 items 必须是 [id, count] 形式");
                    }
                    const auto& pair = itemNode.as_array();
                    const int itemId = pair[0].as_int();
                    const int count = pair[1].as_int();
                    if (itemId <= 0 || count <= 0) {
                        return make_error(ErrorCode::ProtocolError, "任务奖励物品 id 与数量必须为正");
                    }
                    definition.reward.items.emplace_back(
                        static_cast<game::domain::TemplateId>(itemId), count);
                }
            }
            if (reward.has("equipment") && reward.at("equipment").is_array()) {
                for (const auto& itemNode : reward.at("equipment").as_array()) {
                    definition.reward.equipment.push_back(
                        static_cast<game::domain::TemplateId>(itemNode.as_int()));
                }
            }
        }

        machine.addDefinition(definition);
    }

    // 前置任务引用必须存在，否则任务永远无法接取。
    for (const auto& definition : machine.all()) {
        if (definition.prerequisite != 0 && machine.findDefinition(definition.prerequisite) == nullptr) {
            return make_error(ErrorCode::ProtocolError,
                              "任务 " + definition.name + " 的前置任务 " +
                                  std::to_string(definition.prerequisite) + " 不存在");
        }
    }
    return machine;
}

Result<std::vector<game::domain::EquipmentTemplate>> loadItemTemplates(
    const std::string& filePath) {
    auto root = readJsonFile(filePath);
    if (!root.ok()) {
        return root.error();
    }
    const Json& json = root.value();
    if (!json.has("items") || !json.at("items").is_array()) {
        return make_error(ErrorCode::ProtocolError, "items 配置缺少 items 数组");
    }
    std::vector<game::domain::EquipmentTemplate> templates;
    for (const auto& entry : json.at("items").as_array()) {
        const std::string context = "装备模板";
        auto id = requireInt(entry, "id", context);
        if (!id.ok()) return id.error();
        auto name = requireString(entry, "name", context);
        if (!name.ok()) return name.error();
        auto slotText = requireString(entry, "slot", context);
        if (!slotText.ok()) return slotText.error();
        auto qualityText = requireString(entry, "quality", context);
        if (!qualityText.ok()) return qualityText.error();

        game::domain::EquipmentTemplate templ;
        templ.id = static_cast<game::domain::TemplateId>(id.value());
        templ.name = name.value();
        const auto slot = game::domain::equipmentSlotFromName(slotText.value());
        const auto quality = game::domain::qualityFromName(qualityText.value());
        if (!slot.has_value() || !quality.has_value()) {
            return make_error(ErrorCode::ProtocolError,
                              context + " 非法 slot/quality: " + name.value());
        }
        templ.slot = *slot;
        templ.quality = *quality;
        if (entry.has("requiredLevel")) templ.requiredLevel = entry.at("requiredLevel").as_int();
        if (entry.has("baseStats") && entry.at("baseStats").is_object()) {
            templ.baseStats = parseAttributeSet(entry.at("baseStats"));
        }
        if (entry.has("setId")) templ.setId = entry.at("setId").as_int();
        templates.push_back(std::move(templ));
    }
    if (templates.empty()) {
        return make_error(ErrorCode::ProtocolError, "items 配置为空：掉落与任务奖励无模板可用");
    }
    return templates;
}

Result<game::domain::MonsterTable> loadMonsterTable(const std::string& filePath) {
    auto root = readJsonFile(filePath);
    if (!root.ok()) {
        return root.error();
    }
    const Json& json = root.value();
    if (!json.has("monsters") || !json.at("monsters").is_array()) {
        return make_error(ErrorCode::ProtocolError, "monsters 配置缺少 monsters 数组");
    }
    game::domain::MonsterTable table;
    for (const auto& entry : json.at("monsters").as_array()) {
        const std::string context = "怪物配置";
        auto id = requireInt(entry, "id", context);
        if (!id.ok()) return id.error();
        auto name = requireString(entry, "name", context);
        if (!name.ok()) return name.error();

        game::domain::MonsterTemplate monster;
        monster.id = static_cast<game::domain::MonsterId>(id.value());
        monster.name = name.value();
        if (entry.has("level")) monster.level = entry.at("level").as_int();
        if (entry.has("maxHp")) monster.max_hp = entry.at("maxHp").as_int();
        if (entry.has("attack")) monster.attack = entry.at("attack").as_int();
        if (entry.has("defense")) monster.defense = entry.at("defense").as_int();
        if (entry.has("experienceReward")) {
            monster.experience_reward = entry.at("experienceReward").as_int();
        }
        if (entry.has("silverReward")) monster.silver_reward = entry.at("silverReward").as_int();
        if (entry.has("aggroRadius")) monster.aggro_radius = entry.at("aggroRadius").as_int();
        if (entry.has("attackRange")) monster.attack_range = entry.at("attackRange").as_int();
        if (entry.has("attackCooldownMs")) {
            monster.attack_cooldown_ms = entry.at("attackCooldownMs").as_int();
        }
        if (entry.has("moveTilesPerTick")) {
            monster.move_tiles_per_tick = entry.at("moveTilesPerTick").as_int();
        }
        if (entry.has("patrolRadius")) monster.patrol_radius = entry.at("patrolRadius").as_int();

        if (entry.has("drops") && entry.at("drops").is_array()) {
            for (const auto& dropNode : entry.at("drops").as_array()) {
                auto itemTemplate = requireInt(dropNode, "itemTemplate", "掉落表");
                if (!itemTemplate.ok()) return itemTemplate.error();
                game::domain::DropEntry drop;
                drop.item_template = static_cast<game::domain::TemplateId>(itemTemplate.value());
                if (dropNode.has("minQuantity")) drop.min_quantity = dropNode.at("minQuantity").as_int();
                if (dropNode.has("maxQuantity")) drop.max_quantity = dropNode.at("maxQuantity").as_int();
                if (dropNode.has("weight")) drop.weight = dropNode.at("weight").as_int();
                if (dropNode.has("chancePerMille")) {
                    drop.chance_per_mille = dropNode.at("chancePerMille").as_int();
                }
                monster.drops.push_back(drop);
            }
        }
        if (monster.max_hp <= 0 || monster.attack < 0) {
            return make_error(ErrorCode::ProtocolError,
                              "怪物 " + monster.name + " 的 maxHp/attack 非法");
        }
        table.monsters.push_back(std::move(monster));
    }
    if (table.monsters.empty()) {
        return make_error(ErrorCode::ProtocolError, "monsters 配置为空");
    }
    return table;
}

Result<game::domain::WorldMap> loadWorldMap(const std::string& filePath) {
    auto root = readJsonFile(filePath);
    if (!root.ok()) {
        return root.error();
    }
    const Json& json = root.value();
    const std::string context = "地图配置";

    auto id = requireInt(json, "id", context);
    if (!id.ok()) return id.error();
    auto name = requireString(json, "name", context);
    if (!name.ok()) return name.error();
    auto columns = requireInt(json, "columns", context);
    if (!columns.ok()) return columns.error();
    auto rows = requireInt(json, "rows", context);
    if (!rows.ok()) return rows.error();
    if (columns.value() <= 0 || rows.value() <= 0) {
        return make_error(ErrorCode::ProtocolError, "地图尺寸必须为正数");
    }

    if (!json.has("spawn") || !json.at("spawn").is_object()) {
        return make_error(ErrorCode::ProtocolError, context + " 缺少对象字段: spawn");
    }
    auto spawn_x = requireInt(json.at("spawn"), "x", context + ".spawn");
    if (!spawn_x.ok()) return spawn_x.error();
    auto spawn_y = requireInt(json.at("spawn"), "y", context + ".spawn");
    if (!spawn_y.ok()) return spawn_y.error();

    std::vector<game::domain::MapRect> rects;
    if (json.has("rects") && json.at("rects").is_array()) {
        for (const auto& node : json.at("rects").as_array()) {
            auto kind = requireInt(node, "kind", context + ".rects");
            if (!kind.ok()) return kind.error();
            auto x = requireInt(node, "x", context + ".rects");
            if (!x.ok()) return x.error();
            auto y = requireInt(node, "y", context + ".rects");
            if (!y.ok()) return y.error();
            auto w = requireInt(node, "w", context + ".rects");
            if (!w.ok()) return w.error();
            auto h = requireInt(node, "h", context + ".rects");
            if (!h.ok()) return h.error();
            if (kind.value() < 0 ||
                kind.value() > static_cast<int>(game::domain::TerrainKind::Forest)) {
                return make_error(ErrorCode::ProtocolError, "未知地形种类: " +
                                  std::to_string(kind.value()));
            }
            if (w.value() <= 0 || h.value() <= 0 || x.value() < 0 || y.value() < 0 ||
                x.value() + w.value() > columns.value() ||
                y.value() + h.value() > rows.value()) {
                return make_error(ErrorCode::ProtocolError, "地形矩形越出地图边界");
            }
            game::domain::MapRect rect;
            rect.kind = static_cast<game::domain::TerrainKind>(kind.value());
            rect.x = x.value();
            rect.y = y.value();
            rect.w = w.value();
            rect.h = h.value();
            rects.push_back(rect);
        }
    }

    game::domain::WorldMap map(
        static_cast<std::uint64_t>(id.value()), name.value(), columns.value(), rows.value(),
        game::domain::GridPos{spawn_x.value(), spawn_y.value()}, std::move(rects));
    map.rebuild();
    if (!map.in_bounds(map.spawn().x, map.spawn().y) || map.is_blocked(map.spawn().x, map.spawn().y)) {
        return make_error(ErrorCode::ProtocolError, "出生点越界或落在阻挡地形上");
    }
    return map;
}

bool validateConfig(const GameConfig& config, std::string* error) {
    // 职业初始技能必须存在。
    for (const auto& classConfig : config.classes.all()) {
        for (const auto skillId : classConfig.initialSkills) {
            if (!config.skills.contains(skillId)) {
                if (error != nullptr) {
                    *error = "职业 " + classConfig.name + " 的初始技能 " +
                             std::to_string(skillId) + " 不存在";
                }
                return false;
            }
        }
    }

    // 装备模板引用的套装必须存在。
    for (const auto& templateDef : config.equipmentTemplates) {
        if (templateDef.setId == 0) {
            continue;
        }
        bool found = false;
        for (const auto& set : config.sets) {
            if (set.id == templateDef.setId) {
                found = true;
                break;
            }
        }
        if (!found) {
            if (error != nullptr) {
                *error = "装备 " + templateDef.name + " 引用的套装 " +
                         std::to_string(templateDef.setId) + " 不存在";
            }
            return false;
        }
    }

    // 怪物掉落表引用的装备模板必须存在（否则击杀掉落无法拾取）。
    for (const auto& monster : config.monsters.monsters) {
        for (const auto& drop : monster.drops) {
            bool found = false;
            for (const auto& templ : config.itemTemplates) {
                if (templ.id == drop.item_template) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                if (error != nullptr) {
                    *error = "怪物 " + monster.name + " 掉落引用了不存在的装备模板 " +
                             std::to_string(drop.item_template);
                }
                return false;
            }
        }
    }

    // 升星规则必须覆盖 1..maxStar-1。
    for (int star = 1; star < config.equipment.maxStar; ++star) {
        bool found = false;
        for (const auto& rule : config.equipment.starUpgrades) {
            if (rule.fromStar == star) {
                found = true;
                break;
            }
        }
        if (!found) {
            if (error != nullptr) {
                *error = "升星配置缺少 " + std::to_string(star) + " -> " +
                         std::to_string(star + 1) + " 的规则";
            }
            return false;
        }
    }
    return true;
}

Result<GameConfig> loadGameConfig(const std::string& configDirectory) {
    GameConfig config;

    auto classes = loadClassTable(configDirectory + "/classes.json");
    if (!classes.ok()) {
        return classes.error();
    }
    config.classes = classes.value();

    auto skills = loadSkillTable(configDirectory + "/skills.json");
    if (!skills.ok()) {
        return skills.error();
    }
    config.skills = skills.value();

    auto equipment = loadEquipmentRules(configDirectory + "/equipment.json");
    if (!equipment.ok()) {
        return equipment.error();
    }
    config.equipment = equipment.value();

    auto progression = loadProgressionRules(configDirectory + "/progression.json");
    if (!progression.ok()) {
        return progression.error();
    }
    config.progression = progression.value();

    auto combat = loadCombatRules(configDirectory + "/combat.json");
    if (!combat.ok()) {
        return combat.error();
    }
    config.combat = combat.value();

    auto war = loadWarRules(configDirectory + "/war.json");
    if (!war.ok()) {
        return war.error();
    }
    config.war = war.value();

    auto quests = loadQuestTable(configDirectory + "/quests.json");
    if (!quests.ok()) {
        return quests.error();
    }
    config.quests = quests.value();

    auto items = loadItemTemplates(configDirectory + "/items.json");
    if (!items.ok()) {
        return items.error();
    }
    config.itemTemplates = items.value();

    auto monsters = loadMonsterTable(configDirectory + "/monsters.json");
    if (!monsters.ok()) {
        return monsters.error();
    }
    config.monsters = monsters.value();

    // 地图是服务端权威寻路的唯一数据源，缺失即启动失败（不带病运行）。
    auto map = loadWorldMap(configDirectory + "/map.json");
    if (!map.ok()) {
        return map.error();
    }
    config.world_map = map.value();

    std::string error;
    if (!validateConfig(config, &error)) {
        return make_error(ErrorCode::ProtocolError, "配置引用完整性校验失败: " + error);
    }
    return config;
}

} // namespace game::infrastructure
