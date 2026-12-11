#pragma once

// 组合根的结构性常量。不是可调玩法数值（那部分在 config/game/*.json）。

#include <cstdint>

namespace game::apps {

// 演示世界的固定随机种子：同一构建下战斗/掉落可复现，便于验收与复盘。
inline constexpr std::uint64_t kGameplayRngSeed = 20261210;

} // namespace game::apps
