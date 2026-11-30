#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "framework/core/cancellation.hpp"
#include "framework/core/result.hpp"
#include "framework/net/message.hpp"

namespace fw {

// ============ 调用上下文：超时 + 取消（FRAMEWORK.md 4.5） ============
// 一次客户端调用的执行约束，由 SDK 入口逐层透传给传输实现。实现契约：
//   * timeout 非零：从进入 send 到返回的总耗时不得超过它（任务未在规定
//     时间内完成即超时），返回 ErrorCode::Timeout；错误消息必须区分
//     "请求未送达（可安全重试）"与"已送达（结果未知，勿盲目重试）"。
//   * cancel 的生效窗口止于请求送达（阶段边界，4.5 第 9 条）：
//       - 送达前（排队/连接/发送）：尽快唤醒阻塞 I/O，返回 Cancelled，
//         不得等待自然超时；
//       - 送达后：取消无效，调用继续等待响应或超时——服务端可能已在
//         处理，业务级停止走 4.6 的业务取消协议。
//   * 两个字段均可缺省：缺省 = 不限时、不可取消（协作式模型，
//     传输实现不为未声明的调用支付任何额外开销）。
struct CallContext {
    std::chrono::milliseconds timeout{0};   // 0 = 不限时
    CancelToken cancel;                     // 空 = 不可取消
};

// ============ 客户端传输抽象 ============
// 唯一职责：把 Request 送到服务端，拿回 Response。
// SDK 只依赖这个接口，换通信方式时 SDK 与业务代码一行不改。
class IClientTransport {
public:
    virtual ~IClientTransport() = default;

    // 事件驱动异步入口（2.7 并发模型标准）：提交后立即返回，I/O 由共享
    // ClientReactor 完成；on_done 在 reactor 线程执行，只做轻量解析。
    // 默认实现保持兼容：同步 send + 回调（进程内/stdio 传输无网络 fd）。
    using Done = std::function<void(Result<Response>)>;
    virtual void send_async(const Request& request, const CallContext& ctx,
                            Done on_done) {
        on_done(send(request, ctx));
    }

    // 实现必须遵守 CallContext 的超时/取消契约（见上）。
    virtual Result<Response> send(const Request& request, const CallContext& ctx) = 0;

    // 兼容便捷重载：无约束调用（不限时、不可取消）。
    Result<Response> send(const Request& request) { return send(request, CallContext{}); }

    virtual std::string scheme() const = 0;
    virtual std::string endpoint() const = 0;
};

// ============ 服务端传输抽象 ============
using RequestHandler = std::function<Response(const Request&)>;

// start() 非阻塞：内部起监听线程，调用方立即返回。
class IServerTransport {
public:
    virtual ~IServerTransport() = default;

    virtual bool start(std::string* error) = 0;
    virtual void stop() = 0;
    virtual std::string scheme() const = 0;
    virtual std::string endpoint() const = 0;
};

// ============ 端点 ============
// 统一寻址格式：scheme://address
//   http://127.0.0.1:8080     HTTP
//   tcp://127.0.0.1:9090      TCP 裸连接（长度前缀 JSON 帧）
//   pipe://product-method     命名管道（Windows）/ Unix domain socket（POSIX）
//   memory://main             进程内直连（无网络）
struct Endpoint {
    std::string scheme;
    std::string host;
    std::uint16_t port{0};
    std::string name;
    std::string raw;
};

Result<Endpoint> parse_endpoint(std::string_view uri);

// ============ 传输工厂 ============
// 新增通信方式：实现一个传输类 + 在工厂注册 scheme，其他地方不动。
Result<std::unique_ptr<IClientTransport>> make_client_transport(std::string_view uri);
Result<std::unique_ptr<IServerTransport>> make_server_transport(std::string_view uri,
                                                               RequestHandler handler);

// ============ 服务端装配器 ============
// 一个业务 handler 可同时挂在多种传输上（HTTP + TCP + 管道并行监听）。
class Server {
public:
    explicit Server(RequestHandler handler);
    ~Server();

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    // 添加并启动一个传输端点；失败时写入 error 并返回 false。
    bool listen(std::string_view uri, std::string* error);
    void stop();

    // 阻塞直到 stop() 被调用（服务端主循环）。
    void wait();

    std::size_t transport_count() const noexcept { return transports_.size(); }

private:
    RequestHandler handler_;
    std::vector<std::unique_ptr<IServerTransport>> transports_;
    std::mutex mutex_;
    std::atomic<bool> stopped_{false};
};

} // namespace fw
