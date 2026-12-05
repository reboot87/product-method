#pragma once

// 属性容器与派生计算。
// 属性值统一为整数：千分比类属性（命中/闪避/暴击）以千分点存储，
// 避免浮点，保证服务端与客户端结算结果逐位一致。

#include <array>
#include <cstdint>
#include <string>

#include "game/domain/value_types.hpp"

namespace game::domain {

// 十项属性的定长存储。用数组 + 枚举索引而非字段，
// 便于统一遍历（装备加成汇总、协议序列化、快照 diff）。
class AttributeSet {
public:
    AttributeSet() = default;

    explicit AttributeSet(std::array<int, kStatCount> values) : values_(values) {}

    int get(StatType type) const {
        return values_[static_cast<std::size_t>(type)];
    }

    void set(StatType type, int value) {
        values_[static_cast<std::size_t>(type)] = value;
    }

    // 加法：逐项相加，允许负值（装备穿脱、属性点回收）。
    AttributeSet& operator+=(const AttributeSet& other) {
        for (std::size_t i = 0; i < kStatCount; ++i) {
            values_[i] += other.values_[i];
        }
        return *this;
    }

    AttributeSet& operator-=(const AttributeSet& other) {
        for (std::size_t i = 0; i < kStatCount; ++i) {
            values_[i] -= other.values_[i];
        }
        return *this;
    }

    // 百分比缩放：用于「按基础值加成」类词条。
    // 向下取整并保底非负，避免负防御等非法值。
    AttributeSet scaled(int per_mille) const {
        AttributeSet result;
        for (std::size_t i = 0; i < kStatCount; ++i) {
            const long long scaled_value =
                (static_cast<long long>(values_[i]) * per_mille) / kPerMille;
            result.values_[i] = scaled_value > 0 ? static_cast<int>(scaled_value) : 0;
        }
        return result;
    }

    // 当前生命/魔法不得低于 0，最大值不得低于当前值。
    void clampVitals() {
        int& hp = values_[static_cast<std::size_t>(StatType::MaxHp)];
        int& mp = values_[static_cast<std::size_t>(StatType::MaxMp)];
        if (hp < 0) {
            hp = 0;
        }
        if (mp < 0) {
            mp = 0;
        }
    }

    const std::array<int, kStatCount>& values() const { return values_; }

    bool operator==(const AttributeSet& other) const { return values_ == other.values_; }

    // 战力评分：用于排行榜与「高星装备差距明显」的设计目标。
    // 权重是配置项而非硬编码，见 combat_rules 中的 power weights。
    static int computePower(const AttributeSet& attributes, const int (&weights)[kStatCount]);

    std::string toString() const;

private:
    std::array<int, kStatCount> values_{};
};

// 命中的字段名，供协议与日志使用。
const char* statTypeName(StatType type);

} // namespace game::domain
