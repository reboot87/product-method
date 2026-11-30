#include "framework/core/worker_pool.hpp"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <thread>

namespace fw {

WorkerPool::WorkerPool(std::size_t workers) {
    if (workers == 0) {
        const auto hw = std::thread::hardware_concurrency();
        workers = std::max<std::size_t>(2, hw == 0 ? 2 : hw);
    }
    workers_.reserve(workers);
    for (std::size_t i = 0; i < workers; ++i) {
        workers_.emplace_back([this]() { worker_loop(); });
    }
}

void WorkerPool::worker_loop() {
    for (;;) {
        std::unique_ptr<TaskBase> task;
        bool has_task = false;
        {
            std::lock_guard<SpinLock> lock(queue_lock_);
            if (!queue_.empty()) {
                task = std::move(queue_.front());
                queue_.erase(queue_.begin());
                ++active_;
                has_task = true;
            } else if (stopped_) {
                exited_.fetch_add(1, std::memory_order_release);
                return;
            }
        }
        if (!has_task) {
            // 空转小睡后重查：任务收取与停机收敛都不依赖任何同步原语的
            // 唤醒可靠性（见 worker_pool.hpp 契约 a/b 两条实测证据）。
            fw::detail::sleep_ms(2);
            continue;
        }
        try {
            task->execute();
        } catch (...) {
        }
        task.reset();
        std::lock_guard<SpinLock> lock(queue_lock_);
        --active_;
    }
}

std::size_t WorkerPool::pending() const noexcept {
    std::lock_guard<SpinLock> lock(queue_lock_);
    return queue_.size() + active_;
}

void WorkerPool::shutdown() noexcept {
    {
        std::lock_guard<SpinLock> lock(queue_lock_);
        if (stopped_) return;
        stopped_ = true;
    }
    while (exited_.load(std::memory_order_acquire) < workers_.size()) {
        fw::detail::sleep_ms(2);
    }
    for (auto& worker : workers_) {
        if (worker.joinable()) worker.join();
    }
    workers_.clear();
    std::lock_guard<SpinLock> lock(queue_lock_);
    queue_.clear();
}

} // namespace fw
