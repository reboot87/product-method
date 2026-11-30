#pragma once

// 平台确定性休眠与让出。
//
// 本平台契约（勿"优化"回 std::this_thread::sleep_for）：Windows 下
// libstdc++ 的 sleep_for/yield 落到 winpthread 的 pthread_delay_np /
// sched_yield，其实现持全局调度锁进出——高频轮询场景实测会与线程创建
// （pthread_create_wrapper 同样要拿全局锁）竞态互死，gdb 取证显示全部
// 线程卡死在 sleep 内部等待。因此本框架在 Windows 一律用内核原生
// Sleep / SwitchToThread，不经过 winpthread。
//
// POSIX 的 nanosleep / sched_yield 来自 glibc NPTL，无此问题。

#include <chrono>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace fw::detail {

inline void sleep_ms(unsigned ms) noexcept {
    ::Sleep(ms);
}

inline void yield_thread() noexcept {
    ::SwitchToThread();
}

} // namespace fw::detail

#else
#include <sched.h>
#include <time.h>

namespace fw::detail {

inline void sleep_ms(unsigned ms) noexcept {
    timespec ts;
    ts.tv_sec = static_cast<time_t>(ms / 1000);
    ts.tv_nsec = static_cast<long>(ms % 1000) * 1000000L;
    ::nanosleep(&ts, nullptr);
}

inline void yield_thread() noexcept {
    ::sched_yield();
}

} // namespace fw::detail

#endif

namespace fw::detail {

// chrono 便捷包装：接受任意 duration。
template <typename Rep, typename Period>
inline void sleep(std::chrono::duration<Rep, Period> d) noexcept {
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(d).count();
    sleep_ms(static_cast<unsigned>(ms < 0 ? 0 : ms));
}

} // namespace fw::detail
