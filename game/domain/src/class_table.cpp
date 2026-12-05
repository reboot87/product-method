#include "game/domain/class_table.hpp"

namespace game::domain {

void ClassTable::add(const ClassConfig& config) {
    // 同 id 覆盖：配置重载时以最后一条为准，但保持单一记录，避免重复叠加。
    for (auto& existing : configs_) {
        if (existing.id == config.id) {
            existing = config;
            return;
        }
    }
    configs_.push_back(config);
}

const ClassConfig* ClassTable::find(ClassId id) const {
    for (const auto& config : configs_) {
        if (config.id == id) {
            return &config;
        }
    }
    return nullptr;
}

AttributeSet ClassTable::attributesAt(ClassId id, int level) const {
    const ClassConfig* config = find(id);
    if (config == nullptr) {
        return AttributeSet{};
    }
    if (level < 1) {
        level = 1;
    }
    const int steps = level - 1;
    AttributeSet result = config->baseStats;
    // 逐级累加成长值：steps 次乘加 growthPerLevel。
    for (int i = 0; i < steps; ++i) {
        result += config->growthPerLevel;
    }
    return result;
}

} // namespace game::domain
