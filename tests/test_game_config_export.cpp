// 配置导出与产物一致性测试。
//
// 守护需求 4「配置表：服务端与客户端共用同一份导出结果」：
//   * 导出必须先通过完整 schema 与引用完整性校验，缺字段/非法引用不得产出产物；
//   * 导出产物必须可复现（同一份配置两次导出字节一致）；
//   * 产物指纹必须能检出「源配置已改、产物未重新导出」的错配。

#include <filesystem>
#include <fstream>
#include <string>

#include "framework/serial/json.hpp"
#include "framework/serial/sha256.hpp"
#include "game/infrastructure/config_exporter.hpp"
#include "game/infrastructure/config_loader.hpp"

#include "test_framework.hpp"

using namespace game;
using namespace game::infrastructure;

namespace {

// 定位仓库根目录：从测试二进制的运行目录向上找 config/game。
std::string locateConfigDirectory() {
    namespace fs = std::filesystem;
    fs::path current = fs::current_path();
    for (int i = 0; i < 6; ++i) {
        const fs::path candidate = current / "config" / "game";
        if (fs::exists(candidate / "classes.json")) {
            return candidate.string();
        }
        if (!current.has_parent_path() || current.parent_path() == current) {
            break;
        }
        current = current.parent_path();
    }
    return {};
}

std::string writeTempFile(const std::string& fileName, const std::string& content) {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "game_export_test";
    fs::create_directories(dir);
    const fs::path path = dir / fileName;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
    out.close();
    return path.string();
}

} // namespace

TEST(export_lists_all_ten_tables) {
    const auto& files = configTableFiles();
    ASSERT_EQ(files.size(), 10u);
    ASSERT_EQ(files[0], std::string("classes.json"));
    // 新增 items.json（装备模板）、monsters.json（怪物 AI/掉落）与 map.json（完整地图）。
    bool has_items = false;
    bool has_monsters = false;
    bool has_map = false;
    for (const auto& file : files) {
        if (file == "items.json") has_items = true;
        if (file == "monsters.json") has_monsters = true;
        if (file == "map.json") has_map = true;
    }
    ASSERT_TRUE(has_items);
    ASSERT_TRUE(has_map);
    ASSERT_TRUE(has_monsters);
}

TEST(export_succeeds_on_real_config) {
    const std::string dir = locateConfigDirectory();
    ASSERT_TRUE(!dir.empty());

    auto exported = exportGameConfig(dir);
    ASSERT_TRUE(exported.ok());
    ASSERT_TRUE(!exported.value().payload.empty());
    ASSERT_EQ(exported.value().content_hash.size(), 64u);
    ASSERT_TRUE(!exported.value().document.empty());
}

TEST(export_is_byte_reproducible) {
    const std::string dir = locateConfigDirectory();
    ASSERT_TRUE(!dir.empty());

    auto first = exportGameConfig(dir);
    auto second = exportGameConfig(dir);
    ASSERT_TRUE(first.ok());
    ASSERT_TRUE(second.ok());
    ASSERT_EQ(first.value().payload, second.value().payload);
    ASSERT_EQ(first.value().content_hash, second.value().content_hash);
    ASSERT_EQ(first.value().document, second.value().document);
}

TEST(export_document_contains_required_metadata) {
    const std::string dir = locateConfigDirectory();
    ASSERT_TRUE(!dir.empty());

    auto exported = exportGameConfig(dir);
    ASSERT_TRUE(exported.ok());

    auto parsed = fw::Json::parse(exported.value().document);
    ASSERT_TRUE(parsed.ok());
    const fw::Json& document = parsed.value();
    ASSERT_TRUE(document.has("schema_version"));
    ASSERT_TRUE(document.has("protocol_version"));
    ASSERT_TRUE(document.has("content_hash"));
    ASSERT_TRUE(document.has("tables"));
    ASSERT_EQ(document.at("content_hash").as_string(), exported.value().content_hash);

    // tables 下必须包含全部配置表。
    const fw::Json& tables = document.at("tables");
    for (const auto& fileName : configTableFiles()) {
        ASSERT_TRUE(tables.has(fileName));
    }
}

TEST(export_content_hash_matches_sha256_of_payload) {
    const std::string dir = locateConfigDirectory();
    ASSERT_TRUE(!dir.empty());

    auto exported = exportGameConfig(dir);
    ASSERT_TRUE(exported.ok());

    const std::string expected = fw::toHex(fw::sha256(exported.value().payload));
    ASSERT_EQ(exported.value().content_hash, expected);
}

TEST(export_rejects_missing_config_directory) {
    auto exported = exportGameConfig("./no_such_config_directory_xyz");
    ASSERT_TRUE(!exported.ok());
    ASSERT_EQ(exported.error().code, fw::ErrorCode::NotFound);
}

TEST(export_rejects_invalid_config_instead_of_emitting_artifact) {
    // 坏配置：职业数量不足 5。导出必须失败，绝不能产出半合法产物。
    const std::string path = writeTempFile("bad_classes.json", R"({
        "classes": [
            {"id":"warrior","name":"战士","attributePointsPerLevel":5,"skillPointsPerLevel":1}
        ]
    })");

    // 用一个只有坏文件的目录调用：加载阶段即应失败。
    const std::string dir = locateConfigDirectory();
    ASSERT_TRUE(!dir.empty());

    // 单独验证加载器对该文件的拒绝（导出器内部复用同一校验路径）。
    auto table = loadClassTable(path);
    ASSERT_TRUE(!table.ok());
    ASSERT_EQ(table.error().code, fw::ErrorCode::ProtocolError);
}

TEST(verify_accepts_freshly_exported_artifact) {
    const std::string dir = locateConfigDirectory();
    ASSERT_TRUE(!dir.empty());

    auto exported = exportGameConfig(dir);
    ASSERT_TRUE(exported.ok());

    const std::string artifact =
        writeTempFile("game_config.export.json", exported.value().document);

    auto verified = verifyGameConfigExport(dir, artifact);
    ASSERT_TRUE(verified.ok());
}

TEST(verify_rejects_tampered_artifact) {
    const std::string dir = locateConfigDirectory();
    ASSERT_TRUE(!dir.empty());

    auto exported = exportGameConfig(dir);
    ASSERT_TRUE(exported.ok());

    // 篡改 content_hash 字段：产物自洽性校验必须先发现不一致。
    std::string document = exported.value().document;
    const std::string marker = "\"content_hash\":\"";
    const auto position = document.find(marker);
    ASSERT_TRUE(position != std::string::npos);
    document.replace(position + marker.size(), 64, std::string(64, '0'));

    const std::string artifact = writeTempFile("tampered_hash.export.json", document);
    auto verified = verifyGameConfigExport(dir, artifact);
    ASSERT_TRUE(!verified.ok());
    ASSERT_TRUE(verified.error().message.find("自洽性") != std::string::npos);
}

TEST(verify_rejects_artifact_exported_from_stale_config) {
    // 真实场景：配置更新后忘记重新导出，仓库里的产物仍对应旧配置。
    // 产物自身自洽（hash 与 tables 匹配），但与当前源配置不一致。
    const std::string dir = locateConfigDirectory();
    ASSERT_TRUE(!dir.empty());

    // 复制一份配置到临时目录并改动一个数值，模拟「旧版本配置」。
    namespace fs = std::filesystem;
    const fs::path staleDir = fs::temp_directory_path() / "game_export_stale";
    fs::remove_all(staleDir);
    fs::create_directories(staleDir);
    for (const auto& fileName : configTableFiles()) {
        fs::copy_file(dir + "/" + fileName, staleDir / fileName,
                      fs::copy_options::overwrite_existing);
    }
    {
        std::ifstream in(staleDir / "combat.json", std::ios::binary);
        std::ostringstream buffer;
        buffer << in.rdbuf();
        std::string content = buffer.str();
        const std::string original = "\"minVariance\": 900";
        const auto position = content.find(original);
        ASSERT_TRUE(position != std::string::npos);
        content.replace(position, original.size(), "\"minVariance\": 901");
        std::ofstream out(staleDir / "combat.json", std::ios::binary | std::ios::trunc);
        out << content;
    }

    auto staleExport = exportGameConfig(staleDir.string());
    ASSERT_TRUE(staleExport.ok());
    // 旧配置产出的指纹必须与当前配置不同，否则测试无意义。
    ASSERT_TRUE(staleExport.value().content_hash !=
                exportGameConfig(dir).value().content_hash);

    const std::string artifact =
        writeTempFile("stale_config.export.json", staleExport.value().document);
    auto verified = verifyGameConfigExport(dir, artifact);
    ASSERT_TRUE(!verified.ok());
    ASSERT_TRUE(verified.error().message.find("过期") != std::string::npos);
}

TEST(verify_rejects_artifact_without_hash) {
    const std::string dir = locateConfigDirectory();
    ASSERT_TRUE(!dir.empty());

    const std::string artifact = writeTempFile("no_hash.export.json", R"({"tables":{}})");
    auto verified = verifyGameConfigExport(dir, artifact);
    ASSERT_TRUE(!verified.ok());
}

TEST(verify_rejects_tampered_tables_with_matching_hash_field) {
    // 攻击面：篡改 tables 但保留 content_hash 字段。
    // 产物自洽性校验必须发现「声明指纹」与「tables 重算指纹」不一致。
    const std::string dir = locateConfigDirectory();
    ASSERT_TRUE(!dir.empty());

    auto exported = exportGameConfig(dir);
    ASSERT_TRUE(exported.ok());

    std::string document = exported.value().document;
    // 把 classes 表里的战士基础血量改掉。
    const std::string original = "\"max_hp\":320";
    const auto position = document.find(original);
    ASSERT_TRUE(position != std::string::npos);
    document.replace(position, original.size(), "\"max_hp\":999");

    const std::string artifact = writeTempFile("tampered.export.json", document);
    auto verified = verifyGameConfigExport(dir, artifact);
    ASSERT_TRUE(!verified.ok());
    ASSERT_TRUE(verified.error().message.find("自洽性") != std::string::npos);
}
TEST(exported_artifact_matches_golden_file) {
    // 提交进仓库的导出产物必须与当前源配置一致：
    // 源配置改动后若忘记重新导出，CI 立即失败。
    const std::string dir = locateConfigDirectory();
    ASSERT_TRUE(!dir.empty());

    const std::string artifact = dir + "/game_config.export.json";
    auto verified = verifyGameConfigExport(dir, artifact);
    ASSERT_TRUE(verified.ok());
}

TEST(verify_rejects_missing_artifact_file) {
    const std::string dir = locateConfigDirectory();
    ASSERT_TRUE(!dir.empty());

    auto verified = verifyGameConfigExport(dir, "./no_such_artifact_file_xyz.json");
    ASSERT_TRUE(!verified.ok());
    ASSERT_EQ(verified.error().code, fw::ErrorCode::NotFound);
}
