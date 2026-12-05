#include "game/domain/enum_names.hpp"

namespace game::domain {

std::optional<ClassId> classIdFromName(std::string_view name) {
    if (name == "warrior") return ClassId::Warrior;
    if (name == "mage") return ClassId::Mage;
    if (name == "archer") return ClassId::Archer;
    if (name == "immortal") return ClassId::Immortal;
    if (name == "summoner") return ClassId::Summoner;
    return std::nullopt;
}

std::string_view classIdName(ClassId id) {
    switch (id) {
    case ClassId::Warrior: return "warrior";
    case ClassId::Mage: return "mage";
    case ClassId::Archer: return "archer";
    case ClassId::Immortal: return "immortal";
    case ClassId::Summoner: return "summoner";
    }
    return "unknown";
}

std::optional<EquipmentSlot> equipmentSlotFromName(std::string_view name) {
    if (name == "weapon") return EquipmentSlot::Weapon;
    if (name == "helmet") return EquipmentSlot::Helmet;
    if (name == "armor") return EquipmentSlot::Armor;
    if (name == "necklace") return EquipmentSlot::Necklace;
    if (name == "ring1") return EquipmentSlot::Ring1;
    if (name == "ring2") return EquipmentSlot::Ring2;
    if (name == "shoes") return EquipmentSlot::Shoes;
    if (name == "bracers") return EquipmentSlot::Bracers;
    if (name == "belt") return EquipmentSlot::Belt;
    if (name == "mount") return EquipmentSlot::Mount;
    return std::nullopt;
}

std::string_view equipmentSlotName(EquipmentSlot slot) {
    switch (slot) {
    case EquipmentSlot::Weapon: return "weapon";
    case EquipmentSlot::Helmet: return "helmet";
    case EquipmentSlot::Armor: return "armor";
    case EquipmentSlot::Necklace: return "necklace";
    case EquipmentSlot::Ring1: return "ring1";
    case EquipmentSlot::Ring2: return "ring2";
    case EquipmentSlot::Shoes: return "shoes";
    case EquipmentSlot::Bracers: return "bracers";
    case EquipmentSlot::Belt: return "belt";
    case EquipmentSlot::Mount: return "mount";
    }
    return "unknown";
}

std::optional<Quality> qualityFromName(std::string_view name) {
    if (name == "white") return Quality::White;
    if (name == "blue") return Quality::Blue;
    if (name == "yellow") return Quality::Yellow;
    if (name == "green") return Quality::Green;
    if (name == "purple") return Quality::Purple;
    return std::nullopt;
}

std::string_view qualityName(Quality quality) {
    switch (quality) {
    case Quality::White: return "white";
    case Quality::Blue: return "blue";
    case Quality::Yellow: return "yellow";
    case Quality::Green: return "green";
    case Quality::Purple: return "purple";
    }
    return "unknown";
}

std::optional<StatType> statTypeFromName(std::string_view name) {
    if (name == "max_hp") return StatType::MaxHp;
    if (name == "max_mp") return StatType::MaxMp;
    if (name == "phys_attack") return StatType::PhysAttack;
    if (name == "magic_attack") return StatType::MagicAttack;
    if (name == "phys_defense") return StatType::PhysDefense;
    if (name == "magic_defense") return StatType::MagicDefense;
    if (name == "hit") return StatType::Hit;
    if (name == "dodge") return StatType::Dodge;
    if (name == "crit") return StatType::Crit;
    if (name == "move_speed") return StatType::MoveSpeed;
    return std::nullopt;
}

std::optional<Nation> nationFromName(std::string_view name) {
    if (name == "wei") return Nation::Wei;
    if (name == "shu") return Nation::Shu;
    if (name == "wu") return Nation::Wu;
    if (name == "neutral") return Nation::Neutral;
    return std::nullopt;
}

std::string_view nationName(Nation nation) {
    switch (nation) {
    case Nation::Wei: return "wei";
    case Nation::Shu: return "shu";
    case Nation::Wu: return "wu";
    case Nation::Neutral: return "neutral";
    }
    return "unknown";
}

std::optional<TargetShape> targetShapeFromName(std::string_view name) {
    if (name == "enemy") return TargetShape::Enemy;
    if (name == "enemy_area") return TargetShape::EnemyArea;
    if (name == "ally") return TargetShape::Ally;
    if (name == "ally_area") return TargetShape::AllyArea;
    if (name == "self") return TargetShape::Self;
    return std::nullopt;
}

std::string_view targetShapeName(TargetShape shape) {
    switch (shape) {
    case TargetShape::Enemy: return "enemy";
    case TargetShape::EnemyArea: return "enemy_area";
    case TargetShape::Ally: return "ally";
    case TargetShape::AllyArea: return "ally_area";
    case TargetShape::Self: return "self";
    }
    return "unknown";
}

std::optional<ObjectiveKind> objectiveKindFromName(std::string_view name) {
    if (name == "kill_monster") return ObjectiveKind::KillMonster;
    if (name == "collect_item") return ObjectiveKind::CollectItem;
    if (name == "reach_level") return ObjectiveKind::ReachLevel;
    if (name == "talk_npc") return ObjectiveKind::TalkNpc;
    return std::nullopt;
}

} // namespace game::domain
