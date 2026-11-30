#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "framework/core/result.hpp"
#include "framework/net/message.hpp"

namespace fw {

// 消息编解码器：内存消息 <-> 字节流。
// 传输层只负责"搬运字节"，格式由 codec 决定。
// 同一 codec 可被多种传输复用（TCP、命名管道、共享内存……）。
class IMessageCodec {
public:
    virtual ~IMessageCodec() = default;

    virtual std::string encode_request(const Request& request) const = 0;
    virtual Result<Request> decode_request(std::string_view bytes) const = 0;
    virtual std::string encode_response(const Response& response) const = 0;
    virtual Result<Response> decode_response(std::string_view bytes) const = 0;
};

// 长度前缀 + JSON 帧：[4 字节大端长度][JSON UTF-8 载荷]
// 天然解决 TCP/管道流式粘包问题，被 TCP 与命名管道传输共用。
class LengthPrefixedJsonCodec final : public IMessageCodec {
public:
    std::string encode_request(const Request& request) const override;
    Result<Request> decode_request(std::string_view bytes) const override;
    std::string encode_response(const Response& response) const override;
    Result<Response> decode_response(std::string_view bytes) const override;

    // 流式读取辅助：构造一帧
    static std::string frame(std::string_view payload);

    // 读取 4 字节帧头中声明的载荷长度
    static std::uint32_t payload_length(std::string_view frame_header);

    struct FrameResult {
        bool complete{false};
        std::string payload;
        std::string error;  // complete=true 且 error 非空 => 协议错误（帧超限）
    };

    // 从 buffer 头部取一帧；complete=false 表示数据还没到齐，不是错误。
    // 成功时会从 buffer 中移除已消费的字节。
    static FrameResult take_frame(std::string& buffer);
};

} // namespace fw
