#pragma once

// 平台线程封装：接口对齐 std::thread 的可 join 子集。
//
// 本平台契约（勿"优化"回 std::thread）：Windows 下 std::thread 落到
// winpthread 的 pthread_create/join，其全局调度锁在线程创建与退出的
// 高频交叉下存在实测竞态——gdb 多次取证显示新线程永久卡死在
// pthread_create_wrapper 的全局锁入口，进程内全部线程随之停摆。
// 因此 Windows 一律用 CRT 原生线程（_beginthreadex + 内核句柄 join），
// 不经过 winpthread；POSIX 的 std::thread 来自 glibc NPTL，无此问题。
//
// 纪律与 std::thread 一致：可 move、不可拷贝、无 detach；joinable 状态
// 的线程在析构时视为程序错误（终止），杜绝线程泄漏。

#include <exception>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <process.h>

namespace fw::detail {

// CPU 逻辑核数：Windows 用 GetSystemInfo，不经过 winpthread。
inline unsigned hardware_concurrency() noexcept {
    SYSTEM_INFO info;
    ::GetSystemInfo(&info);
    return info.dwNumberOfProcessors == 0 ? 1u : info.dwNumberOfProcessors;
}

class NativeThread {
public:
    NativeThread() noexcept = default;

    template <typename F>
    explicit NativeThread(F&& f) {
        using Fn = std::decay_t<F>;
        auto state = std::make_shared<ThreadState>();
        auto* payload = new Trampoline<Fn>(std::forward<F>(f), state);
        unsigned tid = 0;
        uintptr_t handle =
            _beginthreadex(nullptr, 0, &Trampoline<Fn>::entry, payload, 0, &tid);
        if (handle == 0) {
            delete payload;
            throw std::system_error(errno, std::generic_category(),
                                    "NativeThread: _beginthreadex failed");
        }
        handle_ = reinterpret_cast<HANDLE>(handle);
        state_ = std::move(state);
    }

    ~NativeThread() {
        if (handle_ != nullptr) {
            // 与 std::thread 相同的纪律：joinable 线程析构 = 程序错误
            std::terminate();
        }
    }

    NativeThread(NativeThread&& other) noexcept
        : handle_(other.handle_), state_(std::move(other.state_)) {
        other.handle_ = nullptr;
    }
    NativeThread& operator=(NativeThread&& other) noexcept {
        if (this != &other) {
            if (handle_ != nullptr) std::terminate();
            handle_ = other.handle_;
            state_ = std::move(other.state_);
            other.handle_ = nullptr;
        }
        return *this;
    }

    NativeThread(const NativeThread&) = delete;
    NativeThread& operator=(const NativeThread&) = delete;

    bool joinable() const noexcept { return handle_ != nullptr; }

    // 线程函数抛出的异常在 join() 时重新抛出，而不是穿出线程入口触发
    // std::terminate；线程对象在 join 前仍保持 joinable 语义。
    void join() {
        if (handle_ == nullptr) return;
        ::WaitForSingleObject(handle_, INFINITE);
        ::CloseHandle(handle_);
        handle_ = nullptr;
        if (state_ && state_->error) std::rethrow_exception(state_->error);
    }

private:
    struct ThreadState {
        std::exception_ptr error;
    };

    template <typename F>
    struct Trampoline {
        F fn;
        std::shared_ptr<ThreadState> state;
        Trampoline(F&& f, std::shared_ptr<ThreadState> s)
            : fn(std::move(f)), state(std::move(s)) {}
        static unsigned __stdcall entry(void* p) {
            std::unique_ptr<Trampoline> self(static_cast<Trampoline*>(p));
            try {
                self->fn();
            } catch (...) {
                self->state->error = std::current_exception();
            }
            return 0;  // self 在此析构，捕获对象仍由线程函数所属线程释放
        }
    };

    HANDLE handle_{nullptr};
    std::shared_ptr<ThreadState> state_;
};

} // namespace fw::detail

#else
#include <thread>
#include <unistd.h>

namespace fw::detail {

// CPU 逻辑核数：POSIX 用 sysconf。
inline unsigned hardware_concurrency() noexcept {
    const long n = ::sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? static_cast<unsigned>(n) : 1u;
}

// POSIX：std::thread（NPTL）满足相同接口
using NativeThread = std::thread;

} // namespace fw::detail

#endif
