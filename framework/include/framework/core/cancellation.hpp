#pragma once

// 协作式取消令牌（FRAMEWORK.md 4.5 超时与取消）。
//   * 调用方持有令牌并在任意线程触发 cancel()；
//   * 取消只在"请求送达服务端之前"生效（阶段边界，4.5 第 9 条）：
//       - 排队阶段（ApiClient 线程池队列中）：短路返回，请求不出门；
//       - 发送前阶段（连接 + 发送请求帧）：注册 on_cancel 回调
//         （shutdown socket / CancelIoEx）唤醒阻塞 I/O，请求未送达，中断安全；
//       - 请求送达后：取消无效——服务端可能已在处理，等待响应或超时。
//         传输实现必须在 send 完成后注销回调（CancelRegistration::reset）。
//   * 取消不抢占业务代码——这是协作式模型的边界，长任务应自行检查令牌。
//
// 令牌以值语义拷贝（内部共享状态），CallContext / 异步任务捕获副本后，
// 任何一方触发 cancel() 全体可见，生命周期由 shared_ptr 保证。
//
// 回调注册是 RAII 的：send 等实现用 CancelRegistration 在退出作用域时
// 自动注销，保证栈上对象（如 GuardedSocket）不会被滞留的回调悬空引用。

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace fw {

class CancellationToken {
public:
    using Callback = std::function<void()>;

    CancellationToken() : state_(std::make_shared<State>()) {}

    // 触发取消：幂等。已注册的中断回调会在触发线程上执行（锁外），避免死锁。
    void cancel() {
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            if (state_->cancelled.exchange(true, std::memory_order_acq_rel)) return;
        }
        for (auto& entry : take_callbacks()) entry.callback();
    }

    bool is_cancelled() const noexcept {
        return state_->cancelled.load(std::memory_order_acquire);
    }

    // 注册中断回调（如唤醒阻塞 I/O），返回注册 id（0 表示未注册）。
    // 若令牌已取消则立即执行一次回调并返回 0。
    std::uint64_t on_cancel(Callback callback) {
        if (!callback) return 0;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            if (!state_->cancelled.load(std::memory_order_acquire)) {
                const auto id = ++state_->next_id;
                state_->callbacks.push_back(Entry{id, std::move(callback)});
                return id;
            }
        }
        callback();
        return 0;
    }

    // 注销回调（id 为 0 时无操作）。RAII 包装见 CancelRegistration。
    void remove_callback(std::uint64_t id) {
        if (id == 0) return;
        std::lock_guard<std::mutex> lock(state_->mutex);
        for (auto it = state_->callbacks.begin(); it != state_->callbacks.end(); ++it) {
            if (it->id == id) {
                state_->callbacks.erase(it);
                return;
            }
        }
    }

private:
    struct Entry {
        std::uint64_t id;
        Callback callback;
    };

    struct State {
        std::mutex mutex;
        std::atomic<bool> cancelled{false};
        std::uint64_t next_id{0};
        std::vector<Entry> callbacks;
    };

    std::vector<Entry> take_callbacks() {
        std::lock_guard<std::mutex> lock(state_->mutex);
        return std::move(state_->callbacks);
    }

    std::shared_ptr<State> state_;
};

// 令牌句柄类型：CallContext 与异步任务通过 shared_ptr 捕获。
using CancelToken = std::shared_ptr<CancellationToken>;

// RAII 回调注册：析构自动从令牌注销，杜绝栈上对象被滞留回调悬空引用。
class CancelRegistration {
public:
    CancelRegistration() = default;
    CancelRegistration(CancelToken token, std::uint64_t id)
        : token_(std::move(token)), id_(id) {}

    ~CancelRegistration() { reset(); }

    CancelRegistration(const CancelRegistration&) = delete;
    CancelRegistration& operator=(const CancelRegistration&) = delete;

    CancelRegistration(CancelRegistration&& other) noexcept
        : token_(std::move(other.token_)), id_(other.id_) {
        other.id_ = 0;
    }

    CancelRegistration& operator=(CancelRegistration&& other) noexcept {
        if (this != &other) {
            reset();
            token_ = std::move(other.token_);
            id_ = other.id_;
            other.id_ = 0;
        }
        return *this;
    }

    void reset() {
        if (token_ && id_ != 0) token_->remove_callback(id_);
        token_.reset();
        id_ = 0;
    }

private:
    CancelToken token_;
    std::uint64_t id_{0};
};

} // namespace fw
