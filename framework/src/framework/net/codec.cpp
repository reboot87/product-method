#include "framework/net/codec.hpp"

#include <limits>

#include "framework/serial/json.hpp"

namespace fw {
namespace {

constexpr std::uint32_t kMaxFrameSize = 16u * 1024u * 1024u;

void append_u32(std::string& out, std::uint32_t value) {
    out.push_back(static_cast<char>((value >> 24) & 0xFF));
    out.push_back(static_cast<char>((value >> 16) & 0xFF));
    out.push_back(static_cast<char>((value >> 8) & 0xFF));
    out.push_back(static_cast<char>(value & 0xFF));
}

Json headers_to_json(const std::map<std::string, std::string>& headers) {
    Json obj = Json::Object{};
    for (const auto& [key, value] : headers) {
        obj[key] = value;
    }
    return obj;
}

void json_to_headers(const Json& json, std::map<std::string, std::string>& headers) {
    if (!json.is_object()) return;
    for (const auto& [key, value] : json.as_object()) {
        headers[key] = value.as_string();
    }
}

} // namespace

std::uint32_t LengthPrefixedJsonCodec::payload_length(std::string_view frame_header) {
    if (frame_header.size() < 4) return 0;
    return (static_cast<std::uint32_t>(static_cast<unsigned char>(frame_header[0])) << 24) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(frame_header[1])) << 16) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(frame_header[2])) << 8) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(frame_header[3])));
}

std::string LengthPrefixedJsonCodec::frame(std::string_view payload) {
    std::string out;
    out.reserve(4 + payload.size());
    append_u32(out, static_cast<std::uint32_t>(payload.size()));
    out.append(payload.data(), payload.size());
    return out;
}

LengthPrefixedJsonCodec::FrameResult LengthPrefixedJsonCodec::take_frame(std::string& buffer) {
    if (buffer.size() < 4) return {};

    const auto length = payload_length(buffer);
    if (length > kMaxFrameSize) {
        buffer.clear();
        return {true, {}, "帧长度超过 16MB 上限"};
    }
    if (buffer.size() < 4 + static_cast<std::size_t>(length)) return {};

    FrameResult result;
    result.complete = true;
    result.payload = buffer.substr(4, length);
    buffer.erase(0, 4 + static_cast<std::size_t>(length));
    return result;
}

std::string LengthPrefixedJsonCodec::encode_request(const Request& request) const {
    Json obj;
    obj["method"] = request.method;
    obj["path"] = request.path;
    obj["headers"] = headers_to_json(request.headers);
    obj["body"] = request.body;
    return frame(obj.dump());
}

Result<Request> LengthPrefixedJsonCodec::decode_request(std::string_view bytes) const {
    std::string buffer(bytes);
    const auto frame = take_frame(buffer);
    if (!frame.complete) {
        return make_error(ErrorCode::ProtocolError,
                          "请求帧不完整: " + (frame.error.empty() ? "数据不足" : frame.error));
    }
    auto parsed = Json::parse(frame.payload);
    if (!parsed.ok()) {
        return make_error(ErrorCode::ProtocolError,
                          "请求帧不是合法 JSON: " + parsed.error().message);
    }
    const auto& json = parsed.value();
    if (!json.is_object() || !json.has("method") || !json.has("path")) {
        return make_error(ErrorCode::ProtocolError, "请求帧缺少 method/path 字段");
    }

    Request request;
    request.method = json.at("method").as_string();
    request.path = json.at("path").as_string();
    request.body = json.at("body").as_string();
    if (json.has("headers")) {
        json_to_headers(json.at("headers"), request.headers);
    }
    return request;
}

std::string LengthPrefixedJsonCodec::encode_response(const Response& response) const {
    Json obj;
    obj["status"] = response.status;
    obj["body"] = response.body;
    obj["headers"] = headers_to_json(response.headers);
    return frame(obj.dump());
}

Result<Response> LengthPrefixedJsonCodec::decode_response(std::string_view bytes) const {
    std::string buffer(bytes);
    const auto frame = take_frame(buffer);
    if (!frame.complete) {
        return make_error(ErrorCode::ProtocolError,
                          "响应帧不完整: " + (frame.error.empty() ? "数据不足" : frame.error));
    }
    auto parsed = Json::parse(frame.payload);
    if (!parsed.ok()) {
        return make_error(ErrorCode::ProtocolError,
                          "响应帧不是合法 JSON: " + parsed.error().message);
    }
    const auto& json = parsed.value();
    if (!json.is_object() || !json.has("status") || !json.has("body")) {
        return make_error(ErrorCode::ProtocolError, "响应帧缺少 status/body 字段");
    }

    Response response;
    response.status = json.at("status").as_int(500);
    response.body = json.at("body").as_string();
    if (json.has("headers")) {
        json_to_headers(json.at("headers"), response.headers);
    }
    return response;
}

} // namespace fw
