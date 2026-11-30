#pragma once

// 极短临界区专用自旋锁：纯原子指令实现，不经过任何平台同步库
//（winpthread 的 mutex 存在全局锁竞态，见 worker_pool.hpp 说明）。
// 适用：入队/出队/标志翻转等纳秒级临界区；竞争时让出时间片。

#include <atomic>
#include <thread>

#include "framework/core/sleep.hpp"

namespace fw {

class SpinLock {
public:
    SpinLock() noexcept = default;
    SpinLock(const SpinLock&) = delete;
    SpinLock& operator=(const SpinLock&) = delete;

    void lock() noexcept {
        while (flag_.exchange(true, std::memory_order_acquire)) {
            fw::detail::yield_thread();
        }
    }
    void unlock() noexcept { flag_.store(false, std::memory_order_release); }

private:
    // 用 atomic<bool> 并显式初始化为 false：std::atomic_flag 的「默认构造
    // 即清零」是 C++20 语义，GCC 9 的 libstdc++ 尚未实现，会导致锁初始
    // 状态未定义（Linux 实测线程池全部卡在 lock()）。
    std::atomic<bool> flag_{false};
};

} // namespace fw
