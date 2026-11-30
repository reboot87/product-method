#pragma once

// 框架级固定线程池：所有传输的服务端并发与 SDK 异步任务都由它承载。
// 标准约束：
//   1. 固定线程数，绝不按连接动态增殖线程；
//   2. 无任何 detached 线程——stop() 可完整回收；
//   3. 任务队列可接纳 move-only 任务（promise、unique_ptr 等）；
//   4. 任务队列有 pending 计数，可观测背压；
//   5. 任务抛出异常不会杀死 worker 线程（异常在 worker_loop 内兜底，
//      框架任务契约本身为 noexcept，此处只是防线）。
//
// 并发实现决策（本平台契约，勿"优化"回去）：
//   队列保护用自旋锁（std::atomic<bool> 显式初始化，纯原子指令），工作
//   线程以 2ms 轮询收取任务——不使用 std::condition_variable，也不在
//   notify 上建立任何正确性依赖。原因有二，均有实测证据：
//   a) MinGW-w64 winpthread 的 mutex/条件变量存在全局锁竞态——高频
//      notify × timedwait 交叉下，等待者永久卡死在 pthread_mutex_lock /
//      cleanup_wait（gdb 取证，见 native_thread.hpp 说明）；
//   b) 2026-12 实机验证：改用平台原生阻塞唤醒（native_sync.hpp 的
//      SRWLOCK/CONDITION_VARIABLE + NPTL pthread_cond，绕开 winpthread）
//      后，服务端任务派发从"最多 2ms 量化"变为"微秒级即时"，触发 asio
//      服务端/客户端交互中一个尚未定位的 RST 缺陷——A/B 压测证据：同一
//      份其余代码，轮询池 10/10 全过，阻塞池 2/12~4/12 通过，客户端报
//      "对端关闭"（WSAECONNRESET），且服务端各异常路径日志均无痕迹。
//      在该缺陷根治之前，阻塞唤醒版本（备份于本次验证记录）不得启用。
//   唤醒延迟上限 = 轮询周期 2ms；停机与任务收取以确定性轮询收敛。

#include <atomic>
#include <cstddef>
#include <memory>
#include <mutex>
#include <type_traits>
#include <utility>
#include <vector>

#include "framework/core/sleep.hpp"
#include "framework/core/native_thread.hpp"
#include "framework/core/spin_lock.hpp"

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
        static_assert(std::is_invocable_v<F>, "task must be invocable");
        std::unique_ptr<TaskBase> erased =
            std::make_unique<TaskImpl<std::decay_t<F>>>(std::forward<F>(task));
        std::lock_guard<SpinLock> lock(queue_lock_);
        if (stopped_) return;  // 已停机：直接丢弃
        queue_.push_back(std::move(erased));
    }

    // 排队中但尚未执行完的任务数。用于背压观测与测试。
    std::size_t pending() const noexcept;

    // 优雅停机：不再接受新任务，等待队列排空后 join 所有工作线程。幂等。
    void shutdown() noexcept;

private:
    template <typename F>
    struct TaskImpl final : TaskBase {
        explicit TaskImpl(F&& fn) : fn_(std::move(fn)) {}
        void execute() override { fn_(); }
        F fn_;
    };

    void worker_loop();

    std::vector<fw::detail::NativeThread> workers_;
    std::vector<std::unique_ptr<TaskBase>> queue_;
    mutable fw::SpinLock queue_lock_;
    std::size_t active_{0};       // 正在执行中的任务数
    std::atomic<std::size_t> exited_{0};  // 已确认退出的工作线程数（shutdown 确认协议）
    bool stopped_{false};
};

} // namespace fw
