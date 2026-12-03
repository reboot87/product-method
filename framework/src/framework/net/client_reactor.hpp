#pragma once

// ============ 事件驱动客户端 reactor（FRAMEWORK.md 2.7 并发模型标准） ============
//
// 与服务端 ServerReactor 同构：Windows IOCP / POSIX epoll，一个 reactor
// 线程管理该传输的全部在途请求；每次请求独占一条连接，响应帧收齐即关闭。
//
//   * 连接、发送、接收全部由 reactor 的事件完成驱动；
//   * 调用线程（同步接口）或 reactor 完成线程（异步接口）只做编码/解码，
//     不承担任何 I/O 等待；
//   * deadline 与取消在 reactor tick 中统一判定，取消只在"请求送达前"
//     生效（4.5 第 9 条阶段边界）；
//   * 完成回调 on_complete 在 reactor 线程执行，只做轻量解析与结果投递。
//
// 本头文件属于 src 内部实现细节，不对外暴露。

#include "reactor.hpp"
#include "socket_util.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>

#include "framework/core/cancellation.hpp"
#include "framework/core/result.hpp"
#include "framework/sdk/pending.hpp"

namespace fw::detail {

class ClientReactor;

// 一次客户端请求的描述。提交后由 reactor 独占其 I/O 生命周期；
// on_complete 保证恰好调用一次（完成/超时/取消/错误）。
struct ClientRequest {
    using Complete = std::function<void(Result<std::string>)>;

    std::uint64_t id{0};
    std::string host;                 // TCP / HTTP 目标主机
    std::uint16_t port{0};            // TCP / HTTP 目标端口
    std::string path;                 // 管道名（Windows）/ Unix socket 路径（POSIX）
    bool is_pipe{false};              // true = 命名管道 / Unix domain socket

    std::string wire;                 // 已编码的完整请求帧（线路字节）
    std::shared_ptr<IFrameExtractor> extractor;  // 响应帧提取器（长度前缀 / HTTP）
    SteadyTime deadline;
    CancelToken cancel;
    Complete on_complete;

    // 持有 reactor：传输析构后仍在途的请求可安全完成（2.5 生命周期规则）
    std::shared_ptr<void> reactor_keepalive;

    std::atomic<bool> delivered{false};  // 请求帧是否已完整写出（决定超时/取消语义）
    std::atomic<bool> done{false};       // 完成保证：CAS 后 on_complete 恰好一次

    // 连接状态。IOCP 有多个 worker，tick()/finish() 可能在另一个 worker
    // 上并发关闭句柄，因此 Windows 侧用 io_mutex 封住「取句柄 → 提交
    // overlapped I/O」与「摘句柄 → 关闭」两个窗口（与服务端 tx_mutex 同构）。
    // POSIX 侧只有单个 reactor 线程，无需额外同步。
#ifdef _WIN32
    std::atomic<HANDLE> handle{INVALID_HANDLE_VALUE};
    std::mutex io_mutex;
#else
    std::atomic<int> fd{-1};
#endif
    std::atomic<bool> connected{false};
    std::size_t sent{0};
    std::string rx_buf;
};

// 请求 id：IOCP 保留完成键 3/4，从 1000 起避开。两种后端共用。
inline std::uint64_t next_request_id() {
    static std::atomic<std::uint64_t> counter{999};
    return counter.fetch_add(1, std::memory_order_relaxed) + 1;
}

// 统一错误映射（FRAMEWORK.md 4.5/4.6）：超时区分送达与否，取消只在送达前生效。
inline Result<std::string> fail_client_result(const std::shared_ptr<ClientRequest>& req,
                                              const std::string& what) {
    if (req->done.load(std::memory_order_acquire)) {
        return make_error(ErrorCode::Internal, "请求已完成");
    }
    if (detail::expired(req->deadline)) {
        const bool delivered = req->delivered.load(std::memory_order_acquire);
        return make_error(ErrorCode::Timeout,
                          delivered ? what + "（超时：任务未在规定时间内完成，"
                                      "请求已送达服务端，结果未知，切勿盲目重试）"
                                    : what + "（超时：请求未送达服务端，可安全重试）");
    }
    if (req->cancel && req->cancel->is_cancelled() &&
        !req->delivered.load(std::memory_order_acquire)) {
        return make_error(ErrorCode::Cancelled, what + "（已取消，请求未送达服务端）");
    }
    return make_error(ErrorCode::NetworkError, what);
}

// 客户端网络后端契约。Native（IOCP/epoll）与 Asio（io_context）都实现它。
class IClientReactor {
public:
    virtual ~IClientReactor() = default;

    // 任意线程调用：入队后立即返回，I/O 由 reactor 线程完成。
    virtual void submit(std::shared_ptr<ClientRequest> request) = 0;

    // 幂等停机：唤醒线程 → 回收全部在途请求（以 NetworkError 完成）→ join。
    virtual void stop() = 0;
};

// 同步入口的内部包装：提交请求 → Pending 等待 reactor 完成。
// 调用线程不执行任何 I/O，只阻塞在结果信箱上（与异步路径同一条管线）。
Result<std::string> submit_and_wait(const std::shared_ptr<IClientReactor>& reactor,
                                    std::shared_ptr<ClientRequest> request);

// 每个传输实例持有一个 reactor（懒启动、析构停机），其全部请求共享。
// 线程数与请求数无关：这与服务端"连接 I/O 归 reactor"的契约一致。
// 传输析构时调用：先摘除 reactor 引用再停机，保证在途请求在调用线程收口，
// 同时打破 Reactor→Request→Reactor 的引用环。
inline void shutdown_client_reactor(std::mutex& mutex,
                                    std::shared_ptr<IClientReactor>& reactor) {
    std::shared_ptr<IClientReactor> local;
    {
        std::lock_guard<std::mutex> lock(mutex);
        local = std::move(reactor);
    }
    if (local) local->stop();
}

class ClientReactor final : public IClientReactor,
                            public std::enable_shared_from_this<ClientReactor> {
public:
    ClientReactor();
    ~ClientReactor() override;

    ClientReactor(const ClientReactor&) = delete;
    ClientReactor& operator=(const ClientReactor&) = delete;

    void submit(std::shared_ptr<ClientRequest> request) override;
    void stop() override;

private:
    std::unique_ptr<WsaGuard> wsa_;  // Winsock 生命周期（POSIX 为空操作）
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace fw::detail
