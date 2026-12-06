#pragma once

// 玩家存档仓储（方案 6.3）。
//
// 接口定义在这里，实现在 SqlitePlayerRepository（game/infrastructure）。
// 领域层与应用层只依赖本接口，不接触 SQLite——换存储不改业务代码。
//
// 存档内容（方案 6.3 + 需求 1.6）：
//   * 角色基础：账号、玩家 ID、职业、等级、经验、银两；
//   * 属性：已分配的加成点；
//   * 背包：装备实例与数量；
//   * 任务：进行中的任务与进度；
//   * 位置：最后已知坐标（用于重连恢复）。
//
// 落库时机（方案 6.3「关键事件同步落库」）：
//   升级、强化、任务、交易等关键行为立即落库；
//   位置等高频数据可延迟批量落库。

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "framework/core/result.hpp"

namespace game::server {

// 装备实例存档。
struct EquipmentRecord {
    std::uint64_t item_id{0};     // 唯一实例 ID
    std::uint32_t template_id{0}; // 配置模板 ID
    std::uint8_t slot{0};         // 装备槽位（EquipmentSlot）
    std::uint8_t star{1};         // 星级
    std::uint8_t refine{0};       // 强化等级
    std::int32_t quantity{1};     // 数量
};

// 角色存档。
struct PlayerRecord {
    std::uint64_t player_id{0};
    std::string account;
    std::uint8_t class_id{0};
    std::int32_t level{1};
    std::int64_t experience{0};
    std::int64_t silver{0};
    // 坐标（重连恢复用）。
    std::int32_t x{0};
    std::int32_t y{0};
    // 已分配的加成点（按 StatType 索引）。
    std::vector<std::int32_t> allocated_stats;
    std::vector<EquipmentRecord> equipment;
    // 进行中的任务 ID 列表。
    std::vector<std::uint32_t> active_quests;
};

// 玩家仓储接口。
class PlayerRepository {
public:
    virtual ~PlayerRepository() = default;

    // 按账号读取角色。不存在返回空 optional（不是错误：首次登录要创建）。
    virtual fw::Result<std::optional<PlayerRecord>> find_by_account(
        const std::string& account) = 0;

    // 按玩家 ID 读取角色。
    virtual fw::Result<std::optional<PlayerRecord>> find_by_id(std::uint64_t player_id) = 0;

    // 创建角色。账号已存在返回错误。
    virtual fw::Result<void> create(const PlayerRecord& record) = 0;

    // 保存角色（覆盖写）。角色不存在返回错误。
    virtual fw::Result<void> save(const PlayerRecord& record) = 0;

    // 删除角色。返回是否实际删除了。
    virtual fw::Result<bool> remove(std::uint64_t player_id) = 0;

    // 在线角色总数（用于运营统计）。
    virtual fw::Result<std::uint64_t> count() = 0;
};

} // namespace game::server
