// 运维工具：数据库备份 / 恢复 / schema 版本管理。
//
// 用法：
//   game-ops-tool backup  --db <存档> --to <备份文件>
//   game-ops-tool restore --db <存档> --from <备份文件>
//   game-ops-tool migrate --db <存档>           （执行启动迁移，输出版本）
//   game-ops-tool inspect --db <存档>           （输出版本/玩家数/完整性）
//
// 设计约束：
//   * 备份用 SQLite 在线备份 API（SqlitePlayerRepository::backup_to），
//     不停服即可得到一致性快照；
//   * 恢复同样用 SQLite 备份 API 反向复制，绝不用文件覆盖——WAL 模式下
//     直接拷 .db 文件可能丢在途事务，且主库与 -wal/-shm 状态会不一致；
//   * 恢复是破坏性操作：先校验源备份完整性，再写目标，失败不改变目标。
//   * 退出码：0 成功，非 0 失败（诊断输出 stderr）。

#include <cstdio>
#include <filesystem>
#include <iostream>
#include <string>

#include <sqlite3.h>

#include "game/infrastructure/sqlite_player_repository.hpp"

namespace {

namespace fs = std::filesystem;

struct Options {
    std::string command;
    std::string db_path;
    std::string backup_path;
};

void printUsage() {
    std::cerr << "用法:\n"
              << "  game-ops-tool backup  --db <存档> --to <备份文件>\n"
              << "  game-ops-tool restore --db <存档> --from <备份文件>\n"
              << "  game-ops-tool migrate --db <存档>\n"
              << "  game-ops-tool inspect --db <存档>\n";
}

bool parseOptions(int argc, char** argv, Options* options) {
    if (argc < 2) return false;
    options->command = argv[1];
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        const bool has_value = (i + 1) < argc;
        if (arg == "--db" && has_value) {
            options->db_path = argv[++i];
        } else if ((arg == "--to" || arg == "--from") && has_value) {
            options->backup_path = argv[++i];
        } else {
            std::cerr << "无法识别的参数: " << arg << "\n";
            return false;
        }
    }
    return true;
}

int fail(const std::string& message) {
    std::cerr << "失败: " << message << "\n";
    return 1;
}

// 用 SQLite 备份 API 把 source 库复制进 target 库。
// 这是恢复的核心：保证目标库是完整、一致、可直接打开的状态。
bool copyDatabase(const std::string& source_path, const std::string& target_path) {
    sqlite3* source = nullptr;
    if (sqlite3_open_v2(source_path.c_str(), &source, SQLITE_OPEN_READONLY, nullptr) !=
        SQLITE_OK) {
        std::cerr << "打开源库失败: " << source_path << " - "
                  << (source != nullptr ? sqlite3_errmsg(source) : "unknown") << "\n";
        if (source != nullptr) sqlite3_close(source);
        return false;
    }

    sqlite3* target = nullptr;
    if (sqlite3_open_v2(target_path.c_str(), &target,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
        std::cerr << "打开目标库失败: " << target_path << " - "
                  << (target != nullptr ? sqlite3_errmsg(target) : "unknown") << "\n";
        sqlite3_close(source);
        if (target != nullptr) sqlite3_close(target);
        return false;
    }

    sqlite3_backup* backup = sqlite3_backup_init(target, "main", source, "main");
    if (backup == nullptr) {
        std::cerr << "初始化恢复失败: " << sqlite3_errmsg(target) << "\n";
        sqlite3_close(target);
        sqlite3_close(source);
        return false;
    }
    const int step = sqlite3_backup_step(backup, -1);
    const int finish = sqlite3_backup_finish(backup);
    const bool ok = step == SQLITE_DONE && finish == SQLITE_OK;
    if (!ok) {
        std::cerr << "恢复执行失败: step=" << step << " finish=" << finish << "\n";
    }
    sqlite3_close(target);
    sqlite3_close(source);
    return ok;
}

// 完整性校验：PRAGMA integrity_check 必须返回 ok。
bool integrityOk(const std::string& path) {
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        if (db != nullptr) sqlite3_close(db);
        return false;
    }
    sqlite3_stmt* stmt = nullptr;
    bool ok = false;
    if (sqlite3_prepare_v2(db, "PRAGMA integrity_check;", -1, &stmt, nullptr) == SQLITE_OK &&
        sqlite3_step(stmt) == SQLITE_ROW) {
        const unsigned char* text = sqlite3_column_text(stmt, 0);
        ok = text != nullptr && std::string(reinterpret_cast<const char*>(text)) == "ok";
    }
    if (stmt != nullptr) sqlite3_finalize(stmt);
    sqlite3_close(db);
    return ok;
}

int runBackup(const Options& options) {
    if (options.db_path.empty() || options.backup_path.empty()) {
        printUsage();
        return 2;
    }
    auto repository = game::server::SqlitePlayerRepository::open(options.db_path);
    if (!repository.ok()) return fail(repository.error().message);
    const auto result = repository.value()->backup_to(options.backup_path);
    if (!result.ok()) return fail(result.error().message);
    if (!integrityOk(options.backup_path)) {
        return fail("备份文件完整性校验失败: " + options.backup_path);
    }
    const auto size = fs::file_size(options.backup_path);
    std::printf("BACKUP_OK db=%s backup=%s bytes=%llu\n", options.db_path.c_str(),
                options.backup_path.c_str(), static_cast<unsigned long long>(size));
    return 0;
}

int runRestore(const Options& options) {
    if (options.db_path.empty() || options.backup_path.empty()) {
        printUsage();
        return 2;
    }
    // 恢复前先验源备份，坏备份绝不覆盖现存存档。
    if (!integrityOk(options.backup_path)) {
        return fail("源备份完整性校验失败，拒绝恢复: " + options.backup_path);
    }
    if (!copyDatabase(options.backup_path, options.db_path)) {
        return fail("恢复执行失败");
    }
    // 恢复后验目标，并确认能被仓储正常打开（schema 版本一致）。
    if (!integrityOk(options.db_path)) {
        return fail("恢复后目标库完整性校验失败: " + options.db_path);
    }
    auto repository = game::server::SqlitePlayerRepository::open(options.db_path);
    if (!repository.ok()) return fail("恢复后目标库无法打开: " + repository.error().message);
    std::printf("RESTORE_OK db=%s from=%s schema_version=%d players=%llu\n",
                options.db_path.c_str(), options.backup_path.c_str(),
                repository.value()->schema_version(),
                static_cast<unsigned long long>(repository.value()->count().value_or(0)));
    return 0;
}

int runMigrate(const Options& options) {
    if (options.db_path.empty()) {
        printUsage();
        return 2;
    }
    auto repository = game::server::SqlitePlayerRepository::open(options.db_path);
    if (!repository.ok()) return fail(repository.error().message);
    std::printf("MIGRATE_OK db=%s schema_version=%d\n", options.db_path.c_str(),
                repository.value()->schema_version());
    return 0;
}

int runInspect(const Options& options) {
    if (options.db_path.empty()) {
        printUsage();
        return 2;
    }
    if (!fs::exists(options.db_path)) return fail("存档不存在: " + options.db_path);
    if (!integrityOk(options.db_path)) return fail("完整性校验失败: " + options.db_path);
    auto repository = game::server::SqlitePlayerRepository::open(options.db_path);
    if (!repository.ok()) return fail(repository.error().message);
    std::printf("INSPECT_OK db=%s schema_version=%d players=%llu bytes=%llu\n",
                options.db_path.c_str(), repository.value()->schema_version(),
                static_cast<unsigned long long>(repository.value()->count().value_or(0)),
                static_cast<unsigned long long>(fs::file_size(options.db_path)));
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    Options options;
    if (!parseOptions(argc, argv, &options)) {
        printUsage();
        return 2;
    }
    if (options.command == "backup") return runBackup(options);
    if (options.command == "restore") return runRestore(options);
    if (options.command == "migrate") return runMigrate(options);
    if (options.command == "inspect") return runInspect(options);
    printUsage();
    return 2;
}
