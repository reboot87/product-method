#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "framework/core/result.hpp"
#include "framework/net/envelope.hpp"
#include "framework/net/transport.hpp"
#include "framework/sdk/pending.hpp"

namespace fw {

// 通用 API SDK：任何产品的客户端都复用这套请求-解包-错误映射逻辑。
// 只依赖 IClientTransport —— 传输与字节格式对本层完全透明（FRAMEWORK.md 2.2）。
//
// 调用模式（FRAMEWORK.md 2.5 / 4.5）：
//   同步        call / get / post / del           —— 阻塞至返回 Result
//   异步(Pending) call_async / get_async / ...    —— 提交共享 reactor，返回 fw::Pending<T>
//   异步(回调)   call_with                        —— 完成后在 reactor 线程回调
// 三种形态共享同一条请求-解包-错误映射管线，语义完全一致。
// Pending<T> 取代 std::future 是本平台契约（winpthread 条件变量竞态，见 2.7）。
//
// 每个入口都接受 CallContext（超时 + 取消令牌），缺省 = 不限时、不可取消：
//   client.call("GET", "/tasks", {}, {.timeout = std::chrono::seconds(3)});
//   auto token = std::make_shared<fw::CancellationToken>();
//   auto pending = client.call_async("GET", "/tasks", {}, {.cancel = token});
//   token->cancel();   // 唤醒阻塞 I/O，take() 很快给出 Cancelled 结果
class ApiClient {
public:
    ApiClient(std::unique_ptr<IClientTransport> transport, std::string token);

    // 兼容构造：默认走 HTTP 传输
    ApiClient(std::string host, std::uint16_t port, std::string token);

    // 从端点 URI 创建（scheme 决定传输方式）
    static Result<std::unique_ptr<ApiClient>> from_endpoint(std::string_view uri,
                                                            std::string token);

    // ============ 同步 ============
    Result<ApiEnvelope> call(std::string_view method, std::string_view path,
                             const Json& body = Json(nullptr),
                             const CallContext& ctx = {});

    Result<Json> get(std::string_view path, const CallContext& ctx = {});
    Result<Json> post(std::string_view path, const Json& body,
                      const CallContext& ctx = {});
    Result<Json> del(std::string_view path, const CallContext& ctx = {});

    // ============ 异步：Pending ============
    // 请求提交到共享 ClientReactor 后立即返回；结果由 reactor 完成线程
    // 写入 Pending，调用方在任意线程 take（本平台契约：不用 std::future——
    // 其等待落在 winpthread 条件变量上，见 pending.hpp / worker_pool.hpp）。
    // 异步请求持有传输的共享拷贝，本对象析构不影响在途请求完成。
    // ctx.cancel 只在请求送达前生效，reactor tick 以 50ms 粒度完成 Cancelled。
    Pending<Result<ApiEnvelope>> call_async(std::string_view method,
                                            std::string_view path,
                                            const Json& body = Json(nullptr),
                                            const CallContext& ctx = {});
    Pending<Result<Json>> get_async(std::string_view path, const CallContext& ctx = {});
    Pending<Result<Json>> post_async(std::string_view path, const Json& body,
                                     const CallContext& ctx = {});
    Pending<Result<Json>> del_async(std::string_view path, const CallContext& ctx = {});

    // ============ 异步：回调 ============
    // 完成后在共享 ClientReactor 线程执行回调（受 4.4 线程安全契约约束；
    // 回调中不得阻塞等待其他异步任务，也不得执行耗时业务）。
    using EnvelopeCallback = std::function<void(Result<ApiEnvelope>)>;
    void call_with(std::string_view method, std::string_view path,
                   const Json& body, const CallContext& ctx, EnvelopeCallback on_done);
    // 兼容便捷重载：无约束调用
    void call_with(std::string_view method, std::string_view path,
                   const Json& body, EnvelopeCallback on_done);

    // 连接参数访问，便于客户端打印/日志
    const std::string& endpoint() const noexcept { return endpoint_; }

private:
    // 构造一条与调用模式无关的完整请求
    Request build_request(std::string_view method, std::string_view path,
                          const Json& body) const;
    // 共享管线：发送 → 解析信封。同步/异步路径都调它。
    static Result<ApiEnvelope> run(const std::shared_ptr<IClientTransport>& transport,
                                   const Request& request, const CallContext& ctx);
    // JSON 便捷异步的单任务管线（get_async/post_async/del_async 复用）
    Pending<Result<Json>> json_task(std::string_view method,
                                    std::string_view path, const Json& body,
                                    const CallContext& ctx);

    std::shared_ptr<IClientTransport> transport_;  // 共享持有：异步请求可安全捕获
    std::string token_;
    std::string endpoint_;
    // 无异步线程池：I/O 全部由传输的共享 ClientReactor 完成（2.7）。
};

} // namespace fw
