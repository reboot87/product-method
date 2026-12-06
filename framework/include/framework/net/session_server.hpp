#pragma once

// 服务端会话层（游戏/实时推送场景）。
//
// 与 session.hpp（客户端会话）并列，互不替代：
//   * ISession：客户端视角，connect 后双向收发；
//   * IServerSession：服务端视角，accept 后管理多条连接并主动推送。
//
// 与 transport.hpp 的 IServerTransport 的区别：
//   * IServerTransport 是严格请求-响应（一次 Request 对应一个 Response），
//     无法表达「服务端主动广播」；
//   * IServerSession 支持服务端主动推送，是游戏广播通道的基础。
//
// 线程契约：
//   * listen/close 任意线程可调用；
//   * on_message 在会话的 I/O 线程执行，只做轻量分发，禁止阻塞；
//   * send 线程安全（内部加锁入队，由 I/O 线程写出）；
//   * close 幂等，保证在途回调停止后返回（join I/O 线程）。
//
// 生命周期：
//   * 服务端为每条连接创建一个 IServerSession（由工厂回调创建）；
//   * 连接断开时销毁对应会话对象，调用方在 on_disconnect 中回收业务状态。

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "framework/core/result.hpp"
#include "framework/net/session.hpp"
#include "framework/serial/json.hpp"

namespace fw {

struct ServerSessionConfig {
    std::chrono::milliseconds heartbeat_interval{5000};  // 0 = 禁用心跳
    std::chrono::milliseconds heartbeat_timeout{15000};  // 超过则判失联
    std::size_t max_frame_bytes{1u << 20};               // 单帧上限 1 MiB
    std::size_t max_connections{1024};                   // 连接数上限
    std::size_t listen_backlog{128};
};

// 服务端侧的单条连接会话。
class IServerSession {
public:
    // 消息到达回调（在 I/O 线程执行，只做轻量分发）。
    using MessageHandler = std::function<void(IServerSession&, const SessionMessage&)>;
    // 连接关闭回调（在 I/O 线程执行，会话即将销毁）。
    using DisconnectHandler = std::function<void(IServerSession&, std::string reason)>;

    virtual ~IServerSession() = default;

    // 发送一帧（非阻塞入队，由 I/O 线程写出）。已关闭返回错误。
    virtual Result<void> send(SessionMessage message) = 0;

    // 幂等关闭：唤醒 I/O 线程、回收、join。
    virtual void close() = 0;

    virtual bool connected() const noexcept = 0;

    // 连接标识：服务端自行分配，用于日志与审计关联。
    virtual std::uint64_t id() const noexcept = 0;

    // 对端地址（用于审计与 IP 级速率限制）。
    virtual std::string peer_address() const = 0;
};

// 服务端监听器。
class IServerSessionListener {
public:
    // 新连接建立时创建会话对象。返回 nullptr 表示拒绝该连接（例如已达上限）。
    using SessionFactory = std::function<std::unique_ptr<IServerSession>()>;
    // 新连接建立回调（在 accept 线程执行）。
    // 会话以共享所有权交付：监听器持有引用以保证 stop() 能统一关闭，
    // 业务侧持有引用以便随时主动推送。任一方释放都不影响另一方。
    using AcceptHandler = std::function<void(std::shared_ptr<IServerSession>)>;
    using ErrorHandler = std::function<void(std::string reason)>;
    // 消息到达回调（在会话 I/O 线程执行，只做轻量分发）。
    using MessageHandler = std::function<void(IServerSession&, const SessionMessage&)>;
    // 连接关闭回调（在会话 I/O 线程执行，会话即将销毁）。
    using DisconnectHandler = std::function<void(IServerSession&, std::string reason)>;

    virtual ~IServerSessionListener() = default;

    // 开始监听。非阻塞：只创建监听 socket，不启动线程。
    // 失败返回错误。
    virtual Result<void> listen(std::string_view endpoint, SessionFactory factory,
                                AcceptHandler on_accept, MessageHandler on_message,
                                DisconnectHandler on_disconnect, ErrorHandler on_error) = 0;

    // 接受待处理连接（非阻塞）。
    //
    // 由调用方的主循环定期驱动，而不是内部起 accept 线程：
    //   * 逻辑帧单线程是方案 6.1 的硬性要求，独立 accept 线程会引入
    //     额外的时序不确定性；
    //   * 避免跨线程 join 的可靠性问题（部分平台 join 已退出的线程会失败）。
    // 返回本次接受的连接数。
    virtual std::size_t poll_accept() = 0;

    // 幂等停止：停止 accept、关闭全部连接。
    virtual void stop() = 0;

    virtual std::string endpoint() const = 0;

    // 当前连接数。
    virtual std::size_t connection_count() const noexcept = 0;
};

// 创建 TCP 服务端会话监听器。
std::unique_ptr<IServerSessionListener> make_tcp_server_session_listener(
    const ServerSessionConfig& config = {});

} // namespace fw
