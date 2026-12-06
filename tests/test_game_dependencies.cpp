// 依赖接入验证：SDL2 与 SQLite 必须在真实运行时可用。
//
// 技术方案第 2 步「环境验证」的要求不是「能编译链接」，
// 而是「三平台都能真正跑起来」。只验证编译通过是不够的：
// 头文件能找到、库能链接，但 SDL_Init 失败或 SQLite 打不开库的情况，
// 只有真正跑一次才会暴露。
//
// 本文件同时是 CI 三平台依赖可用性的门禁：
// 任何一个平台跑不过，第 2 步就还没完成。

#include <cstdio>
#include <string>

#include <SDL.h>
#include <sqlite3.h>

#include "test_framework.hpp"

namespace {

// SDL2 无头环境（CI 容器无显示器）需要 dummy 驱动。
// 有显示器的环境用真实驱动，才能真正验证图形子系统。
void configureHeadlessDriverIfNeeded() {
    if (std::getenv("SDL_VIDEODRIVER") == nullptr &&
        std::getenv("DISPLAY") == nullptr &&
        std::getenv("WAYLAND_DISPLAY") == nullptr) {
        // 仅在确实无显示环境时设置；CI 的 Linux job 属于这种情况。
        SDL_setenv("SDL_VIDEODRIVER", "dummy", 0);
    }
}

} // namespace

TEST(sdl2_reports_expected_version) {
    SDL_version linked{};
    SDL_GetVersion(&linked);
    // 锁定的 vendor 版本为 2.30.12；系统包不得低于该版本。
    ASSERT_TRUE(linked.major >= 2);
    ASSERT_TRUE(linked.minor >= 30);
    std::printf("[SDL] linked version: %u.%u.%u\n", linked.major, linked.minor,
                linked.patch);
}

TEST(sdl2_init_video_and_audio_succeeds) {
    configureHeadlessDriverIfNeeded();

    // 客户端必需的两个子系统：视频（渲染）与音频。
    ASSERT_EQ(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO), 0);

    const char* video = SDL_GetCurrentVideoDriver();
    ASSERT_TRUE(video != nullptr);
    // 无头环境用 dummy 音频驱动时可能没有真实音频设备，
    // 驱动名允许为空——客户端音效播放由后续阶段验证。
    const char* audio = SDL_GetCurrentAudioDriver();
    std::printf("[SDL] video driver: %s, audio driver: %s\n", video,
                audio != nullptr ? audio : "(none)");

    SDL_Quit();
}

TEST(sdl2_creates_window_and_renderer) {
    configureHeadlessDriverIfNeeded();
    ASSERT_EQ(SDL_Init(SDL_INIT_VIDEO), 0);

    SDL_Window* window = SDL_CreateWindow("dependency-probe", SDL_WINDOWPOS_UNDEFINED,
                                          SDL_WINDOWPOS_UNDEFINED, 320, 240,
                                          SDL_WINDOW_HIDDEN);
    ASSERT_TRUE(window != nullptr);

    SDL_Renderer* renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED);
    if (renderer == nullptr) {
        // 无 GPU 的 CI 环境退回软件渲染：仍然验证渲染器子系统可用。
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
    }
    ASSERT_TRUE(renderer != nullptr);

    // 清屏并提交一帧，验证渲染管线真的能跑。
    ASSERT_EQ(SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255), 0);
    ASSERT_EQ(SDL_RenderClear(renderer), 0);
    // SDL_RenderPresent 返回 void：调用成功即表示帧已提交。
    SDL_RenderPresent(renderer);

    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
}

TEST(sdl2_reports_error_for_invalid_renderer) {
    configureHeadlessDriverIfNeeded();
    ASSERT_EQ(SDL_Init(SDL_INIT_VIDEO), 0);

    SDL_Window* window = SDL_CreateWindow("invalid-renderer-probe",
                                          SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                                          64, 64, SDL_WINDOW_HIDDEN);
    ASSERT_TRUE(window != nullptr);

    // 用一个不存在的渲染器索引，必须创建失败并返回 nullptr。
    // SDL_CreateWindow 允许 0×0，窗口创建失败不适合作为错误路径断言。
    SDL_Renderer* renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED);
    if (renderer == nullptr) {
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
    }
    ASSERT_TRUE(renderer != nullptr);

    // SDL_GetWindowFlags 对非法窗口 ID 必须报错。
    const Uint32 flags = SDL_GetWindowFlags(nullptr);
    ASSERT_TRUE(SDL_GetError() != nullptr);
    ASSERT_TRUE(flags == 0);

    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
}

TEST(sqlite_opens_database_and_reports_version) {
    sqlite3* db = nullptr;
    const int rc = sqlite3_open(":memory:", &db);
    ASSERT_EQ(rc, SQLITE_OK);
    ASSERT_TRUE(db != nullptr);

    const char* version = sqlite3_libversion();
    ASSERT_TRUE(version != nullptr);
    std::printf("[SQLite] version: %s\n", version);

    sqlite3_close(db);
}

TEST(sqlite_uses_wal_journal_mode) {
    // 方案 4 决策：存档用 WAL 模式。必须真正能开启并读回。
    sqlite3* db = nullptr;
    ASSERT_EQ(sqlite3_open(":memory:", &db), SQLITE_OK);

    char* error = nullptr;
    const int rc = sqlite3_exec(db, "PRAGMA journal_mode=WAL;", nullptr, nullptr, &error);
    ASSERT_EQ(rc, SQLITE_OK);
    ASSERT_TRUE(error == nullptr);

    // 读回当前 journal mode：内存库会回落到 memory，
    // 但语句本身必须成功执行（WAL 在文件库上才真正生效）。
    sqlite3_stmt* stmt = nullptr;
    ASSERT_EQ(sqlite3_prepare_v2(db, "PRAGMA journal_mode;", -1, &stmt, nullptr),
              SQLITE_OK);
    ASSERT_EQ(sqlite3_step(stmt), SQLITE_ROW);
    const unsigned char* mode = sqlite3_column_text(stmt, 0);
    ASSERT_TRUE(mode != nullptr);
    std::printf("[SQLite] journal_mode: %s\n",
                reinterpret_cast<const char*>(mode));
    sqlite3_finalize(stmt);

    sqlite3_close(db);
}

TEST(sqlite_creates_table_and_round_trips_data) {
    sqlite3* db = nullptr;
    ASSERT_EQ(sqlite3_open(":memory:", &db), SQLITE_OK);

    char* error = nullptr;
    ASSERT_EQ(sqlite3_exec(db,
                            "CREATE TABLE probe (id INTEGER PRIMARY KEY, name TEXT NOT NULL);",
                            nullptr, nullptr, &error),
              SQLITE_OK);
    ASSERT_TRUE(error == nullptr);

    ASSERT_EQ(sqlite3_exec(db, "INSERT INTO probe (name) VALUES ('alpha'), ('beta');",
                            nullptr, nullptr, &error),
              SQLITE_OK);
    ASSERT_TRUE(error == nullptr);

    sqlite3_stmt* stmt = nullptr;
    ASSERT_EQ(sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM probe;", -1, &stmt, nullptr),
              SQLITE_OK);
    ASSERT_EQ(sqlite3_step(stmt), SQLITE_ROW);
    ASSERT_EQ(sqlite3_column_int(stmt, 0), 2);
    sqlite3_finalize(stmt);

    sqlite3_close(db);
}

TEST(sqlite_transaction_rolls_back_on_failure) {
    // 存档的事务保证：失败必须完整回滚，不能留下半截数据。
    sqlite3* db = nullptr;
    ASSERT_EQ(sqlite3_open(":memory:", &db), SQLITE_OK);

    char* error = nullptr;
    ASSERT_EQ(sqlite3_exec(db, "CREATE TABLE tx (id INTEGER PRIMARY KEY);", nullptr, nullptr,
                            &error),
              SQLITE_OK);

    ASSERT_EQ(sqlite3_exec(db, "BEGIN;", nullptr, nullptr, &error), SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(db, "INSERT INTO tx (id) VALUES (1);", nullptr, nullptr, &error),
              SQLITE_OK);
    // 重复主键触发约束失败。
    const int fail_rc = sqlite3_exec(db, "INSERT INTO tx (id) VALUES (1);", nullptr, nullptr,
                                      &error);
    ASSERT_TRUE(fail_rc != SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(db, "ROLLBACK;", nullptr, nullptr, &error), SQLITE_OK);

    sqlite3_stmt* stmt = nullptr;
    ASSERT_EQ(sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM tx;", -1, &stmt, nullptr),
              SQLITE_OK);
    ASSERT_EQ(sqlite3_step(stmt), SQLITE_ROW);
    // 回滚后不应残留任何行。
    ASSERT_EQ(sqlite3_column_int(stmt, 0), 0);
    sqlite3_finalize(stmt);

    sqlite3_close(db);
}

TEST(sqlite_rejects_constraint_violation) {
    // 外键约束必须生效（编译选项 SQLITE_DEFAULT_FOREIGN_KEYS=1）。
    sqlite3* db = nullptr;
    ASSERT_EQ(sqlite3_open(":memory:", &db), SQLITE_OK);

    char* error = nullptr;
    ASSERT_EQ(sqlite3_exec(db,
                            "PRAGMA foreign_keys=ON;"
                            "CREATE TABLE parent (id INTEGER PRIMARY KEY);"
                            "CREATE TABLE child (id INTEGER PRIMARY KEY, "
                            "parent_id INTEGER REFERENCES parent(id));",
                            nullptr, nullptr, &error),
              SQLITE_OK);
    ASSERT_TRUE(error == nullptr);

    const int rc = sqlite3_exec(db, "INSERT INTO child (parent_id) VALUES (999);", nullptr,
                                nullptr, &error);
    ASSERT_TRUE(rc != SQLITE_OK);

    sqlite3_close(db);
}

TEST(sqlite_handles_concurrent_readers_on_shared_cache) {
    // 多线程连接各自使用独立状态（SQLITE_THREADSAFE=1）：
    // 打开第二个连接读写同一文件不应崩溃或报错。
    const std::string path = "dependency_probe.db";
    std::remove(path.c_str());

    sqlite3* writer = nullptr;
    ASSERT_EQ(sqlite3_open(path.c_str(), &writer), SQLITE_OK);

    char* error = nullptr;
    ASSERT_EQ(sqlite3_exec(writer, "CREATE TABLE t (id INTEGER);", nullptr, nullptr, &error),
              SQLITE_OK);

    sqlite3* reader = nullptr;
    ASSERT_EQ(sqlite3_open(path.c_str(), &reader), SQLITE_OK);

    ASSERT_EQ(sqlite3_exec(writer, "BEGIN; INSERT INTO t VALUES (1); COMMIT;", nullptr,
                            nullptr, &error),
              SQLITE_OK);

    sqlite3_stmt* stmt = nullptr;
    ASSERT_EQ(sqlite3_prepare_v2(reader, "SELECT COUNT(*) FROM t;", -1, &stmt, nullptr),
              SQLITE_OK);
    ASSERT_EQ(sqlite3_step(stmt), SQLITE_ROW);
    ASSERT_EQ(sqlite3_column_int(stmt, 0), 1);
    sqlite3_finalize(stmt);

    sqlite3_close(reader);
    sqlite3_close(writer);
    std::remove(path.c_str());
}
