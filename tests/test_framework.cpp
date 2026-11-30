#include "test_framework.hpp"

#include <atomic>
#include <stdexcept>
#include <vector>

#include "framework/core/result.hpp"
#include "framework/core/native_thread.hpp"
#include "framework/core/worker_pool.hpp"
#include "framework/net/envelope.hpp"
#include "framework/serial/json.hpp"

TEST(json_parses_all_types) {
    auto parsed = fw::Json::parse(R"({"name":"产品","count":3,"ok":true,"items":[1,2],"extra":null})");
    ASSERT_TRUE(parsed.ok());
    ASSERT_EQ(parsed.value().at("name").as_string(), std::string("产品"));
    ASSERT_EQ(parsed.value().at("count").as_int(), 3);
    ASSERT_TRUE(parsed.value().at("ok").as_bool());
    ASSERT_EQ(parsed.value().at("items").as_array().size(), std::size_t(2));
    ASSERT_TRUE(parsed.value().at("extra").is_null());
}

TEST(json_handles_escapes_and_unicode) {
    auto parsed = fw::Json::parse(R"({"text":"line1\nline2\t\"引号\"","emoji":"\u4e2d\u6587"})");
    ASSERT_TRUE(parsed.ok());
    ASSERT_EQ(parsed.value().at("text").as_string(), std::string("line1\nline2\t\"引号\""));
    ASSERT_EQ(parsed.value().at("emoji").as_string(), std::string("中文"));
}

TEST(json_rejects_malformed_input) {
    ASSERT_TRUE(!fw::Json::parse("{bad json}").ok());
    ASSERT_TRUE(!fw::Json::parse(R"({"a":1,)").ok());
}

TEST(json_roundtrip) {
    fw::Json obj;
    obj["id"] = static_cast<std::uint64_t>(42);
    obj["title"] = "往返测试";
    obj["tags"] = fw::Json::Array{fw::Json("a"), fw::Json("b")};
    const auto text = obj.dump();
    auto parsed = fw::Json::parse(text);
    ASSERT_TRUE(parsed.ok());
    ASSERT_EQ(parsed.value().at("id").as_uint(), 42u);
    ASSERT_EQ(parsed.value().at("title").as_string(), std::string("往返测试"));
}

TEST(envelope_success_and_failure) {
    fw::Json data;
    data["value"] = 7;
    const auto ok = fw::ApiEnvelope::success(data);
    ASSERT_TRUE(ok.ok());
    ASSERT_EQ(ok.code, 0);

    const auto fail = fw::ApiEnvelope::failure(fw::ErrorCode::NotFound, "not found");
    ASSERT_TRUE(!fail.ok());
    ASSERT_EQ(fail.code, static_cast<int>(fw::ErrorCode::NotFound));

    auto parsed = fw::ApiEnvelope::parse(fw::Json::parse(ok.to_json().dump()).value());
    ASSERT_TRUE(parsed.ok());
    ASSERT_EQ(parsed.value().data.at("value").as_int(), 7);
}

TEST(result_void_and_value) {
    fw::Result<int> value{42};
    ASSERT_TRUE(value.ok());
    ASSERT_EQ(value.value(), 42);

    fw::Result<int> failed{fw::make_error(fw::ErrorCode::InvalidArgument, "bad")};
    ASSERT_TRUE(!failed.ok());
    ASSERT_EQ(failed.error().message, std::string("bad"));

    fw::Result<void> ok;
    ASSERT_TRUE(ok.ok());
}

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
