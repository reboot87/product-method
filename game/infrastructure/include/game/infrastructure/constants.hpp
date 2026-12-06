#pragma once

// 持久化层常量。
//
// 技术参数（SQLite 行为与超时），不属于游戏平衡数值，
// 因此不进 config/game/*.json；但同样必须具名。
//
// 门禁按 basename=constants.hpp 豁免，与领域层、协议层、服务端层同一约定。

#include <cstdint>

namespace game::infrastructure {

// 当前 schema 版本。
// 每加一次不兼容的结构变更就 +1，并在仓储实现里补一个迁移步骤。
inline constexpr std::int32_t kCurrentSchemaVersion = 1;

// SQLite 忙等待超时（毫秒）：写锁被占用时最多等这么久。
// 超过即返回 SQLITE_BUSY，由调用方决定重试还是失败。
inline constexpr std::int32_t kBusyTimeoutMs = 5000;

} // namespace game::infrastructure
