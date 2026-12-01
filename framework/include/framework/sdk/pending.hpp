#pragma once

// Pending<T>：框架自研的一次性结果信箱，替代 std::promise/std::future。
//
// 为什么不用标准库（本平台契约，勿"优化"回去）：std::future::get /
// wait_for 内部落在 winpthread 条件变量上，与该库 mutex/delay 的全局
// 调度锁存在实测竞态（高频 set_value × get 交叉下等待者永久卡死，
// 见 worker_pool.hpp 说明）。Pending 以自旋锁 + 确定性轮询收敛，
// 不经过任何 winpthread 同步原语，唤醒延迟上限 = 轮询周期（2ms）。
//
// 语义约束：
//   - move-only，单次 set_value，单次 take；
//   - set_value 幂等保护：第二次调用被忽略（防御重复完成）；
//   - 析构顺序无关：消费者先行析构时生产端 set 安全（共享状态由
//     shared_ptr 承载，与 std::future 相同的生命周期规则）。

#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "framework/core/sleep.hpp"
#include "framework/core/spin_lock.hpp"

namespace fw {

template <typename T>
class Pending {
public:
    Pending() : state_(std::make_shared<State>()) {}

    Pending(Pending&&) noexcept = default;
    Pending& operator=(Pending&&) noexcept = default;
    Pending(const Pending&) = delete;
    Pending& operator=(const Pending&) = delete;

    // 产生共享同一结果的另一个句柄（生产端/消费端分离时使用）。
    // 两个句柄指向同一 State；take 的单次消费语义由调用方保证。
    Pending fork() const {
        Pending p;
        p.state_ = state_;
        return p;
    }

    // 生产端：在池线程完成时写入结果。重复调用被忽略。
    void set_value(T value) {
        std::lock_guard<SpinLock> lock(state_->lock);
        if (state_->ready.load(std::memory_order_acquire)) return;
        state_->value = std::make_unique<T>(std::move(value));
        state_->ready.store(true, std::memory_order_release);
    }

    // 消费端：阻塞直至结果就绪（确定性轮询）。重复 take 抛异常，
    // 不再解引用已被消费的 value（fork 出的第二个句柄同样受保护）。
    T take() const {
        for (;;) {
            {
                std::lock_guard<SpinLock> lock(state_->lock);
                if (state_->consumed) {
                    throw std::logic_error("Pending::take() called more than once");
                }
                if (state_->ready.load(std::memory_order_acquire)) {
                    state_->consumed = true;
                    T out = std::move(*state_->value);
                    state_->value.reset();
                    return out;
                }
            }
            fw::detail::sleep_ms(2);
        }
    }

    bool ready() const noexcept { return state_->ready.load(std::memory_order_acquire); }

private:
    struct State {
        mutable SpinLock lock;
        std::atomic<bool> ready{false};
        bool consumed{false};      // 由 lock 保护，fork 句柄共享
        std::unique_ptr<T> value;  // 就绪时才构造（T 未必可默认构造）
    };
    std::shared_ptr<State> state_;
};

} // namespace fw
