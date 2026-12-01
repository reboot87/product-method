#pragma once

// 平台原生阻塞同步原语：互斥 + 条件变量，零 winpthread 依赖。
//
// 本平台契约（勿"优化"回 std::mutex/std::condition_variable）：
// Windows 下 libstdc++ 的 std::mutex/std::condition_variable 落到
// winpthread 实现，其 mutex/cond 存在全局调度锁竞态（取证记录见
// worker_pool.hpp 注释）——等待者会永久卡死在 pthread_mutex_lock /
// cleanup_wait，不能作为"唤醒可靠"的基础。根治方式不是轮询绕开，
// 而是直接调用与 winpthread 毫无关联的内核原生原语：
//   Windows：SRWLOCK + CONDITION_VARIABLE（kernel32，Vista+；
//            本项目 _WIN32_WINNT >= 0x0A00）；
//   POSIX  ：pthread_mutex_t + pthread_cond_t（glibc NPTL，
//            从未观察到类似竞态）。
//
// 语义约束：只提供无限期等待，不提供定时等待——所有使用方的停机
// 与收敛协议都建立在"确定性唤醒 + join"之上，不依赖超时路径。
//
// 当前状态（2026-12-01）：已接入 WorkerPool 作为正式队列/唤醒原语。
// 早期暂缓接入是因为阻塞唤醒的"微秒级即时派发"暴露了 asio 服务端
// 写完即 close 的 RST 缺陷（此前被 2ms 轮询相位掩盖）；该缺陷已通过
// 优雅关闭（asio_server_reactor.cpp 的 shutdown_write）根治，A/B 证据
// 与决策链见 worker_pool.hpp。

#include <cstdint>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601  // SRWLOCK / CONDITION_VARIABLE 需要 Vista+
#endif
#include <windows.h>

namespace fw::detail {

class NativeCond;

class NativeMutex {
public:
    NativeMutex() noexcept { ::InitializeSRWLock(&lock_); }
    NativeMutex(const NativeMutex&) = delete;
    NativeMutex& operator=(const NativeMutex&) = delete;

    void lock() noexcept { ::AcquireSRWLockExclusive(&lock_); }
    void unlock() noexcept { ::ReleaseSRWLockExclusive(&lock_); }

private:
    friend class NativeCond;
    SRWLOCK lock_{};
};

class NativeCond {
public:
    NativeCond() noexcept { ::InitializeConditionVariable(&cond_); }
    NativeCond(const NativeCond&) = delete;
    NativeCond& operator=(const NativeCond&) = delete;

    // 无限期等待；虚假唤醒由调用方谓词循环处理。
    void wait(NativeMutex& mutex) noexcept {
        ::SleepConditionVariableSRW(&cond_, &mutex.lock_, INFINITE, 0);
    }
    void notify_one() noexcept { ::WakeConditionVariable(&cond_); }
    void notify_all() noexcept { ::WakeAllConditionVariable(&cond_); }

private:
    CONDITION_VARIABLE cond_;
};

} // namespace fw::detail

#else
#include <pthread.h>

namespace fw::detail {

class NativeCond;

class NativeMutex {
public:
    NativeMutex() noexcept { ::pthread_mutex_init(&mutex_, nullptr); }
    ~NativeMutex() { ::pthread_mutex_destroy(&mutex_); }
    NativeMutex(const NativeMutex&) = delete;
    NativeMutex& operator=(const NativeMutex&) = delete;

    void lock() noexcept { ::pthread_mutex_lock(&mutex_); }
    void unlock() noexcept { ::pthread_mutex_unlock(&mutex_); }

private:
    friend class NativeCond;
    pthread_mutex_t mutex_;
};

class NativeCond {
public:
    NativeCond() noexcept { ::pthread_cond_init(&cond_, nullptr); }
    ~NativeCond() { ::pthread_cond_destroy(&cond_); }
    NativeCond(const NativeCond&) = delete;
    NativeCond& operator=(const NativeCond&) = delete;

    void wait(NativeMutex& mutex) noexcept {
        ::pthread_cond_wait(&cond_, &mutex.mutex_);
    }
    void notify_one() noexcept { ::pthread_cond_signal(&cond_); }
    void notify_all() noexcept { ::pthread_cond_broadcast(&cond_); }

private:
    pthread_cond_t cond_;
};

} // namespace fw::detail

#endif
