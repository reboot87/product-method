#pragma once

// 框架级固定线程池：所有传输的服务端并发与 SDK 异步任务都由它承载。
// 标准约束：
//   1. 固定线程数，绝不按连接动态增殖线程；
//   2. 无任何 detached 线程——shutdown() 可完整回收；
//   3. 任务队列可接纳 move-only 任务（promise、unique_ptr 等）；
//   4. 任务队列有 pending 计数，可观测背压；
//   5. 任务抛出异常不会杀死 worker 线程（异常在 worker_loop 内兜底，
//      框架任务契约本身为 noexcept，此处只是防线）。
//
// 并发实现决策（本平台契约，勿"优化"回去）：
//   队列保护与唤醒用平台原生同步原语（native_sync.hpp：Windows 下
//   kernel32 的 SRWLOCK + CONDITION_VARIABLE，POSIX 下 NPTL 的
//   pthread_mutex/pthread_cond），worker 空闲时阻塞等待、任务到达即
//   唤醒——不使用 std::condition_variable（MinGW 下落到 winpthread，
//   其 mutex/cond 存在全局锁竞态，gdb 多次取证等待者永久卡死在
//   pthread_mutex_lock / cleanup_wait），也不退回轮询。
//
//   历史决策链（2026-12-01，完整记录以免回退）：
//   a) SpinLock 曾用 std::atomic_flag，依赖 C++20 默认清零语义；
//      GCC 9 未实现导致锁初值未定义、全体 worker 卡死 → 改为显式
//      初始化的 std::atomic<bool>（见 spin_lock.hpp）。
//   b) 曾因担心阻塞唤醒触发 asio 偶发 RST 而退回 2ms 轮询池，实测
//      派发延迟 avg≈11ms（轮询相位量化），严重拖慢请求处理。
//   c) RST 根因已定位并根治：不是唤醒方式本身，而是 asio 服务端写完
//      响应后在仍有 pending 读的 socket 上直接 close_conn()，Windows
//      closesocket 触发 abortive close → 对端 WSAECONNRESET(10054)。
//      修复见 asio_server_reactor.cpp 的 shutdown_write()（先发 FIN，
//      保留读方向等客户端有序断开）。修复后同条件 A/B：轮询池与阻塞池
//      均 3200/3200 零失败；阻塞池派发延迟 avg≈5µs（较轮询快约 2000×）。
//   d) 结论：启用阻塞唤醒池。native_sync 原生原语与 winpthread 零关联，
//      停机由 notify_all + join 确定性收敛，无唤醒可靠性依赖。

#include <atomic>
#include <cstddef>
#include <memory>
#include <mutex>
#include <type_traits>
#include <utility>
#include <vector>

#include "framework/core/native_sync.hpp"
#include "framework/core/native_thread.hpp"

namespace fw {

class WorkerPool {
public:
    // workers == 0 时取硬件并发数（下限 2）。线程数可配置，便于压测标定。
    explicit WorkerPool(std::size_t workers = 0);
    ~WorkerPool() { shutdown(); }

    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;

    // 类型擦除的 move-only 任务：允许捕获 std::promise / unique_ptr 等不可拷贝对象
    struct TaskBase {
        virtual ~TaskBase() = default;
        virtual void execute() = 0;
    };

    // 提交一个任务。shutdown 之后再提交会直接丢弃（服务端此时不应再收新连接）。
    template <typename F>
    void submit(F&& task) {
        using TaskType = std::decay_t<F>;
        static_assert(std::is_invocable_v<TaskType&>, "task must be invocable");
        std::unique_ptr<TaskBase> erased =
            std::make_unique<TaskImpl<TaskType>>(std::forward<F>(task));
        {
            std::lock_guard<fw::detail::NativeMutex> lock(queue_mutex_);
            if (stopped_) return;  // 已停机：直接丢弃
            queue_.push_back(std::move(erased));
        }
        queue_cond_.notify_one();
    }

    // 排队中但尚未执行完的任务数。用于背压观测与测试。
    std::size_t pending() const noexcept;

    // 优雅停机：不再接受新任务，唤醒所有 worker 排空队列后 join。幂等。
    void shutdown() noexcept;

private:
    template <typename F>
    struct TaskImpl final : TaskBase {
        template <typename G>
        explicit TaskImpl(G&& fn) : fn_(std::forward<G>(fn)) {}
        void execute() override { fn_(); }
        F fn_;
    };

    void worker_loop();

    std::vector<fw::detail::NativeThread> workers_;
    std::vector<std::unique_ptr<TaskBase>> queue_;
    mutable fw::detail::NativeMutex queue_mutex_;
    fw::detail::NativeCond queue_cond_;
    std::size_t active_{0};       // 正在执行中的任务数（受 queue_mutex_ 保护）
    bool stopped_{false};         // 受 queue_mutex_ 保护
};

} // namespace fw
