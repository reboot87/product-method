#pragma once

// 可注入的随机源。
// 领域层所有随机（伤害浮动、暴击、升星、掉落）都必须走此接口，
// 保证：① 单测可确定性复现；② 线上掉落可按种子回放复盘。

#include <cstdint>

#include "game/domain/constants.hpp"
#include "game/domain/value_types.hpp"

namespace game::domain {

class Rng {
public:
    virtual ~Rng() = default;

    // 下一个 64 位随机源值（用于播种与哈希）。
    virtual std::uint64_t next_u64() = 0;

    // 闭区间 [lo, hi] 上的均匀整数。实现需保证 hi >= lo。
    virtual int range_inclusive(int lo, int hi) = 0;

    // 千分比概率判定：per_mille ∈ [0, 1000]，1000 表示必然命中。
    virtual bool chance(int per_mille) = 0;
};

// SplitMix64 确定性随机源。
// 同一 seed 必产生同一序列：掉落复盘、战斗回放、测试断言都依赖此性质。
class DeterministicRng final : public Rng {
public:
    explicit DeterministicRng(std::uint64_t seed) : state_(seed) {}

    std::uint64_t next_u64() override {
        state_ += kSplitMixGamma;
        std::uint64_t z = state_;
        z = (z ^ (z >> kSplitMixShift1)) * kSplitMixMul1;
        z = (z ^ (z >> kSplitMixShift2)) * kSplitMixMul2;
        return z ^ (z >> kSplitMixShift3);
    }

    int range_inclusive(int lo, int hi) override {
        if (hi <= lo) {
            return lo;
        }
        const std::uint64_t span = static_cast<std::uint64_t>(hi - lo) + 1ULL;
        return lo + static_cast<int>(next_u64() % span);
    }

    bool chance(int per_mille) override {
        if (per_mille <= 0) {
            return false;
        }
        if (per_mille >= kPerMille) {
            return true;
        }
        return range_inclusive(0, kPerMille - 1) < per_mille;
    }

private:
    std::uint64_t state_;
};

} // namespace game::domain
