#pragma once

// 游戏配置表加载器（infrastructure 层）。
// 职责：把 config/game/*.json 解析为领域对象，并做引用完整性校验。
// 契约：缺字段或非法引用直接返回错误，绝不带病运行（方案 6.4）。
//
// 依赖方向：本层可以依赖 framework 的 Json 与 IO；game/domain 不依赖本层。

#include <string>

#include "framework/core/result.hpp"
#include "game/domain/class_table.hpp"
#include "game/domain/combat.hpp"
#include "game/domain/enum_names.hpp"
#include "game/domain/equipment.hpp"
#include "game/domain/nation_war.hpp"
#include "game/domain/progression.hpp"
#include "game/domain/quest.hpp"
#include "game/domain/skill.hpp"

namespace game::infrastructure {

// 全部游戏配置表。
struct GameConfig {
    game::domain::ClassTable classes;
    game::domain::SkillTable skills;
    game::domain::QuestStateMachine quests;
    game::domain::ProgressionRules progression;
    game::domain::CombatRules combat;
    game::domain::EquipmentRules equipment;
    std::vector<game::domain::EquipmentTemplate> equipmentTemplates;
    std::vector<game::domain::SetDefinition> sets;
    game::domain::WarRules war;
    std::vector<game::domain::WarObjective> warObjectives;
};

// 从目录加载全部配置表。
// 目录应包含 classes.json / skills.json / equipment.json / quests.json /
// progression.json / combat.json / war.json。
fw::Result<GameConfig> loadGameConfig(const std::string& configDirectory);

// 单表加载，便于分文件热更与单测。
fw::Result<game::domain::ClassTable> loadClassTable(const std::string& filePath);
fw::Result<game::domain::SkillTable> loadSkillTable(const std::string& filePath);
fw::Result<game::domain::EquipmentRules> loadEquipmentRules(const std::string& filePath);
fw::Result<game::domain::ProgressionRules> loadProgressionRules(const std::string& filePath);
fw::Result<game::domain::CombatRules> loadCombatRules(const std::string& filePath);
fw::Result<game::domain::WarRules> loadWarRules(const std::string& filePath);
fw::Result<game::domain::QuestStateMachine> loadQuestTable(const std::string& filePath);

// 校验整套配置的引用完整性：
// 职业初始技能必须存在、技能前置必须存在、装备套装必须存在、
// 任务前置必须存在、任务奖励引用的模板必须存在。
// 返回 false 时 error 输出首个问题。
bool validateConfig(const GameConfig& config, std::string* error);

} // namespace game::infrastructure
