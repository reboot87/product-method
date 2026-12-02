#include "framework/core/worker_pool.hpp"

#include <algorithm>

namespace fw {

WorkerPool::WorkerPool(std::size_t workers) {
    if (workers == 0) {
        const auto hw = fw::detail::hardware_concurrency();
        workers = std::max<std::size_t>(2, hw == 0 ? 2 : hw);
    }
    workers_.reserve(workers);
    try {
        for (std::size_t i = 0; i < workers; ++i) {
            workers_.emplace_back([this]() { worker_loop(); });
        }
    } catch (...) {
        // 已启动的线程处于 joinable 状态；若直接栈展开，它们的析构会
        // std::terminate。先停机收拢，再把原始异常抛给调用方。
        shutdown();
        throw;
    }
}

void WorkerPool::worker_loop() {
    for (;;) {
        std::unique_ptr<TaskBase> task;
        bool has_task = false;
        {
            std::lock_guard<fw::detail::NativeMutex> lock(queue_mutex_);
            // 阻塞等待：任务到达或停机即被唤醒，无轮询空转。
            // while 处理虚假唤醒与"被唤醒时队列已被取空"的竞态。
            while (queue_.empty() && !stopped_) {
                queue_cond_.wait(queue_mutex_);
            }
            if (!queue_.empty()) {
                task = std::move(queue_.front());
                queue_.erase(queue_.begin());
                ++active_;
                has_task = true;
            }
            // 否则：队列已空且已停机 → 退出（锁随作用域释放）
        }
        if (!has_task) return;

        try {
            task->execute();
        } catch (...) {
            // 任务异常不允许杀死 worker：异常逃出线程入口会触发
            // std::terminate（进程随任何一个业务任务的抛出而死亡），
            // 且 --active_ 被跳过导致 pending 账目泄漏。框架任务契约
            // 为 noexcept，此处兜底吞掉并继续服务队列。
        }
        task.reset();
        std::lock_guard<fw::detail::NativeMutex> lock(queue_mutex_);
        --active_;
    }
}

std::size_t WorkerPool::pending() const noexcept {
    std::lock_guard<fw::detail::NativeMutex> lock(queue_mutex_);
    return queue_.size() + active_;
}

void WorkerPool::shutdown() noexcept {
    {
        std::lock_guard<fw::detail::NativeMutex> lock(queue_mutex_);
        if (stopped_) return;
        stopped_ = true;
    }
    // 阻塞唤醒语义下 notify 即可靠：worker 查见 stopped_ 且队列排空后
    // 退出，join 必然完成（原生原语无 winpthread 竞态，无需确认协议）。
    queue_cond_.notify_all();
    for (auto& worker : workers_) {
        if (worker.joinable()) worker.join();
    }
    workers_.clear();
    std::lock_guard<fw::detail::NativeMutex> lock(queue_mutex_);
    queue_.clear();
}

} // namespace fw
