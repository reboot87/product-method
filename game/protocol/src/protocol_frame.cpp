#include "game/protocol/protocol_frame.hpp"

#include <string>

#include "game/protocol/constants.hpp"

namespace game::protocol {

namespace {

fw::Error frameError(std::string message) {
    return fw::make_error(fw::ErrorCode::ProtocolError, std::move(message));
}

// 从 JSON 读取非负整数（用于 seq / tick / ack）。
// JSON 数值以双精度承载，超过 2^53-1 的整数无法无损往返，一律拒绝。
fw::Result<std::uint64_t> readUint(const fw::Json& root, const char* key,
                                    bool required) {
    if (!root.has(key)) {
        if (required) {
            return frameError(std::string("帧缺少字段: ") + key);
        }
        return std::uint64_t{0};
    }
    const fw::Json& value = root.at(key);
    if (!value.is_number()) {
        return frameError(std::string("帧字段类型错误（应为数值）: ") + key);
    }
    const double raw = value.as_double();
    if (raw != static_cast<double>(static_cast<std::int64_t>(raw))) {
        return frameError(std::string("帧字段必须是整数: ") + key);
    }
    if (raw < 0.0 || raw > static_cast<double>(kMaxSafeJsonInteger)) {
        return frameError(std::string("帧字段超出安全整数范围: ") + key);
    }
    return static_cast<std::uint64_t>(raw);
}

fw::Result<MessageType> readType(const fw::Json& root) {
    if (!root.has("t") || !root.at("t").is_string()) {
        return frameError("帧缺少字符串字段 t");
    }
    const std::string name = root.at("t").as_string();
    const auto type = messageTypeFromName(name);
    if (!type.has_value()) {
        return frameError("未知消息类型: " + name);
    }
    return *type;
}

} // namespace

std::string encodeGameFrame(const GameFrame& frame) {
    fw::Json root = fw::Json::Object{};
    root["t"] = fw::Json(std::string(messageTypeName(frame.type)));
    root["seq"] = fw::Json(frame.seq);
    root["d"] = frame.data.is_null() ? fw::Json(fw::Json::Object{}) : frame.data;
    return root.dump();
}

std::string encodeUdpFrame(const UdpFrame& frame) {
    fw::Json root = fw::Json::Object{};
    root["t"] = fw::Json(std::string(messageTypeName(frame.type)));
    root["seq"] = fw::Json(frame.seq);
    root["tick"] = fw::Json(frame.tick);
    root["ack"] = fw::Json(frame.ack);
    root["d"] = frame.data.is_null() ? fw::Json(fw::Json::Object{}) : frame.data;
    return root.dump();
}

fw::Result<GameFrame> decodeGameFrame(std::string_view text) {
    auto parsed = fw::Json::parse(text);
    if (!parsed.ok()) {
        return parsed.error();
    }
    const fw::Json& root = parsed.value();
    if (!root.is_object()) {
        return frameError("帧必须是 JSON 对象");
    }

    auto type = readType(root);
    if (!type.ok()) {
        return type.error();
    }
    auto seq = readUint(root, "seq", false);
    if (!seq.ok()) {
        return seq.error();
    }

    GameFrame frame;
    frame.type = type.value();
    frame.seq = seq.value();
    frame.data = root.has("d") ? root.at("d") : fw::Json(nullptr);
    return frame;
}

fw::Result<UdpFrame> decodeUdpFrame(std::string_view text) {
    auto parsed = fw::Json::parse(text);
    if (!parsed.ok()) {
        return parsed.error();
    }
    const fw::Json& root = parsed.value();
    if (!root.is_object()) {
        return frameError("帧必须是 JSON 对象");
    }

    auto type = readType(root);
    if (!type.ok()) {
        return type.error();
    }
    auto seq = readUint(root, "seq", false);
    if (!seq.ok()) {
        return seq.error();
    }
    auto tick = readUint(root, "tick", true);
    if (!tick.ok()) {
        return tick.error();
    }
    auto ack = readUint(root, "ack", true);
    if (!ack.ok()) {
        return ack.error();
    }

    UdpFrame frame;
    frame.type = type.value();
    frame.seq = seq.value();
    frame.tick = tick.value();
    frame.ack = ack.value();
    frame.data = root.has("d") ? root.at("d") : fw::Json(nullptr);
    return frame;
}

fw::Result<void> validateFramePayload(MessageType type, const fw::Json& data) {
    return validateMessagePayload(type, data);
}

} // namespace game::protocol
