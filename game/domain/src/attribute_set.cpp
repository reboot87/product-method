#include "game/domain/attribute_set.hpp"

#include <string>

namespace game::domain {

const char* statTypeName(StatType type) {
    switch (type) {
    case StatType::MaxHp: return "max_hp";
    case StatType::MaxMp: return "max_mp";
    case StatType::PhysAttack: return "phys_attack";
    case StatType::MagicAttack: return "magic_attack";
    case StatType::PhysDefense: return "phys_defense";
    case StatType::MagicDefense: return "magic_defense";
    case StatType::Hit: return "hit";
    case StatType::Dodge: return "dodge";
    case StatType::Crit: return "crit";
    case StatType::MoveSpeed: return "move_speed";
    }
    return "unknown";
}

int AttributeSet::computePower(const AttributeSet& attributes, const int (&weights)[kStatCount]) {
    const auto& values = attributes.values();
    long long power = 0;
    for (std::size_t i = 0; i < kStatCount; ++i) {
        power += static_cast<long long>(values[i]) * weights[i];
    }
    // 战力非负，异常负值归零。
    return power > 0 ? static_cast<int>(power) : 0;
}

std::string AttributeSet::toString() const {
    std::string result;
    const auto& values = values_;
    for (std::size_t i = 0; i < kStatCount; ++i) {
        if (i != 0) {
            result += ',';
        }
        result += statTypeName(static_cast<StatType>(i));
        result += '=';
        result += std::to_string(values[i]);
    }
    return result;
}

} // namespace game::domain
