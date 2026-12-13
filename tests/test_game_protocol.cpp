// 协议契约测试。
//
// 守护方案 2.2「契约测试」的三个要求：
//   1. 消息 schema 与实现一致（类型名、分组、方向、字段定义）；
//   2. 协议版本兼容性判定正确（major 不同拒绝、minor 更高拒绝、相同接受）；
//   3. 帧编解码往返无损，且对非法输入明确拒绝而不是静默接受。
//
// 同时覆盖输入校验（方案 2.6）：越界、类型错、缺必填字段、未知字段一律拒绝。

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "game/protocol/protocol.hpp"

#include "test_framework.hpp"

using namespace game::protocol;
using fw::Json;

namespace {

fw::Json makeObject() {
    return fw::Json::Object{};
}

// 定位仓库根目录：从测试二进制的运行目录向上找 config/protocol。
std::string locateContractFile() {
    namespace fs = std::filesystem;
    fs::path current = fs::current_path();
    for (int i = 0; i < 6; ++i) {
        const fs::path candidate = current / "config" / "protocol" / "protocol_contract.txt";
        if (fs::exists(candidate)) {
            return candidate.string();
        }
        if (!current.has_parent_path() || current.parent_path() == current) {
            break;
        }
        current = current.parent_path();
    }
    return {};
}

std::string readFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}

} // namespace

TEST(protocol_version_accepts_same_major_lower_minor) {
    // 服务端 1.2 应接受客户端 1.0 与 1.2。
    ASSERT_TRUE(isCompatible(ProtocolVersion{1, 0}, ProtocolVersion{1, 2}));
    ASSERT_TRUE(isCompatible(ProtocolVersion{1, 2}, ProtocolVersion{1, 2}));
}

TEST(protocol_version_rejects_different_major) {
    ASSERT_TRUE(!isCompatible(ProtocolVersion{2, 0}, ProtocolVersion{1, 0}));
    ASSERT_TRUE(!isCompatible(ProtocolVersion{0, 9}, ProtocolVersion{1, 0}));
}

TEST(protocol_version_rejects_newer_client_minor) {
    // 客户端 minor 高于服务端：客户端可能依赖服务端尚未实现的能力。
    ASSERT_TRUE(!isCompatible(ProtocolVersion{1, 3}, ProtocolVersion{1, 2}));
}

TEST(protocol_version_describes_readable_text) {
    ASSERT_EQ(describeVersion(ProtocolVersion{1, 2}), std::string("1.2"));
}

TEST(protocol_current_version_is_compatible_with_itself) {
    ASSERT_TRUE(isCompatible(kProtocolVersion, kProtocolVersion));
    ASSERT_TRUE(isCompatible(kMinimumClientVersion, kProtocolVersion));
}

TEST(protocol_message_names_are_unique_and_round_trip) {
    const auto& types = allMessageTypes();
    ASSERT_TRUE(!types.empty());

    for (std::size_t i = 0; i < types.size(); ++i) {
        for (std::size_t j = i + 1; j < types.size(); ++j) {
            ASSERT_TRUE(messageTypeName(types[i]) != messageTypeName(types[j]));
        }
    }

    for (const auto type : types) {
        const auto parsed = messageTypeFromName(messageTypeName(type));
        ASSERT_TRUE(parsed.has_value());
        ASSERT_EQ(*parsed, type);
    }
}

TEST(protocol_unknown_message_name_is_rejected) {
    ASSERT_TRUE(!messageTypeFromName("no.such.message").has_value());
    ASSERT_TRUE(!messageTypeFromName("").has_value());
}

TEST(protocol_every_message_has_a_schema) {
    for (const auto type : allMessageTypes()) {
        const MessageSchema* schema = findMessageSchema(type);
        ASSERT_TRUE(schema != nullptr);
        ASSERT_EQ(schema->name, messageTypeName(type));
        ASSERT_EQ(schema->group, messageGroupOf(type));
        ASSERT_EQ(schema->direction, messageDirectionOf(type));
    }
}

TEST(protocol_schema_covers_all_message_types_exactly_once) {
    ASSERT_EQ(messageSchemas().size(), allMessageTypes().size());
}

TEST(protocol_schema_field_names_unique_per_message) {
    for (const auto& schema : messageSchemas()) {
        for (std::size_t i = 0; i < schema.fields.size(); ++i) {
            for (std::size_t j = i + 1; j < schema.fields.size(); ++j) {
                ASSERT_TRUE(schema.fields[i].name != schema.fields[j].name);
            }
        }
    }
}

TEST(protocol_schema_numeric_bounds_are_ordered) {
    for (const auto& schema : messageSchemas()) {
        for (const auto& field : schema.fields) {
            switch (field.type) {
            case FieldType::Uint32:
            case FieldType::Uint64:
            case FieldType::Int64:
            case FieldType::Uint64Array:
                ASSERT_TRUE(field.min_value <= field.max_value);
                break;
            default:
                break;
            }
        }
    }
}

TEST(protocol_schema_enum_fields_have_allowlist) {
    for (const auto& schema : messageSchemas()) {
        for (const auto& field : schema.fields) {
            if (field.type == FieldType::Enum) {
                ASSERT_TRUE(!field.allowed.empty());
            }
        }
    }
}

TEST(protocol_validation_accepts_wellformed_login) {
    fw::Json payload = makeObject();
    payload["account"] = fw::Json(std::string("player_one"));
    payload["token"] = fw::Json(std::string("token-value"));

    auto result = validateMessagePayload(MessageType::SessionLogin, payload);
    ASSERT_TRUE(result.ok());
}

TEST(protocol_validation_rejects_missing_required_field) {
    fw::Json payload = makeObject();
    payload["account"] = fw::Json(std::string("player_one"));

    auto result = validateMessagePayload(MessageType::SessionLogin, payload);
    ASSERT_TRUE(!result.ok());
    ASSERT_TRUE(result.error().message.find("token") != std::string::npos);
}

TEST(protocol_validation_rejects_wrong_field_type) {
    fw::Json payload = makeObject();
    payload["account"] = fw::Json(std::string("player_one"));
    payload["token"] = fw::Json(42.0);  // 应为字符串

    auto result = validateMessagePayload(MessageType::SessionLogin, payload);
    ASSERT_TRUE(!result.ok());
}

TEST(protocol_validation_rejects_unknown_field) {
    // 客户端不得夹带 schema 未声明的字段。
    fw::Json payload = makeObject();
    payload["account"] = fw::Json(std::string("player_one"));
    payload["token"] = fw::Json(std::string("t"));
    payload["injected"] = fw::Json(std::string("x"));

    auto result = validateMessagePayload(MessageType::SessionLogin, payload);
    ASSERT_TRUE(!result.ok());
    ASSERT_TRUE(result.error().message.find("injected") != std::string::npos);
}

TEST(protocol_validation_rejects_out_of_range_number) {
    fw::Json payload = makeObject();
    payload["version_major"] = fw::Json(1.0);
    payload["version_minor"] = fw::Json(0.0);

    // tick_rate 允许范围 1..240。
    fw::Json bad = makeObject();
    bad["version_major"] = fw::Json(1.0);
    bad["version_minor"] = fw::Json(0.0);
    bad["tick_rate"] = fw::Json(10000.0);

    auto result = validateMessagePayload(MessageType::SessionHelloOk, bad);
    ASSERT_TRUE(!result.ok());
}

TEST(protocol_validation_rejects_non_integer_number) {
    fw::Json bad = makeObject();
    bad["version_major"] = fw::Json(1.5);
    bad["version_minor"] = fw::Json(0.0);
    bad["tick_rate"] = fw::Json(60.0);

    auto result = validateMessagePayload(MessageType::SessionHelloOk, bad);
    ASSERT_TRUE(!result.ok());
}

TEST(protocol_validation_rejects_oversized_string) {
    const std::string tooLong(kMaxAccountLength + 1, 'a');
    fw::Json bad = makeObject();
    bad["account"] = fw::Json(tooLong);
    bad["token"] = fw::Json(std::string("t"));

    auto result = validateMessagePayload(MessageType::SessionLogin, bad);
    ASSERT_TRUE(!result.ok());
}

TEST(protocol_validation_rejects_enum_outside_allowlist) {
    fw::Json bad = makeObject();
    bad["channel"] = fw::Json(std::string("secret_channel"));
    bad["text"] = fw::Json(std::string("hello"));

    auto result = validateMessagePayload(MessageType::ChatSend, bad);
    ASSERT_TRUE(!result.ok());
}

TEST(protocol_validation_accepts_enum_in_allowlist) {
    fw::Json payload = makeObject();
    payload["channel"] = fw::Json(std::string("world"));
    payload["text"] = fw::Json(std::string("hello"));

    auto result = validateMessagePayload(MessageType::ChatSend, payload);
    ASSERT_TRUE(result.ok());
}

TEST(protocol_validation_rejects_non_object_payload) {
    auto result = validateMessagePayload(MessageType::SessionLogin, fw::Json(nullptr));
    ASSERT_TRUE(!result.ok());
}

TEST(protocol_validation_rejects_array_element_overflow) {
    fw::Json payload = makeObject();
    fw::Json ids = fw::Json::Array{};
    for (std::size_t i = 0; i <= kMaxArrayCount; ++i) {
        ids.push_back(fw::Json(static_cast<double>(i)));
    }
    payload["entity_ids"] = std::move(ids);

    auto result = validateMessagePayload(MessageType::AoiEnter, payload);
    ASSERT_TRUE(!result.ok());
}

TEST(protocol_validation_accepts_array_within_limit) {
    fw::Json payload = makeObject();
    fw::Json ids = fw::Json::Array{};
    ids.push_back(fw::Json(1.0));
    ids.push_back(fw::Json(2.0));
    payload["entity_ids"] = std::move(ids);

    auto result = validateMessagePayload(MessageType::AoiEnter, payload);
    ASSERT_TRUE(result.ok());
}

TEST(protocol_frame_tcp_round_trip) {
    fw::Json payload = makeObject();
    payload["target_x"] = fw::Json(120.0);
    payload["target_y"] = fw::Json(-45.0);

    GameFrame frame;
    frame.type = MessageType::MoveRequest;
    frame.seq = 7;
    frame.data = payload;

    const std::string wire = encodeGameFrame(frame);
    auto decoded = decodeGameFrame(wire);
    ASSERT_TRUE(decoded.ok());
    ASSERT_EQ(decoded.value().type, MessageType::MoveRequest);
    ASSERT_EQ(decoded.value().seq, 7u);

    auto validated = validateFramePayload(decoded.value().type, decoded.value().data);
    ASSERT_TRUE(validated.ok());
}

TEST(protocol_frame_push_uses_seq_zero) {
    GameFrame frame;
    frame.type = MessageType::MoveUpdate;
    frame.seq = 0;
    frame.data = makeObject();

    auto decoded = decodeGameFrame(encodeGameFrame(frame));
    ASSERT_TRUE(decoded.ok());
    ASSERT_EQ(decoded.value().seq, 0u);
}

TEST(protocol_frame_udp_round_trip_keeps_tick_and_ack) {
    UdpFrame frame;
    frame.type = MessageType::MoveUpdate;
    frame.seq = 3;
    frame.tick = 123456;
    frame.ack = 123450;
    frame.data = makeObject();

    auto decoded = decodeUdpFrame(encodeUdpFrame(frame));
    ASSERT_TRUE(decoded.ok());
    ASSERT_EQ(decoded.value().tick, 123456u);
    ASSERT_EQ(decoded.value().ack, 123450u);
    ASSERT_EQ(decoded.value().type, MessageType::MoveUpdate);
}

TEST(protocol_frame_rejects_unknown_message_type) {
    const std::string wire = R"({"t":"no.such.type","seq":1,"d":{}})";
    auto decoded = decodeGameFrame(wire);
    ASSERT_TRUE(!decoded.ok());
    ASSERT_EQ(decoded.error().code, fw::ErrorCode::ProtocolError);
}

TEST(protocol_frame_rejects_missing_type) {
    const std::string wire = R"({"seq":1,"d":{}})";
    auto decoded = decodeGameFrame(wire);
    ASSERT_TRUE(!decoded.ok());
}

TEST(protocol_frame_rejects_malformed_json) {
    auto decoded = decodeGameFrame("{not json");
    ASSERT_TRUE(!decoded.ok());
}

TEST(protocol_frame_rejects_non_object_frame) {
    auto decoded = decodeGameFrame("[1,2,3]");
    ASSERT_TRUE(!decoded.ok());
}

TEST(protocol_frame_rejects_negative_seq) {
    const std::string wire = R"({"t":"move.request","seq":-1,"d":{}})";
    auto decoded = decodeGameFrame(wire);
    ASSERT_TRUE(!decoded.ok());
}

TEST(protocol_frame_rejects_udp_frame_missing_tick) {
    const std::string wire = R"({"t":"move.update","seq":1,"ack":0,"d":{}})";
    auto decoded = decodeUdpFrame(wire);
    ASSERT_TRUE(!decoded.ok());
    ASSERT_TRUE(decoded.error().message.find("tick") != std::string::npos);
}

TEST(protocol_schema_json_is_stable_and_complete) {
    const fw::Json first = messageSchemaToJson();
    const fw::Json second = messageSchemaToJson();
    ASSERT_EQ(first.dump(), second.dump());

    ASSERT_TRUE(first.has("protocol_major"));
    ASSERT_TRUE(first.has("protocol_minor"));
    ASSERT_TRUE(first.has("messages"));
    ASSERT_EQ(first.at("messages").as_array().size(), messageSchemas().size());
}

TEST(protocol_schema_json_records_field_constraints) {
    const fw::Json schema = messageSchemaToJson();
    bool found = false;
    for (const auto& entry : schema.at("messages").as_array()) {
        if (entry.at("name").as_string() != "session.login") {
            continue;
        }
        found = true;
        ASSERT_EQ(entry.at("group").as_string(), std::string("session"));
        ASSERT_EQ(entry.at("direction").as_string(), std::string("client_to_server"));
        ASSERT_EQ(entry.at("fields").as_array().size(), 2u);
        for (const auto& field : entry.at("fields").as_array()) {
            ASSERT_TRUE(field.has("name"));
            ASSERT_TRUE(field.has("type"));
            ASSERT_TRUE(field.has("required"));
        }
    }
    ASSERT_TRUE(found);
}

TEST(protocol_contract_lines_cover_all_messages_in_order) {
    const auto lines = messageSchemaContractLines();
    ASSERT_EQ(lines.size(), messageSchemas().size());

    for (std::size_t i = 0; i < lines.size(); ++i) {
        // 每行以消息名开头，后接方向与分组。
        const std::string& line = lines[i];
        const std::string name(messageSchemas()[i].name);
        ASSERT_TRUE(line.rfind(name + " ", 0) == 0);
    }
}

TEST(protocol_contract_text_is_deterministic) {
    ASSERT_EQ(messageSchemaContract(), messageSchemaContract());
}

TEST(protocol_contract_matches_golden_file) {
    // 契约黄金文件：字段变更后必须重新生成，否则测试失败。
    // 这正是方案 2.2「任一字段变更导致不匹配即失败」的要求。
    const std::string path = locateContractFile();
    ASSERT_TRUE(!path.empty());

    const std::string expected = messageSchemaContract();
    const std::string actual = readFile(path);
    if (actual == expected) {
        return;
    }

    // 给出首个差异行，避免 CI 日志里出现几百行无意义 diff。
    std::istringstream expectedStream(expected);
    std::istringstream actualStream(actual);
    std::string expectedLine;
    std::string actualLine;
    while (std::getline(expectedStream, expectedLine) &&
           std::getline(actualStream, actualLine)) {
        if (expectedLine != actualLine) {
            throw ::test::AssertionError(
                "协议契约与黄金文件不一致，请运行 game-config-tool protocol 重新生成。\n"
                "  期望: " + expectedLine + "\n  实际: " + actualLine);
        }
    }
    throw ::test::AssertionError(
        "协议契约与黄金文件行数不一致，请运行 game-config-tool protocol 重新生成。");
}

TEST(protocol_map_snapshot_schema_validates) {
    Json payload = Json::Object{};
    payload["map_id"] = Json(1.0);
    payload["name"] = Json("test");
    payload["columns"] = Json(64.0);
    payload["rows"] = Json(64.0);
    payload["spawn_x"] = Json(0.0);
    payload["spawn_y"] = Json(0.0);
    payload["rect_kinds"] = Json::Array{};
    payload["rect_xs"] = Json::Array{};
    payload["rect_ys"] = Json::Array{};
    payload["rect_ws"] = Json::Array{};
    payload["rect_hs"] = Json::Array{};
    ASSERT_TRUE(validateMessagePayload(MessageType::MapSnapshot, payload).ok());

    // 必填字段缺失必须拒绝。
    Json incomplete = Json::Object{};
    incomplete["map_id"] = Json(1.0);
    incomplete["name"] = Json("test");
    ASSERT_TRUE(!validateMessagePayload(MessageType::MapSnapshot, incomplete).ok());
}

TEST(protocol_move_path_schema_validates) {
    Json payload = Json::Object{};
    payload["entity_id"] = Json(1000.0);
    payload["tick"] = Json(42.0);
    payload["xs"] = Json::Array{};
    payload["ys"] = Json::Array{};
    payload["degraded"] = Json(false);
    payload["status"] = Json("found");
    ASSERT_TRUE(validateMessagePayload(MessageType::MovePath, payload).ok());

    payload["status"] = Json("bogus");
    ASSERT_TRUE(!validateMessagePayload(MessageType::MovePath, payload).ok());
}
