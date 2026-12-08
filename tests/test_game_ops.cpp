// 第 9 步运维交付：备份恢复演练与 schema 迁移验证。
//
// 这里不是「调用 API 返回成功就通过」——而是真实落盘、真实破坏、真实恢复：
//   1. 建库并写入两条角色存档（含坐标/银两，用于比对）；
//   2. backup_to 生成备份；
//   3. 修改存档数据并清空 players 表（模拟误删）；
//   4. 从备份恢复；
//   5. 逐字段比对，确认数据完整回到备份时刻；
//   6. 用 game-ops-tool 的真实二进制再跑一遍 backup/restore/inspect。
//
// 对应方案 2.8「备份恢复演练」与 6.3「每日自动备份与恢复演练」。

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <sqlite3.h>

#include "game/infrastructure/sqlite_player_repository.hpp"
#include "game/server/player_repository.hpp"
#include "test_framework.hpp"

namespace {

namespace fs = std::filesystem;
using game::server::PlayerRecord;
using game::server::SqlitePlayerRepository;

fs::path drillDirectory() {
    const auto base = fs::temp_directory_path() / "product-method-ops-drill";
    fs::create_directories(base);
    return base;
}

std::string uniqueName(const std::string& prefix) {
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    return prefix + "_" + std::to_string(now);
}

PlayerRecord makePlayer(std::uint64_t id, const std::string& account, std::int32_t x,
                        std::int64_t silver) {
    PlayerRecord record;
    record.player_id = id;
    record.account = account;
    record.class_id = 2;
    record.level = 7;
    record.experience = 12345;
    record.silver = silver;
    record.x = x;
    record.y = 36;
    record.allocated_stats = {1, 2, 3, 4, 5, 6};
    return record;
}

void writePlayers(const std::string& db_path) {
    auto repo = SqlitePlayerRepository::open(db_path);
    ASSERT_TRUE(repo.ok());
    ASSERT_TRUE(repo.value()->create(makePlayer(1001, "ops_alice", 11, 5000)).ok());
    ASSERT_TRUE(repo.value()->create(makePlayer(1002, "ops_bob", 22, 9000)).ok());
}

// 用仓储 API 校验角色字段完整（不是只比数量）。
void verifyPlayers(const std::string& db_path, bool expect_present) {
    auto repo = SqlitePlayerRepository::open(db_path);
    ASSERT_TRUE(repo.ok());
    auto alice = repo.value()->find_by_account("ops_alice");
    auto bob = repo.value()->find_by_account("ops_bob");
    ASSERT_TRUE(alice.ok());
    ASSERT_TRUE(bob.ok());
    if (expect_present) {
        ASSERT_TRUE(alice.value().has_value());
        ASSERT_TRUE(bob.value().has_value());
        ASSERT_EQ(alice.value()->x, 11);
        ASSERT_EQ(alice.value()->silver, 5000);
        ASSERT_EQ(alice.value()->level, 7);
        ASSERT_EQ(alice.value()->allocated_stats.size(), std::size_t{6});
        ASSERT_EQ(bob.value()->x, 22);
        ASSERT_EQ(bob.value()->silver, 9000);
    } else {
        ASSERT_TRUE(!alice.value().has_value());
        ASSERT_TRUE(!bob.value().has_value());
    }
}

// 直接执行 SQL：演练里模拟「误删数据」，不是通过仓储的安全接口。
void execSql(const std::string& db_path, const std::string& sql) {
    sqlite3* db = nullptr;
    if (sqlite3_open(db_path.c_str(), &db) != SQLITE_OK) {
        if (db != nullptr) sqlite3_close(db);
        return;
    }
    char* error = nullptr;
    (void)sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &error);
    if (error != nullptr) sqlite3_free(error);
    sqlite3_close(db);
}

TEST(ops_backup_restore_roundtrip) {
    const auto dir = drillDirectory() / uniqueName("roundtrip");
    fs::create_directories(dir);
    const auto db = (dir / "game.db").string();
    const auto backup = (dir / "game.db.bak").string();

    // 1) 建库写入。
    writePlayers(db);
    verifyPlayers(db, true);

    // 2) 在线备份。
    {
        auto repo = SqlitePlayerRepository::open(db);
        ASSERT_TRUE(repo.ok());
        ASSERT_TRUE(repo.value()->backup_to(backup).ok());
        ASSERT_TRUE(fs::exists(backup));
        ASSERT_TRUE(fs::file_size(backup) > 0);
    }

    // 3) 模拟误删：清空数据且改动剩余内容。
    execSql(db, "DELETE FROM players; UPDATE schema_version SET version = 0;");
    verifyPlayers(db, false);

    // 4) 从备份恢复（SQLite 备份 API 反向复制）。
    {
        sqlite3* source = nullptr;
        sqlite3* target = nullptr;
        ASSERT_TRUE(sqlite3_open_v2(backup.c_str(), &source, SQLITE_OPEN_READONLY, nullptr) ==
                    SQLITE_OK);
        ASSERT_TRUE(sqlite3_open_v2(db.c_str(), &target,
                                    SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) ==
                    SQLITE_OK);
        sqlite3_backup* handle = sqlite3_backup_init(target, "main", source, "main");
        ASSERT_TRUE(handle != nullptr);
        ASSERT_TRUE(sqlite3_backup_step(handle, -1) == SQLITE_DONE);
        ASSERT_TRUE(sqlite3_backup_finish(handle) == SQLITE_OK);
        sqlite3_close(target);
        sqlite3_close(source);
    }

    // 5) 数据逐字段回到备份时刻，schema 版本也一并恢复。
    verifyPlayers(db, true);
    {
        auto repo = SqlitePlayerRepository::open(db);
        ASSERT_TRUE(repo.ok());
        ASSERT_EQ(repo.value()->schema_version(), 1);
    }
}

TEST(ops_schema_migration_is_idempotent) {
    const auto dir = drillDirectory() / uniqueName("migration");
    fs::create_directories(dir);
    const auto db = (dir / "game.db").string();

    // 新库自动迁移到当前版本；重复打开不报错、不重复建表。
    for (int i = 0; i < 3; ++i) {
        auto repo = SqlitePlayerRepository::open(db);
        ASSERT_TRUE(repo.ok());
        ASSERT_EQ(repo.value()->schema_version(), 1);
    }
    writePlayers(db);
    verifyPlayers(db, true);
}

#ifdef GAME_OPS_TOOL_EXECUTABLE

namespace {
struct ProcessResult {
    int exit_code{-1};
    std::string output;
};

std::string quoteForShell(const std::string& value) {
    // 测试内路径受控；统一加双引号，Windows/Linux shell 都接受。
    return "\"" + value + "\"";
}

// 用 system() 把真实工具的输出重定向到文件，拿退出码与文本。
// 运维手册里的 deploy/restore 脚本用的就是同一个二进制。
ProcessResult runTool(const std::string& tool, const std::vector<std::string>& args,
                      const fs::path& output_file) {
    std::ostringstream command;
    command << quoteForShell(tool);
    for (const auto& arg : args) command << " " << quoteForShell(arg);
    command << " > " << quoteForShell(output_file.string()) << " 2>&1";

    ProcessResult result;
#ifdef _WIN32
    // cmd /c 会剥离首尾引号：命令本身以引号开头时，必须再包一层，
    // 否则 "exe" 的外层被吃掉，变成 exe" 导致「文件名语法不正确」。
    const std::string wrapped = "\"" + command.str() + "\"";
    result.exit_code = std::system(wrapped.c_str());
#else
    result.exit_code = std::system(command.str().c_str());
#endif
    std::ifstream in(output_file);
    std::ostringstream content;
    content << in.rdbuf();
    result.output = content.str();
    return result;
}
} // namespace

// 用真实 game-ops-tool 二进制跑一次完整backup/inspect/restore，
// 验证脚本与运维手册里给出的命令确实可用。
TEST(ops_cli_backup_inspect_restore) {
    const auto dir = drillDirectory() / uniqueName("cli");
    fs::create_directories(dir);
    const auto db = (dir / "game.db").string();
    const auto backup = (dir / "game.db.bak").string();
    writePlayers(db);

    const std::string tool = GAME_OPS_TOOL_EXECUTABLE;
    {
        const auto result = runTool(tool, {"backup", "--db", db, "--to", backup},
                                    dir / "backup.log");
        ASSERT_EQ(result.exit_code, 0);
        ASSERT_TRUE(result.output.find("BACKUP_OK") != std::string::npos);
    }
    {
        const auto result = runTool(tool, {"inspect", "--db", backup}, dir / "inspect.log");
        ASSERT_EQ(result.exit_code, 0);
        ASSERT_TRUE(result.output.find("players=2") != std::string::npos);
    }
    execSql(db, "DELETE FROM players;");
    verifyPlayers(db, false);
    {
        const auto result = runTool(tool, {"restore", "--db", db, "--from", backup},
                                    dir / "restore.log");
        ASSERT_EQ(result.exit_code, 0);
        ASSERT_TRUE(result.output.find("RESTORE_OK") != std::string::npos);
    }
    verifyPlayers(db, true);
}

// 坏备份必须拒绝恢复，不能覆盖现存存档。
TEST(ops_cli_rejects_corrupt_backup) {
    const auto dir = drillDirectory() / uniqueName("corrupt");
    fs::create_directories(dir);
    const auto db = (dir / "game.db").string();
    const auto bad_backup = (dir / "bad.db").string();
    writePlayers(db);
    {
        std::ofstream out(bad_backup, std::ios::binary | std::ios::trunc);
        out << "this is not a sqlite database";
    }

    const std::string tool = GAME_OPS_TOOL_EXECUTABLE;
    const auto result = runTool(tool, {"restore", "--db", db, "--from", bad_backup},
                                dir / "corrupt.log");
    ASSERT_TRUE(result.exit_code != 0);
    // 原有存档未被破坏。
    verifyPlayers(db, true);
}

#endif

} // namespace
