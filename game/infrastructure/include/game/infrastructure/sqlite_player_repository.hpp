#pragma once

// SQLite 玩家仓储实现（方案 6.3）。
//
// 关键特性：
//   * WAL 模式：读写不互相阻塞，适合「读多写少」的游戏存档；
//   * 事务保证：一次保存要么全成要么全败，不留半截数据；
//   * schema 版本迁移框架：schema_version 表记录当前版本，
//     启动时按版本号顺序执行迁移脚本，可增量升级且可回滚。
//
// 存储位置由调用方传入（文件路径或 ":memory:"），本类不决定路径——
// 路径属于部署配置，不该硬编码在实现里。

#include <memory>
#include <string>

#include "framework/core/result.hpp"
#include "game/server/player_repository.hpp"

struct sqlite3;
struct sqlite3_stmt;

namespace game::server {

// SQLite 玩家仓储。
class SqlitePlayerRepository final : public PlayerRepository {
public:
    // 打开数据库并执行 schema 迁移。
    // path 为文件路径，或 ":memory:" 表示内存库（测试用）。
    static fw::Result<std::unique_ptr<SqlitePlayerRepository>> open(
        const std::string& path);

    ~SqlitePlayerRepository() override;

    SqlitePlayerRepository(const SqlitePlayerRepository&) = delete;
    SqlitePlayerRepository& operator=(const SqlitePlayerRepository&) = delete;

    fw::Result<std::optional<PlayerRecord>> find_by_account(
        const std::string& account) override;
    fw::Result<std::optional<PlayerRecord>> find_by_id(std::uint64_t player_id) override;
    fw::Result<void> create(const PlayerRecord& record) override;
    fw::Result<void> save(const PlayerRecord& record) override;
    fw::Result<bool> remove(std::uint64_t player_id) override;
    fw::Result<std::uint64_t> count() override;

    // 当前 schema 版本（迁移后）。
    std::int32_t schema_version() const noexcept { return schema_version_; }

    // 执行一次显式备份到指定文件（方案 6.3「每日自动备份与恢复演练」）。
    fw::Result<void> backup_to(const std::string& targetPath);

private:
    SqlitePlayerRepository(sqlite3* db, std::int32_t schema_version)
        : db_(db), schema_version_(schema_version) {}

    // 建表与迁移。
    fw::Result<void> migrate();
    fw::Result<void> createSchemaV1();
    // 读取一行并组装 PlayerRecord。
    fw::Result<std::optional<PlayerRecord>> readRow(sqlite3_stmt* stmt);

    sqlite3* db_{nullptr};
    std::int32_t schema_version_{0};
};

} // namespace game::server
