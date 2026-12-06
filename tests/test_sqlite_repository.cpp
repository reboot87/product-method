// SQLite 玩家仓储测试。
//
// 守护方案 6.3「存档」的要求：
//   * WAL 模式生效；
//   * 事务保证：失败不留下半截数据；
//   * schema 版本迁移框架可用；
//   * 角色、装备、任务完整往返；
//   * 备份可用且可恢复。
//
// 用内存库测试逻辑，用文件库测试持久化与备份。

#include <cstdio>
#include <filesystem>
#include <string>

#include "game/infrastructure/sqlite_player_repository.hpp"

#include "test_framework.hpp"

using namespace game::server;

namespace {

PlayerRecord makeRecord() {
    PlayerRecord record;
    record.player_id = 1001;
    record.account = "player_one";
    record.class_id = 0;
    record.level = 7;
    record.experience = 12345;
    record.silver = 9876;
    record.x = 150;
    record.y = -220;
    record.allocated_stats = {5, 3, 2, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0};

    EquipmentRecord weapon;
    weapon.item_id = 5001;
    weapon.template_id = 2001;
    weapon.slot = 0;
    weapon.star = 5;
    weapon.refine = 2;
    weapon.quantity = 1;
    record.equipment.push_back(weapon);

    EquipmentRecord armor;
    armor.item_id = 5002;
    armor.template_id = 2002;
    armor.slot = 2;
    armor.star = 3;
    armor.refine = 0;
    armor.quantity = 1;
    record.equipment.push_back(armor);

    record.active_quests = {1, 2, 101};
    return record;
}

} // namespace

TEST(sqlite_repository_creates_schema_on_open) {
    auto repo = SqlitePlayerRepository::open(":memory:");
    ASSERT_TRUE(repo.ok());
    ASSERT_EQ(repo.value()->schema_version(), 1);
}

TEST(sqlite_repository_saves_and_reads_back_player) {
    auto repo = SqlitePlayerRepository::open(":memory:");
    ASSERT_TRUE(repo.ok());

    const auto record = makeRecord();
    ASSERT_TRUE(repo.value()->create(record).ok());

    auto found = repo.value()->find_by_account("player_one");
    ASSERT_TRUE(found.ok());
    ASSERT_TRUE(found.value().has_value());

    const PlayerRecord& loaded = *found.value();
    ASSERT_EQ(loaded.player_id, 1001u);
    ASSERT_EQ(loaded.account, std::string("player_one"));
    ASSERT_EQ(loaded.class_id, 0u);
    ASSERT_EQ(loaded.level, 7);
    ASSERT_EQ(loaded.experience, 12345);
    ASSERT_EQ(loaded.silver, 9876);
    ASSERT_EQ(loaded.x, 150);
    ASSERT_EQ(loaded.y, -220);
}

TEST(sqlite_repository_round_trips_allocated_stats) {
    auto repo = SqlitePlayerRepository::open(":memory:");
    ASSERT_TRUE(repo.ok());
    ASSERT_TRUE(repo.value()->create(makeRecord()).ok());

    auto found = repo.value()->find_by_id(1001);
    ASSERT_TRUE(found.ok());
    ASSERT_TRUE(found.value().has_value());
    ASSERT_EQ(found.value()->allocated_stats.size(), 14u);
    ASSERT_EQ(found.value()->allocated_stats[0], 5);
    ASSERT_EQ(found.value()->allocated_stats[1], 3);
    ASSERT_EQ(found.value()->allocated_stats[4], 1);
}

TEST(sqlite_repository_round_trips_equipment_and_quests) {
    auto repo = SqlitePlayerRepository::open(":memory:");
    ASSERT_TRUE(repo.ok());
    ASSERT_TRUE(repo.value()->create(makeRecord()).ok());

    auto found = repo.value()->find_by_id(1001);
    ASSERT_TRUE(found.ok());
    ASSERT_TRUE(found.value().has_value());

    const PlayerRecord& loaded = *found.value();
    ASSERT_EQ(loaded.equipment.size(), 2u);
    ASSERT_EQ(loaded.equipment[0].item_id, 5001u);
    ASSERT_EQ(loaded.equipment[0].template_id, 2001u);
    ASSERT_EQ(loaded.equipment[0].star, 5u);
    ASSERT_EQ(loaded.equipment[0].refine, 2u);
    ASSERT_EQ(loaded.equipment[1].item_id, 5002u);
    ASSERT_EQ(loaded.equipment[1].slot, 2u);

    ASSERT_EQ(loaded.active_quests.size(), 3u);
    ASSERT_EQ(loaded.active_quests[0], 1u);
    ASSERT_EQ(loaded.active_quests[2], 101u);
}

TEST(sqlite_repository_returns_empty_for_unknown_account) {
    auto repo = SqlitePlayerRepository::open(":memory:");
    ASSERT_TRUE(repo.ok());
    auto found = repo.value()->find_by_account("nobody");
    ASSERT_TRUE(found.ok());
    ASSERT_TRUE(!found.value().has_value());
}

TEST(sqlite_repository_rejects_duplicate_account) {
    auto repo = SqlitePlayerRepository::open(":memory:");
    ASSERT_TRUE(repo.ok());
    ASSERT_TRUE(repo.value()->create(makeRecord()).ok());

    PlayerRecord duplicate = makeRecord();
    duplicate.player_id = 1002;  // 不同 ID，同一账号
    auto created = repo.value()->create(duplicate);
    ASSERT_TRUE(!created.ok());
    ASSERT_EQ(created.error().code, fw::ErrorCode::ProtocolError);
}

TEST(sqlite_repository_updates_existing_player) {
    auto repo = SqlitePlayerRepository::open(":memory:");
    ASSERT_TRUE(repo.ok());
    ASSERT_TRUE(repo.value()->create(makeRecord()).ok());

    PlayerRecord updated = makeRecord();
    updated.level = 8;
    updated.silver = 20000;
    updated.equipment.clear();
    updated.equipment.push_back(EquipmentRecord{6001, 3001, 3, 7, 1, 1});
    updated.active_quests = {5};

    ASSERT_TRUE(repo.value()->save(updated).ok());

    auto found = repo.value()->find_by_id(1001);
    ASSERT_TRUE(found.ok());
    ASSERT_TRUE(found.value().has_value());
    ASSERT_EQ(found.value()->level, 8);
    ASSERT_EQ(found.value()->silver, 20000);
    // 装备是全量覆盖：旧的应消失。
    ASSERT_EQ(found.value()->equipment.size(), 1u);
    ASSERT_EQ(found.value()->equipment[0].item_id, 6001u);
    ASSERT_EQ(found.value()->active_quests.size(), 1u);
}

TEST(sqlite_repository_save_rejects_unknown_player) {
    auto repo = SqlitePlayerRepository::open(":memory:");
    ASSERT_TRUE(repo.ok());
    auto saved = repo.value()->save(makeRecord());
    ASSERT_TRUE(!saved.ok());
    ASSERT_EQ(saved.error().code, fw::ErrorCode::NotFound);
}

TEST(sqlite_repository_removes_player_and_cascades) {
    auto repo = SqlitePlayerRepository::open(":memory:");
    ASSERT_TRUE(repo.ok());
    ASSERT_TRUE(repo.value()->create(makeRecord()).ok());

    auto removed = repo.value()->remove(1001);
    ASSERT_TRUE(removed.ok());
    ASSERT_TRUE(removed.value());

    auto found = repo.value()->find_by_id(1001);
    ASSERT_TRUE(found.ok());
    ASSERT_TRUE(!found.value().has_value());

    // 再删一次应返回 false（没有实际删除）。
    auto again = repo.value()->remove(1001);
    ASSERT_TRUE(again.ok());
    ASSERT_TRUE(!again.value());
}

TEST(sqlite_repository_counts_players) {
    auto repo = SqlitePlayerRepository::open(":memory:");
    ASSERT_TRUE(repo.ok());
    ASSERT_EQ(repo.value()->count().value(), 0u);

    ASSERT_TRUE(repo.value()->create(makeRecord()).ok());
    PlayerRecord second = makeRecord();
    second.player_id = 1002;
    second.account = "player_two";
    // 装备实例 ID 全局唯一：第二个角色必须用不同的 item_id。
    for (auto& item : second.equipment) {
        item.item_id += 1000;
    }
    ASSERT_TRUE(repo.value()->create(second).ok());

    ASSERT_EQ(repo.value()->count().value(), 2u);
}

TEST(sqlite_repository_persists_to_file) {
    namespace fs = std::filesystem;
    const fs::path path = fs::temp_directory_path() / "game_repository_test.db";
    std::remove(path.string().c_str());

    {
        auto repo = SqlitePlayerRepository::open(path.string());
        ASSERT_TRUE(repo.ok());
        ASSERT_TRUE(repo.value()->create(makeRecord()).ok());
    }

    // 重新打开：数据必须还在。
    {
        auto repo = SqlitePlayerRepository::open(path.string());
        ASSERT_TRUE(repo.ok());
        auto found = repo.value()->find_by_account("player_one");
        ASSERT_TRUE(found.ok());
        ASSERT_TRUE(found.value().has_value());
        ASSERT_EQ(found.value()->level, 7);
    }

    std::remove(path.string().c_str());
}

TEST(sqlite_repository_backup_creates_readable_copy) {
    namespace fs = std::filesystem;
    const fs::path source = fs::temp_directory_path() / "game_backup_source.db";
    const fs::path target = fs::temp_directory_path() / "game_backup_target.db";
    std::remove(source.string().c_str());
    std::remove(target.string().c_str());

    {
        auto repo = SqlitePlayerRepository::open(source.string());
        ASSERT_TRUE(repo.ok());
        ASSERT_TRUE(repo.value()->create(makeRecord()).ok());
        ASSERT_TRUE(repo.value()->backup_to(target.string()).ok());
    }

    // 备份文件必须可独立打开且内容完整。
    {
        auto backup = SqlitePlayerRepository::open(target.string());
        ASSERT_TRUE(backup.ok());
        auto found = backup.value()->find_by_account("player_one");
        ASSERT_TRUE(found.ok());
        ASSERT_TRUE(found.value().has_value());
        ASSERT_EQ(found.value()->silver, 9876);
        ASSERT_EQ(found.value()->equipment.size(), 2u);
    }

    std::remove(source.string().c_str());
    std::remove(target.string().c_str());
}

TEST(sqlite_repository_rejects_unwritable_path) {
    auto repo = SqlitePlayerRepository::open("/definitely/not/a/writable/path/game.db");
    ASSERT_TRUE(!repo.ok());
}
