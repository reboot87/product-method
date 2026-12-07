#pragma once

// 逻辑帧循环（方案 6.1）。
//
// 设计要点：
//   * 固定 tick 率（默认 60 tick/s），与网络 IO 完全解耦；
//   * 网络线程收消息后入队，逻辑帧统一取出处理——**逻辑处理单线程**，
//     不以 WorkerPool 并行执行，保证确定性与可复现性；
//   * 帧末统一广播：帧内产生的所有推送合并成批，减少系统调用与带宽；
//   * WorkerPool 只用于可并行的辅助任务（IO 序列化、配置加载），
//     绝不参与逻辑帧内的游戏规则计算。
//
// 时序：
//   网络线程 ──push──> 入站队列 ──┐
//                                  ├──> 逻辑帧线程：取出 -> 处理 -> 帧末批量广播
//   网络线程 <──broadcast─────────┘
//
// 纯逻辑 + 队列，无 IO：本文件不接触 socket，可确定性单测。

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace game::server {

// 一条入站消息。
struct InboundMessage {
    // 会话标识：用于路由回复与广播。
    std::uint64_t session_id{0};
    // 消息类型（wire name）。
    std::string type;
    // 请求序号：>0 表示客户端请求，0 表示服务端推送。
    std::uint64_t seq{0};
    // 载荷。
    std::string payload;
    // 入队时刻（单调时钟）：用于观测「入队 -> 处理」的消息延迟。
    // 由 push() 填充；直接构造 InboundMessage 的单测可不填（纪元起点）。
    std::chrono::steady_clock::time_point enqueued_at{};
};

// 一条出站消息（帧末批量发送）。
struct OutboundMessage {
    std::uint64_t session_id{0};
    std::string type;
    std::uint64_t seq{0};
    std::string payload;
};

// 逻辑帧配置。
struct TickConfig {
    // 每秒 tick 数。60 对应 16.67ms 一帧。
    std::uint32_t ticks_per_second{60};
    // 单个 tick 的最大出站消息数，防止广播风暴拖垮帧。
    std::size_t max_outbound_per_tick{4096};
    // 单帧最多处理的入站消息数，超出部分留到下一帧。
    std::size_t max_inbound_per_tick{1024};
};

// 逻辑帧循环。
//
// 用法：
//   TickLoop loop(config);
//   loop.set_handler([](const InboundMessage&, TickContext&) { ... });
//   loop.set_broadcaster([](const std::vector<OutboundMessage>&) { ... });
//   loop.start();       // 起逻辑线程
//   loop.push(msg);     // 任意线程：入队
//   loop.stop();        // 停机
class TickLoop {
public:
    // 帧内上下文：业务逻辑用它产出待广播消息。
    class TickContext {
    public:
        // 产出待广播消息（帧末统一发送）。
        void broadcast(std::uint64_t session_id, std::string type, std::uint64_t seq,
                       std::string payload) {
            out_.push_back(OutboundMessage{session_id, std::move(type), seq,
                                           std::move(payload)});
        }

        // 只发给指定会话。
        void send(std::uint64_t session_id, std::string type, std::uint64_t seq,
                  std::string payload) {
            out_.push_back(OutboundMessage{session_id, std::move(type), seq,
                                           std::move(payload)});
        }

        // 当前 tick 序号（从 1 开始）。
        std::uint64_t tick() const noexcept { return tick_; }

    private:
        friend class TickLoop;
        std::vector<OutboundMessage> out_;
        std::uint64_t tick_{0};
    };

    // 入站消息处理回调：在逻辑线程执行，禁止阻塞。
    using MessageHandler = std::function<void(const InboundMessage&, TickContext&)>;
    // 逐帧推进回调：即使本帧没有入站消息也会调用。
    // 用于权威的连续状态推进（如移动），保证位置按 tick 平滑变化而非在
    // 收到请求时一步到位。在消息处理之后、帧末广播之前执行。
    using TickAction = std::function<void(TickContext&)>;
    // 帧末批量广播回调：在逻辑线程执行，负责真正写 socket。
    using Broadcaster = std::function<void(const std::vector<OutboundMessage>&)>;
    // 每帧结束回调：用于统计 tick 耗时等可观测性。
    using TickObserver = std::function<void(std::uint64_t tick, std::int64_t duration_us)>;

    explicit TickLoop(const TickConfig& config = {});

    ~TickLoop();

    TickLoop(const TickLoop&) = delete;
    TickLoop& operator=(const TickLoop&) = delete;

    void set_handler(MessageHandler handler) { handler_ = std::move(handler); }
    void set_tick_action(TickAction action) { tick_action_ = std::move(action); }
    void set_broadcaster(Broadcaster broadcaster) { broadcaster_ = std::move(broadcaster); }
    void set_observer(TickObserver observer) { observer_ = std::move(observer); }

    // 启动逻辑线程。
    void start();

    // 停止并 join。幂等。
    void stop();

    // 任意线程：投递一条入站消息。
    void push(InboundMessage message);

    // 当前 tick 序号（0 表示尚未开始）。
    std::uint64_t current_tick() const noexcept;

    // 已处理的消息总数（可观测性）。
    std::uint64_t processed_messages() const noexcept;

    // 累计 tick 数。
    std::uint64_t total_ticks() const noexcept;

private:
    void loop();
    // 处理一帧：取出消息 -> 交给 handler -> 收集广播。
    void run_tick(std::chrono::steady_clock::time_point frame_start);

    TickConfig config_;
    MessageHandler handler_;
    TickAction tick_action_;
    Broadcaster broadcaster_;
    TickObserver observer_;

    mutable std::mutex mutex_;
    std::deque<InboundMessage> inbound_;

    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stopping_{false};

    std::atomic<std::uint64_t> current_tick_{0};
    std::atomic<std::uint64_t> total_ticks_{0};
    std::atomic<std::uint64_t> processed_{0};
};

} // namespace game::server
