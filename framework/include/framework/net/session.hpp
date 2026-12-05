#pragma once

// 长连接会话层（游戏/实时推送场景）。
//
// 与 transport.hpp 的请求-响应模型并列，不替换、不破坏现有 API：
//   * 请求-响应：一次 send 对应一次 Response（ApiClient 用）；
//   * 会话：连接一次，之后双向收发，服务端可主动推送（游戏广播用）。
//
// 帧格式复用 LengthPrefixedJsonCodec 的长度前缀分帧，payload 是 JSON：
//   {"t":"<消息类型>","seq":<uint64>,"d":<任意 JSON>}
// seq=0 表示推送帧；>0 表示请求/响应帧（响应回显同一 seq）。
//
// 线程契约：
//   * connect/send/close 任意线程可调用；
//   * on_push / on_close 在会话的 I/O 线程执行，只做轻量分发，禁止阻塞；
//   * close 幂等，且保证在途回调停止后返回（join I/O 线程）。

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "framework/core/result.hpp"
#include "framework/serial/json.hpp"

namespace fw {

struct SessionMessage {
    std::string type;
    std::uint64_t seq{0};
    Json data{nullptr};

    std::string to_json() const;
    static Result<SessionMessage> from_json(std::string_view text);
};

struct SessionConfig {
    std::chrono::milliseconds heartbeat_interval{5000};  // 0 = 禁用心跳
    std::chrono::milliseconds heartbeat_timeout{15000};  // 超过则判失联
    std::size_t max_frame_bytes{1u << 20};               // 单帧上限 1 MiB
};

// 客户端会话：连接一次，持续双向收发。
class ISession {
public:
    using PushHandler = std::function<void(SessionMessage)>;
    using CloseHandler = std::function<void(std::string reason)>;

    virtual ~ISession() = default;

    // 连接并启动 I/O 线程。失败返回错误，不启动线程。
    virtual Result<void> connect(std::string_view endpoint, PushHandler on_push,
                                 CloseHandler on_close) = 0;

    // 发送一帧（非阻塞入队，由 I/O 线程写出）。未连接返回错误。
    virtual Result<void> send(SessionMessage message) = 0;

    // 幂等关闭：唤醒 I/O 线程、回收、join。
    virtual void close() = 0;

    virtual bool connected() const noexcept = 0;
};

std::unique_ptr<ISession> make_tcp_session(SessionConfig config = {});

} // namespace fw
