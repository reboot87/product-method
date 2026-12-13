#include "game/infrastructure/config_exporter.hpp"

#include <fstream>
#include <sstream>

#include "framework/serial/json.hpp"
#include "framework/serial/sha256.hpp"
#include "game/infrastructure/config_loader.hpp"
#include "game/protocol/protocol_version.hpp"

namespace game::infrastructure {

namespace {

using fw::ErrorCode;
using fw::Json;
using fw::make_error;
using fw::Result;

constexpr const char* kExportSchemaVersion = "1";
constexpr const char* kTablesKey = "tables";
constexpr const char* kContentHashKey = "content_hash";
constexpr const char* kSchemaVersionKey = "schema_version";
constexpr const char* kProtocolVersionKey = "protocol_version";

Result<Json> readJsonFile(const std::string& filePath) {
    std::ifstream in(filePath, std::ios::binary);
    if (!in) {
        return make_error(ErrorCode::NotFound, "无法打开配置文件: " + filePath);
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    auto parsed = Json::parse(buffer.str());
    if (!parsed.ok()) {
        return make_error(ErrorCode::ProtocolError, "配置文件 JSON 解析失败: " + filePath);
    }
    return parsed.value();
}

// 读取全部配置表并合并为一个对象。
Result<Json> collectTables(const std::string& configDirectory) {
    Json tables = Json::Object{};
    for (const auto& fileName : configTableFiles()) {
        auto table = readJsonFile(configDirectory + "/" + fileName);
        if (!table.ok()) {
            return make_error(table.error().code, table.error().message);
        }
        tables[fileName] = table.value();
    }
    return tables;
}

} // namespace

const std::vector<std::string>& configTableFiles() {
    static const std::vector<std::string> files = {
        "classes.json", "skills.json", "equipment.json", "items.json",
        "progression.json", "combat.json", "quests.json", "monsters.json", "war.json",
        "map.json",
    };
    return files;
}

fw::Result<ConfigExport> exportGameConfig(const std::string& configDirectory) {
    // 先走一遍完整加载：加载器本身负责 schema 校验与引用完整性校验，
    // 任一环节失败都直接终止导出，绝不产出「半合法」的产物。
    auto config = loadGameConfig(configDirectory);
    if (!config.ok()) {
        return make_error(config.error().code, config.error().message);
    }

    auto tables = collectTables(configDirectory);
    if (!tables.ok()) {
        return make_error(tables.error().code, tables.error().message);
    }

    // 规范化序列化：Json 的对象键按字典序排列，因此同一份配置
    // 在任何平台、任何构建下都产出字节一致的 tables 文本。
    ConfigExport result;
    result.payload = tables.value().dump();
    result.content_hash = fw::toHex(fw::sha256(result.payload));

    Json document = Json::Object{};
    document[kSchemaVersionKey] = Json(std::string(kExportSchemaVersion));
    document[kProtocolVersionKey] =
        Json(std::string(protocol::describeVersion(protocol::kProtocolVersion)));
    document[kContentHashKey] = Json(result.content_hash);
    document[kTablesKey] = tables.value();
    result.document = document.dump();
    return result;
}

fw::Result<void> verifyGameConfigExport(const std::string& configDirectory,
                                        const std::string& artifactPath) {
    auto exported = exportGameConfig(configDirectory);
    if (!exported.ok()) {
        return make_error(exported.error().code, exported.error().message);
    }

    auto existing = readJsonFile(artifactPath);
    if (!existing.ok()) {
        return make_error(existing.error().code, "无法读取导出产物: " + artifactPath);
    }
    const Json& document = existing.value();

    if (!document.has(kContentHashKey) || !document.at(kContentHashKey).is_string()) {
        return make_error(ErrorCode::ProtocolError, "导出产物缺少 content_hash 字段");
    }
    if (!document.has(kTablesKey) || !document.at(kTablesKey).is_object()) {
        return make_error(ErrorCode::ProtocolError, "导出产物缺少 tables 对象");
    }

    // 第一重：产物自洽性——重算 tables 指纹，必须与产物声明的一致。
    // 防止「改了 tables 却没改 content_hash」的产物被误认为有效。
    const std::string actual = document.at(kContentHashKey).as_string();
    const std::string recomputed = fw::toHex(fw::sha256(document.at(kTablesKey).dump()));
    if (actual != recomputed) {
        return make_error(ErrorCode::ProtocolError,
                          "导出产物自洽性校验失败：声明指纹 " + actual +
                              " 与 tables 重算指纹 " + recomputed + " 不一致");
    }

    // 第二重：产物与源配置一致——源配置改动后未重新导出即报错，
    // 避免客户端与服务端配置版本错配。
    if (actual != exported.value().content_hash) {
        return make_error(ErrorCode::ProtocolError,
                          "导出产物已过期：产物指纹 " + actual +
                              " 与当前配置指纹 " + exported.value().content_hash +
                              " 不一致，请重新导出");
    }
    return {};
}

} // namespace game::infrastructure
