#include "game/infrastructure/sqlite_player_repository.hpp"

#include <sqlite3.h>

#include <cstring>
#include <string>
#include <vector>

#include "game/domain/value_types.hpp"
#include "game/infrastructure/constants.hpp"

namespace game::server {

namespace {

using fw::ErrorCode;
using fw::make_error;
using fw::Result;

std::string sqliteError(sqlite3* db, const std::string& context) {
    const char* message = db != nullptr ? sqlite3_errmsg(db) : "数据库未打开";
    return context + ": " + std::string(message != nullptr ? message : "未知错误");
}

// 绑定语句执行助手：统一错误处理与资源释放。
class Statement {
public:
    Statement(sqlite3* db, const char* sql) : db_(db) {
        const int rc = sqlite3_prepare_v2(db, sql, -1, &stmt_, nullptr);
        ok_ = rc == SQLITE_OK;
        if (!ok_) {
            error_ = sqliteError(db, "SQL 预编译失败");
        }
    }
    ~Statement() {
        if (stmt_ != nullptr) sqlite3_finalize(stmt_);
    }

    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    bool ok() const noexcept { return ok_; }
    const std::string& error() const noexcept { return error_; }
    sqlite3_stmt* get() const noexcept { return stmt_; }

    // 绑定文本参数。
    bool bindText(int index, const std::string& value) {
        const int rc = sqlite3_bind_text(stmt_, index, value.c_str(),
                                         static_cast<int>(value.size()),
                                         SQLITE_TRANSIENT);
        if (rc != SQLITE_OK) {
            error_ = sqliteError(db_, "绑定文本参数失败");
            return false;
        }
        return true;
    }

    // 绑定 64 位整数。
    bool bindInt64(int index, std::int64_t value) {
        const int rc = sqlite3_bind_int64(stmt_, index, value);
        if (rc != SQLITE_OK) {
            error_ = sqliteError(db_, "绑定整数参数失败");
            return false;
        }
        return true;
    }

    bool bindInt(int index, int value) {
        const int rc = sqlite3_bind_int(stmt_, index, value);
        if (rc != SQLITE_OK) {
            error_ = sqliteError(db_, "绑定整数参数失败");
            return false;
        }
        return true;
    }

    bool bindBlob(int index, const void* data, int size) {
        const int rc = sqlite3_bind_blob(stmt_, index, data, size, SQLITE_TRANSIENT);
        if (rc != SQLITE_OK) {
            error_ = sqliteError(db_, "绑定二进制参数失败");
            return false;
        }
        return true;
    }

private:
    sqlite3* db_{nullptr};
    sqlite3_stmt* stmt_{nullptr};
    bool ok_{false};
    std::string error_;
};

// 执行一条不返回结果集的语句。
Result<void> execSimple(sqlite3* db, const char* sql, const std::string& context) {
    char* error = nullptr;
    const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &error);
    if (rc != SQLITE_OK) {
        std::string message = context + ": " +
                              std::string(error != nullptr ? error : "未知错误");
        if (error != nullptr) sqlite3_free(error);
        return make_error(ErrorCode::ProtocolError, std::move(message));
    }
    return {};
}

} // namespace

fw::Result<std::unique_ptr<SqlitePlayerRepository>> SqlitePlayerRepository::open(
    const std::string& path) {
    sqlite3* db = nullptr;
    const int rc = sqlite3_open_v2(path.c_str(), &db,
                                   SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    if (rc != SQLITE_OK) {
        std::string message = "打开数据库失败: " + path;
        if (db != nullptr) {
            message += ": " + std::string(sqlite3_errmsg(db));
            sqlite3_close(db);
        }
        return make_error(ErrorCode::ProtocolError, std::move(message));
    }

    // WAL 模式：读写不互相阻塞。内存库不支持 WAL，失败不致命。
    auto wal = execSimple(db, "PRAGMA journal_mode=WAL;", "设置 WAL 模式失败");
    (void)wal;
    // 外键约束必须显式开启（编译选项只是默认值，每个连接都要设）。
    (void)execSimple(db, "PRAGMA foreign_keys=ON;", "开启外键约束失败");
    const std::string busy_timeout_sql =
        "PRAGMA busy_timeout=" + std::to_string(game::infrastructure::kBusyTimeoutMs) + ";";
    (void)execSimple(db, busy_timeout_sql.c_str(), "设置忙等待超时失败");

    std::unique_ptr<SqlitePlayerRepository> repo(new SqlitePlayerRepository(db, 0));
    auto migrated = repo->migrate();
    if (!migrated.ok()) {
        sqlite3_close(db);
        return make_error(migrated.error().code, migrated.error().message);
    }
    return repo;
}

SqlitePlayerRepository::~SqlitePlayerRepository() {
    if (db_ != nullptr) {
        sqlite3_close(db_);
    }
}

fw::Result<void> SqlitePlayerRepository::migrate() {
    // 版本表不存在就是全新库，直接建到当前版本。
    auto version_table = execSimple(
        db_,
        "CREATE TABLE IF NOT EXISTS schema_version ("
        "  id INTEGER PRIMARY KEY CHECK (id = 1),"
        "  version INTEGER NOT NULL);",
        "创建版本表失败");
    if (!version_table.ok()) return version_table;

    Statement query(db_, "SELECT version FROM schema_version WHERE id = 1;");
    if (!query.ok()) {
        return make_error(ErrorCode::ProtocolError, query.error());
    }

    std::int32_t current = 0;
    if (sqlite3_step(query.get()) == SQLITE_ROW) {
        current = sqlite3_column_int(query.get(), 0);
    }

    // 按版本号顺序执行迁移：每个版本一步，可增量升级。
    // 新增不兼容变更时：在下面追加 `if (current < N) { ... }`，
    // 并把 game::infrastructure::kCurrentSchemaVersion 提升到 N。
    if (current < 1) {
        auto created = createSchemaV1();
        if (!created.ok()) return created;
        current = 1;
    }
    if (current < game::infrastructure::kCurrentSchemaVersion) {
        // 尚未实现的迁移步骤：必须显式失败，不能带着旧 schema 运行。
        return make_error(ErrorCode::ProtocolError,
                          "数据库 schema 版本 " + std::to_string(current) +
                              " 低于程序要求的 " + std::to_string(game::infrastructure::kCurrentSchemaVersion) +
                              "，缺少迁移步骤");
    }

    schema_version_ = current;
    return {};
}

fw::Result<void> SqlitePlayerRepository::createSchemaV1() {
    // 角色主表。
    auto players = execSimple(
        db_,
        "CREATE TABLE IF NOT EXISTS players ("
        "  player_id INTEGER PRIMARY KEY,"
        "  account TEXT NOT NULL UNIQUE,"
        "  class_id INTEGER NOT NULL,"
        "  level INTEGER NOT NULL DEFAULT 1,"
        "  experience INTEGER NOT NULL DEFAULT 0,"
        "  silver INTEGER NOT NULL DEFAULT 0,"
        "  x INTEGER NOT NULL DEFAULT 0,"
        "  y INTEGER NOT NULL DEFAULT 0,"
        "  allocated_stats BLOB NOT NULL DEFAULT x''"
        ");",
        "创建 players 表失败");
    if (!players.ok()) return players;

    // 装备表：外键指向 players，删角色时级联删除装备。
    auto equipment = execSimple(
        db_,
        "CREATE TABLE IF NOT EXISTS equipment ("
        "  item_id INTEGER PRIMARY KEY,"
        "  player_id INTEGER NOT NULL,"
        "  template_id INTEGER NOT NULL,"
        "  slot INTEGER NOT NULL,"
        "  star INTEGER NOT NULL DEFAULT 1,"
        "  refine INTEGER NOT NULL DEFAULT 0,"
        "  quantity INTEGER NOT NULL DEFAULT 1,"
        "  FOREIGN KEY(player_id) REFERENCES players(player_id) ON DELETE CASCADE"
        ");",
        "创建 equipment 表失败");
    if (!equipment.ok()) return equipment;

    auto equipment_index = execSimple(
        db_, "CREATE INDEX IF NOT EXISTS idx_equipment_player ON equipment(player_id);",
        "创建装备索引失败");
    if (!equipment_index.ok()) return equipment_index;

    // 任务进度表。
    auto quests = execSimple(
        db_,
        "CREATE TABLE IF NOT EXISTS player_quests ("
        "  player_id INTEGER NOT NULL,"
        "  quest_id INTEGER NOT NULL,"
        "  PRIMARY KEY(player_id, quest_id),"
        "  FOREIGN KEY(player_id) REFERENCES players(player_id) ON DELETE CASCADE"
        ");",
        "创建 player_quests 表失败");
    if (!quests.ok()) return quests;

    // 记录版本。
    const std::string version_sql =
        "INSERT OR REPLACE INTO schema_version (id, version) VALUES (1, " +
        std::to_string(game::infrastructure::kCurrentSchemaVersion) + ");";
    auto version = execSimple(db_, version_sql.c_str(), "写入 schema 版本失败");
    if (!version.ok()) return version;

    return {};
}

fw::Result<std::optional<PlayerRecord>> SqlitePlayerRepository::find_by_account(
    const std::string& account) {
    Statement stmt(db_,
                   "SELECT player_id, account, class_id, level, experience, silver, x, y,"
                   " allocated_stats FROM players WHERE account = ?1;");
    if (!stmt.ok()) {
        return make_error(ErrorCode::ProtocolError, stmt.error());
    }
    if (!stmt.bindText(1, account)) {
        return make_error(ErrorCode::ProtocolError, stmt.error());
    }
    return readRow(stmt.get());
}

fw::Result<std::optional<PlayerRecord>> SqlitePlayerRepository::find_by_id(
    std::uint64_t player_id) {
    Statement stmt(db_,
                   "SELECT player_id, account, class_id, level, experience, silver, x, y,"
                   " allocated_stats FROM players WHERE player_id = ?1;");
    if (!stmt.ok()) {
        return make_error(ErrorCode::ProtocolError, stmt.error());
    }
    if (!stmt.bindInt64(1, static_cast<std::int64_t>(player_id))) {
        return make_error(ErrorCode::ProtocolError, stmt.error());
    }
    return readRow(stmt.get());
}

fw::Result<std::optional<PlayerRecord>> SqlitePlayerRepository::readRow(sqlite3_stmt* stmt) {
    const int step = sqlite3_step(stmt);
    if (step == SQLITE_DONE) {
        return std::optional<PlayerRecord>();
    }
    if (step != SQLITE_ROW) {
        return make_error(ErrorCode::ProtocolError, "读取角色失败: " +
                                                      std::string(sqlite3_errmsg(db_)));
    }

    PlayerRecord record;
    record.player_id = static_cast<std::uint64_t>(sqlite3_column_int64(stmt, 0));
    const unsigned char* account = sqlite3_column_text(stmt, 1);
    record.account = account != nullptr ? reinterpret_cast<const char*>(account) : "";
    record.class_id = static_cast<std::uint8_t>(sqlite3_column_int(stmt, 2));
    record.level = sqlite3_column_int(stmt, 3);
    record.experience = sqlite3_column_int64(stmt, 4);
    record.silver = sqlite3_column_int64(stmt, 5);
    record.x = sqlite3_column_int(stmt, 6);
    record.y = sqlite3_column_int(stmt, 7);

    // 加成点以二进制存储：每个 int32 依次排列。
    const void* blob = sqlite3_column_blob(stmt, 8);
    const int blob_size = sqlite3_column_bytes(stmt, 8);
    if (blob != nullptr && blob_size > 0) {
        const std::size_t count = static_cast<std::size_t>(blob_size) / sizeof(std::int32_t);
        record.allocated_stats.resize(count);
        std::memcpy(record.allocated_stats.data(), blob,
                    count * sizeof(std::int32_t));
    }

    // 装备与任务另行查询。
    {
        Statement equip(db_,
                        "SELECT item_id, template_id, slot, star, refine, quantity"
                        " FROM equipment WHERE player_id = ?1 ORDER BY item_id;");
        if (!equip.ok()) {
            return make_error(ErrorCode::ProtocolError, equip.error());
        }
        if (!equip.bindInt64(1, static_cast<std::int64_t>(record.player_id))) {
            return make_error(ErrorCode::ProtocolError, equip.error());
        }
        while (sqlite3_step(equip.get()) == SQLITE_ROW) {
            EquipmentRecord item;
            item.item_id = static_cast<std::uint64_t>(sqlite3_column_int64(equip.get(), 0));
            item.template_id = static_cast<std::uint32_t>(sqlite3_column_int(equip.get(), 1));
            item.slot = static_cast<std::uint8_t>(sqlite3_column_int(equip.get(), 2));
            item.star = static_cast<std::uint8_t>(sqlite3_column_int(equip.get(), 3));
            item.refine = static_cast<std::uint8_t>(sqlite3_column_int(equip.get(), 4));
            item.quantity = sqlite3_column_int(equip.get(), 5);
            record.equipment.push_back(item);
        }
    }
    {
        Statement quests(db_,
                        "SELECT quest_id FROM player_quests WHERE player_id = ?1"
                        " ORDER BY quest_id;");
        if (!quests.ok()) {
            return make_error(ErrorCode::ProtocolError, quests.error());
        }
        if (!quests.bindInt64(1, static_cast<std::int64_t>(record.player_id))) {
            return make_error(ErrorCode::ProtocolError, quests.error());
        }
        while (sqlite3_step(quests.get()) == SQLITE_ROW) {
            record.active_quests.push_back(
                static_cast<std::uint32_t>(sqlite3_column_int(quests.get(), 0)));
        }
    }

    return std::optional<PlayerRecord>(std::move(record));
}

fw::Result<void> SqlitePlayerRepository::create(const PlayerRecord& record) {
    // 事务：角色与附属数据要么全写入，要么全不写入。
    auto begin = execSimple(db_, "BEGIN IMMEDIATE;", "开启事务失败");
    if (!begin.ok()) return begin;

    const auto rollback = [this]() {
        (void)execSimple(db_, "ROLLBACK;", "回滚事务失败");
    };

    {
        Statement stmt(db_,
                       "INSERT INTO players (player_id, account, class_id, level, experience,"
                       " silver, x, y, allocated_stats) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7,"
                       " ?8, ?9);");
        if (!stmt.ok()) {
            rollback();
            return make_error(ErrorCode::ProtocolError, stmt.error());
        }
        if (!stmt.bindInt64(1, static_cast<std::int64_t>(record.player_id)) ||
            !stmt.bindText(2, record.account) || !stmt.bindInt(3, record.class_id) ||
            !stmt.bindInt(4, record.level) || !stmt.bindInt64(5, record.experience) ||
            !stmt.bindInt64(6, record.silver) || !stmt.bindInt(7, record.x) ||
            !stmt.bindInt(8, record.y)) {
            rollback();
            return make_error(ErrorCode::ProtocolError, stmt.error());
        }
        if (!record.allocated_stats.empty()) {
            if (!stmt.bindBlob(9, record.allocated_stats.data(),
                               static_cast<int>(record.allocated_stats.size() *
                                                sizeof(std::int32_t)))) {
                rollback();
                return make_error(ErrorCode::ProtocolError, stmt.error());
            }
        }
        if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
            const std::string message = sqliteError(db_, "写入角色失败");
            rollback();
            return make_error(ErrorCode::ProtocolError, message);
        }
    }

    for (const auto& item : record.equipment) {
        Statement stmt(db_,
                       "INSERT INTO equipment (item_id, player_id, template_id, slot, star,"
                       " refine, quantity) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7);");
        if (!stmt.ok()) {
            rollback();
            return make_error(ErrorCode::ProtocolError, stmt.error());
        }
        if (!stmt.bindInt64(1, static_cast<std::int64_t>(item.item_id)) ||
            !stmt.bindInt64(2, static_cast<std::int64_t>(record.player_id)) ||
            !stmt.bindInt(3, static_cast<int>(item.template_id)) ||
            !stmt.bindInt(4, item.slot) || !stmt.bindInt(5, item.star) ||
            !stmt.bindInt(6, item.refine) || !stmt.bindInt(7, item.quantity)) {
            rollback();
            return make_error(ErrorCode::ProtocolError, stmt.error());
        }
        if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
            const std::string message = sqliteError(db_, "写入装备失败");
            rollback();
            return make_error(ErrorCode::ProtocolError, message);
        }
    }

    for (const auto quest_id : record.active_quests) {
        Statement stmt(db_,
                       "INSERT INTO player_quests (player_id, quest_id) VALUES (?1, ?2);");
        if (!stmt.ok()) {
            rollback();
            return make_error(ErrorCode::ProtocolError, stmt.error());
        }
        if (!stmt.bindInt64(1, static_cast<std::int64_t>(record.player_id)) ||
            !stmt.bindInt(2, static_cast<int>(quest_id))) {
            rollback();
            return make_error(ErrorCode::ProtocolError, stmt.error());
        }
        if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
            const std::string message = sqliteError(db_, "写入任务失败");
            rollback();
            return make_error(ErrorCode::ProtocolError, message);
        }
    }

    auto commit = execSimple(db_, "COMMIT;", "提交事务失败");
    if (!commit.ok()) {
        rollback();
        return commit;
    }
    return {};
}

fw::Result<void> SqlitePlayerRepository::save(const PlayerRecord& record) {
    auto begin = execSimple(db_, "BEGIN IMMEDIATE;", "开启事务失败");
    if (!begin.ok()) return begin;

    const auto rollback = [this]() {
        (void)execSimple(db_, "ROLLBACK;", "回滚事务失败");
    };

    {
        Statement stmt(db_,
                       "UPDATE players SET class_id = ?2, level = ?3, experience = ?4,"
                       " silver = ?5, x = ?6, y = ?7, allocated_stats = ?8"
                       " WHERE player_id = ?1;");
        if (!stmt.ok()) {
            rollback();
            return make_error(ErrorCode::ProtocolError, stmt.error());
        }
        if (!stmt.bindInt64(1, static_cast<std::int64_t>(record.player_id)) ||
            !stmt.bindInt(2, record.class_id) || !stmt.bindInt(3, record.level) ||
            !stmt.bindInt64(4, record.experience) || !stmt.bindInt64(5, record.silver) ||
            !stmt.bindInt(6, record.x) || !stmt.bindInt(7, record.y)) {
            rollback();
            return make_error(ErrorCode::ProtocolError, stmt.error());
        }
        if (!record.allocated_stats.empty()) {
            if (!stmt.bindBlob(8, record.allocated_stats.data(),
                               static_cast<int>(record.allocated_stats.size() *
                                                sizeof(std::int32_t)))) {
                rollback();
                return make_error(ErrorCode::ProtocolError, stmt.error());
            }
        }
        if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
            const std::string message = sqliteError(db_, "更新角色失败");
            rollback();
            return make_error(ErrorCode::ProtocolError, message);
        }
        if (sqlite3_changes(db_) == 0) {
            rollback();
            return make_error(ErrorCode::NotFound, "角色不存在，无法保存");
        }
    }

    // 装备与任务是全量覆盖：先清后写，保证与存档一致。
    {
        Statement stmt(db_, "DELETE FROM equipment WHERE player_id = ?1;");
        if (!stmt.ok()) {
            rollback();
            return make_error(ErrorCode::ProtocolError, stmt.error());
        }
        if (!stmt.bindInt64(1, static_cast<std::int64_t>(record.player_id))) {
            rollback();
            return make_error(ErrorCode::ProtocolError, stmt.error());
        }
        if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
            rollback();
            return make_error(ErrorCode::ProtocolError, "清理旧装备失败");
        }
    }
    {
        Statement stmt(db_, "DELETE FROM player_quests WHERE player_id = ?1;");
        if (!stmt.ok()) {
            rollback();
            return make_error(ErrorCode::ProtocolError, stmt.error());
        }
        if (!stmt.bindInt64(1, static_cast<std::int64_t>(record.player_id))) {
            rollback();
            return make_error(ErrorCode::ProtocolError, stmt.error());
        }
        if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
            rollback();
            return make_error(ErrorCode::ProtocolError, "清理旧任务失败");
        }
    }

    for (const auto& item : record.equipment) {
        Statement stmt(db_,
                       "INSERT INTO equipment (item_id, player_id, template_id, slot, star,"
                       " refine, quantity) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7);");
        if (!stmt.ok()) {
            rollback();
            return make_error(ErrorCode::ProtocolError, stmt.error());
        }
        if (!stmt.bindInt64(1, static_cast<std::int64_t>(item.item_id)) ||
            !stmt.bindInt64(2, static_cast<std::int64_t>(record.player_id)) ||
            !stmt.bindInt(3, static_cast<int>(item.template_id)) ||
            !stmt.bindInt(4, item.slot) || !stmt.bindInt(5, item.star) ||
            !stmt.bindInt(6, item.refine) || !stmt.bindInt(7, item.quantity)) {
            rollback();
            return make_error(ErrorCode::ProtocolError, stmt.error());
        }
        if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
            const std::string message = sqliteError(db_, "写入装备失败");
            rollback();
            return make_error(ErrorCode::ProtocolError, message);
        }
    }

    for (const auto quest_id : record.active_quests) {
        Statement stmt(db_,
                       "INSERT INTO player_quests (player_id, quest_id) VALUES (?1, ?2);");
        if (!stmt.ok()) {
            rollback();
            return make_error(ErrorCode::ProtocolError, stmt.error());
        }
        if (!stmt.bindInt64(1, static_cast<std::int64_t>(record.player_id)) ||
            !stmt.bindInt(2, static_cast<int>(quest_id))) {
            rollback();
            return make_error(ErrorCode::ProtocolError, stmt.error());
        }
        if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
            const std::string message = sqliteError(db_, "写入任务失败");
            rollback();
            return make_error(ErrorCode::ProtocolError, message);
        }
    }

    auto commit = execSimple(db_, "COMMIT;", "提交事务失败");
    if (!commit.ok()) {
        rollback();
        return commit;
    }
    return {};
}

fw::Result<bool> SqlitePlayerRepository::remove(std::uint64_t player_id) {
    auto begin = execSimple(db_, "BEGIN IMMEDIATE;", "开启事务失败");
    if (!begin.ok()) return make_error(begin.error().code, begin.error().message);

    // 装备与任务靠外键级联删除。
    {
        Statement stmt(db_, "DELETE FROM players WHERE player_id = ?1;");
        if (!stmt.ok()) {
            (void)execSimple(db_, "ROLLBACK;", "回滚事务失败");
            return make_error(ErrorCode::ProtocolError, stmt.error());
        }
        if (!stmt.bindInt64(1, static_cast<std::int64_t>(player_id))) {
            (void)execSimple(db_, "ROLLBACK;", "回滚事务失败");
            return make_error(ErrorCode::ProtocolError, stmt.error());
        }
        if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
            const std::string message = sqliteError(db_, "删除角色失败");
            (void)execSimple(db_, "ROLLBACK;", "回滚事务失败");
            return make_error(ErrorCode::ProtocolError, message);
        }
        const bool removed = sqlite3_changes(db_) > 0;

        auto commit = execSimple(db_, "COMMIT;", "提交事务失败");
        if (!commit.ok()) {
            (void)execSimple(db_, "ROLLBACK;", "回滚事务失败");
            return make_error(commit.error().code, commit.error().message);
        }
        return removed;
    }
}

fw::Result<std::uint64_t> SqlitePlayerRepository::count() {
    Statement stmt(db_, "SELECT COUNT(*) FROM players;");
    if (!stmt.ok()) {
        return make_error(ErrorCode::ProtocolError, stmt.error());
    }
    if (sqlite3_step(stmt.get()) != SQLITE_ROW) {
        return make_error(ErrorCode::ProtocolError, "统计角色数失败");
    }
    return static_cast<std::uint64_t>(sqlite3_column_int64(stmt.get(), 0));
}

fw::Result<void> SqlitePlayerRepository::backup_to(const std::string& targetPath) {
    // SQLite 的在线备份 API：不需要停服即可得到一致性快照。
    sqlite3* target = nullptr;
    const int rc = sqlite3_open_v2(targetPath.c_str(), &target,
                                   SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    if (rc != SQLITE_OK) {
        std::string message = "打开备份目标失败: " + targetPath;
        if (target != nullptr) {
            message += ": " + std::string(sqlite3_errmsg(target));
            sqlite3_close(target);
        }
        return make_error(ErrorCode::ProtocolError, std::move(message));
    }

    sqlite3_backup* backup = sqlite3_backup_init(target, "main", db_, "main");
    if (backup == nullptr) {
        const std::string message = "创建备份失败: " + std::string(sqlite3_errmsg(target));
        sqlite3_close(target);
        return make_error(ErrorCode::ProtocolError, message);
    }

    const int step = sqlite3_backup_step(backup, -1);
    sqlite3_backup_finish(backup);
    sqlite3_close(target);

    if (step != SQLITE_DONE) {
        return make_error(ErrorCode::ProtocolError, "备份执行失败");
    }
    return {};
}

} // namespace game::server
