#pragma once

// 领域层基础值类型：枚举、ID、比例尺度。
// 纯逻辑，无 IO、无 framework 依赖（除 core/result.hpp 的错误码）。

#include <cstddef>
#include <cstdint>
#include <ostream>

#include "game/domain/constants.hpp"

namespace game::domain {

// ---- 标识符 ----
using EntityId = std::uint64_t;   // 场景内任何可寻址实体
using PlayerId = std::uint64_t;  // 玩家角色
using ItemId = std::uint64_t;    // 装备实例（带唯一 ID）
using TemplateId = std::uint32_t; // 配置模板 ID（技能/装备/任务/怪物）
using SkillId = std::uint32_t;
using QuestId = std::uint32_t;
using MonsterId = std::uint32_t;

// ---- 职业（5 个，一次性完整实现）----
enum class ClassId : std::uint8_t {
    Warrior = 0,  // 战士：近战高防
    Mage,         // 法师：远程 AOE
    Archer,       // 弓手：远程单体高暴击
    Immortal,     // 仙：治疗辅助
    Summoner,     // 召唤：宠物召唤
};

// ---- 国家（国战三国）----
enum class Nation : std::uint8_t {
    Neutral = 0,
    Wei,
    Shu,
    Wu,
};

// ---- 装备部位 ----
enum class EquipmentSlot : std::uint8_t {
    Weapon = 0,
    Helmet,
    Armor,
    Necklace,
    Ring1,
    Ring2,
    Shoes,
    Bracers,
    Belt,
    Mount,
};

// ---- 品质（白/蓝/黄/绿/紫）----
enum class Quality : std::uint8_t {
    White = 0,
    Blue,
    Yellow,
    Green,
    Purple,
};

// ---- 属性种类 ----
enum class StatType : std::uint8_t {
    MaxHp = 0,
    MaxMp,
    PhysAttack,
    MagicAttack,
    PhysDefense,
    MagicDefense,
    Hit,         // 命中，千分点
    Dodge,       // 闪避，千分点
    Crit,        // 暴击，千分点
    MoveSpeed,
};

// ---- 技能 ----
enum class SkillKind : std::uint8_t {
    Active = 0,
    Passive,
};

enum class TargetShape : std::uint8_t {
    Enemy = 0,     // 单体敌人
    EnemyArea,     // 范围敌人
    Ally,          // 单体友方
    AllyArea,      // 范围友方
    Self,
};

// ---- 任务 ----
enum class QuestType : std::uint8_t {
    Main = 0,
    Side,
    Daily,
    Activity,
    Guild,
};

enum class ObjectiveKind : std::uint8_t {
    KillMonster = 0,
    CollectItem,
    ReachLevel,
    TalkNpc,
};

// 枚举的流式输出：便于日志、测试断言与协议调试。
inline std::ostream& operator<<(std::ostream& out, ClassId id) {
    return out << static_cast<int>(id);
}
inline std::ostream& operator<<(std::ostream& out, Nation nation) {
    return out << static_cast<int>(nation);
}
inline std::ostream& operator<<(std::ostream& out, EquipmentSlot slot) {
    return out << static_cast<int>(slot);
}
inline std::ostream& operator<<(std::ostream& out, Quality quality) {
    return out << static_cast<int>(quality);
}
inline std::ostream& operator<<(std::ostream& out, StatType stat) {
    return out << static_cast<int>(stat);
}
inline std::ostream& operator<<(std::ostream& out, SkillKind kind) {
    return out << static_cast<int>(kind);
}
inline std::ostream& operator<<(std::ostream& out, TargetShape shape) {
    return out << static_cast<int>(shape);
}
inline std::ostream& operator<<(std::ostream& out, QuestType type) {
    return out << static_cast<int>(type);
}
inline std::ostream& operator<<(std::ostream& out, ObjectiveKind kind) {
    return out << static_cast<int>(kind);
}

} // namespace game::domain
