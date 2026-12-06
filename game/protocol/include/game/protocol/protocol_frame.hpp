#pragma once

// 协议帧编解码。
//
// 帧格式（方案 5「帧格式」）：
//   TCP: {"t":"<消息类型>","seq":N,"d":{...}}
//   UDP: {"t":"<消息类型>","seq":N,"tick":T,"ack":A,"d":{...}}
// seq = 0 表示服务端主动推送帧；seq > 0 表示请求帧，响应回显同一 seq。
//
// 协议版本不在每帧里重复携带（浪费带宽），而是在握手阶段交换：
// SessionHello / SessionHelloOk 载荷中带 major/minor，
// 服务端据此判断是否兼容，不兼容直接回 SessionError 并断开。
//
// 本层只依赖 framework 的纯数据组件（Json / Result），不依赖网络层与 IO，
// 因此服务端与客户端可以共用同一份定义（方案 2.2 契约测试的前提）。

#include <cstdint>
#include <string>
#include <string_view>

#include "framework/core/result.hpp"
#include "framework/serial/json.hpp"
#include "game/protocol/message_schema.hpp"
#include "game/protocol/message_type.hpp"
#include "game/protocol/protocol_version.hpp"

namespace game::protocol {

// TCP 可靠通道帧。
struct GameFrame {
    MessageType type{MessageType::SessionHello};
    std::uint64_t seq{0};
    fw::Json data{nullptr};
};

// UDP 实时通道帧：额外携带逻辑帧号与已确认的帧号，用于乱序与丢包检测。
struct UdpFrame {
    MessageType type{MessageType::MoveUpdate};
    std::uint64_t seq{0};
    std::uint64_t tick{0};
    std::uint64_t ack{0};
    fw::Json data{nullptr};
};

// 编码为 JSON 文本。data 为 null 时编码为空对象。
std::string encodeGameFrame(const GameFrame& frame);
std::string encodeUdpFrame(const UdpFrame& frame);

// 解析帧。只校验信封结构（类型名已知、字段类型正确），
// 业务字段的取值校验由 validateFramePayload 完成。
// 未知消息类型、缺字段、字段类型错误一律返回 ProtocolError。
fw::Result<GameFrame> decodeGameFrame(std::string_view text);
fw::Result<UdpFrame> decodeUdpFrame(std::string_view text);

// 按 schema 校验载荷字段。失败时 error 指出具体字段与原因。
fw::Result<void> validateFramePayload(MessageType type, const fw::Json& data);

} // namespace game::protocol
