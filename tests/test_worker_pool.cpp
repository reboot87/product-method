#include "test_framework.hpp"

#include <atomic>
#include <vector>

#include "framework/core/native_thread.hpp"
#include "framework/core/worker_pool.hpp"

TEST(worker_pool_runs_tasks_concurrently) {
    fw::WorkerPool pool(4);
    std::atomic<int> counter{0};
    constexpr int kTasks = 100;
    for (int i = 0; i < kTasks; ++i) {
        pool.submit([&counter]() { counter.fetch_add(1); });
    }
    pool.shutdown();
    ASSERT_EQ(counter.load(), kTasks);
}

TEST(worker_pool_shutdown_is_idempotent_and_joins) {
    fw::WorkerPool pool(2);
    pool.submit([]() { /* 空任务 */ });
    pool.shutdown();
    pool.shutdown(); // 第二次调用应直接返回，不崩溃
    ASSERT_EQ(pool.pending(), std::size_t(0));
}

TEST(worker_pool_rejects_after_shutdown) {
    fw::WorkerPool pool(2);
    pool.shutdown();
    pool.submit([]() { ASSERT_TRUE(false); }); // 不应被执行
    ASSERT_EQ(pool.pending(), std::size_t(0));
}

TEST(worker_pool_survives_throwing_task) {
    // 回归：任务抛异常不允许杀死 worker（旧行为：异常逃出线程入口 →
    // std::terminate，进程直接死亡；且 --active_ 被跳过、账目泄漏）。
    fw::WorkerPool pool(2);
    std::atomic<int> counter{0};
    pool.submit([]() { throw std::runtime_error("task boom"); });
    pool.submit([&counter]() { counter.fetch_add(1); });
    pool.shutdown();
    ASSERT_EQ(pool.pending(), std::size_t(0));
    ASSERT_EQ(counter.load(), 1);
}

TEST(worker_pool_stress_concurrent_producers) {
    // 压测阻塞唤醒路径：多生产者高频 submit × 多 worker 收取，
    // 唤醒立即性下全部任务必须完成，且停机后账目归零。
    fw::WorkerPool pool(4);
    std::atomic<int> counter{0};
    constexpr int kProducers = 4;
    constexpr int kPerProducer = 250;
    std::vector<fw::detail::NativeThread> producers;
    producers.reserve(kProducers);
    for (int p = 0; p < kProducers; ++p) {
        producers.emplace_back([&pool, &counter]() {
            for (int i = 0; i < kPerProducer; ++i) {
                pool.submit([&counter]() { counter.fetch_add(1); });
            }
        });
    }
    for (auto& producer : producers) {
        if (producer.joinable()) producer.join();
    }
    pool.shutdown();
    ASSERT_EQ(pool.pending(), std::size_t(0));
    ASSERT_EQ(counter.load(), kProducers * kPerProducer);
}
