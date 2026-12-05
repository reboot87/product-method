#pragma once

// 领域枚举与字符串的双向转换。
// 配置表用字符串标识（可读、可热更），领域内部用枚举（类型安全）。

#include <optional>
#include <string_view>

#include "game/domain/value_types.hpp"

namespace game::domain {

// 职业
std::optional<ClassId> classIdFromName(std::string_view name);
std::string_view classIdName(ClassId id);

// 装备部位
std::optional<EquipmentSlot> equipmentSlotFromName(std::string_view name);
std::string_view equipmentSlotName(EquipmentSlot slot);

// 品质
std::optional<Quality> qualityFromName(std::string_view name);
std::string_view qualityName(Quality quality);

// 属性
std::optional<StatType> statTypeFromName(std::string_view name);

// 国家
std::optional<Nation> nationFromName(std::string_view name);
std::string_view nationName(Nation nation);

// 技能目标形状
std::optional<TargetShape> targetShapeFromName(std::string_view name);
std::string_view targetShapeName(TargetShape shape);

// 任务目标类型
std::optional<ObjectiveKind> objectiveKindFromName(std::string_view name);

} // namespace game::domain
