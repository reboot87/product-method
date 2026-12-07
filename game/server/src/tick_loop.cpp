#include "game/server/tick_loop.hpp"

#include <algorithm>
#include <thread>

namespace game::server {

namespace {

// 单帧时长（毫秒）。用整数纳秒累计，避免浮点误差导致 tick 漂移。
constexpr std::int64_t kNanosPerSecond = 1000000000LL;

std::int64_t nanosPerTick(std::uint32_t ticks_per_second) {
    if (ticks_per_second == 0) return kNanosPerSecond;
    return kNanosPerSecond / static_cast<std::int64_t>(ticks_per_second);
}

} // namespace

TickLoop::TickLoop(const TickConfig& config) : config_(config) {
    if (config_.ticks_per_second == 0) config_.ticks_per_second = 1;
}

TickLoop::~TickLoop() { stop(); }

void TickLoop::start() {
    if (running_.exchange(true, std::memory_order_acq_rel)) return;
    stopping_.store(false, std::memory_order_release);
    thread_ = std::thread([this] { loop(); });
}

void TickLoop::stop() {
    if (!running_.exchange(false, std::memory_order_acq_rel)) return;
    stopping_.store(true, std::memory_order_release);
    if (thread_.joinable()) thread_.join();
}

void TickLoop::push(InboundMessage message) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // 入队上限保护：恶意客户端塞满队列会拖垮服务端。
        // 超出部分直接丢弃——丢消息比无界增长安全。
        if (inbound_.size() >= config_.max_inbound_per_tick * 16u) {
            return;
        }
        message.enqueued_at = std::chrono::steady_clock::now();
        inbound_.push_back(std::move(message));
    }
}

std::uint64_t TickLoop::current_tick() const noexcept {
    return current_tick_.load(std::memory_order_acquire);
}

std::uint64_t TickLoop::processed_messages() const noexcept {
    return processed_.load(std::memory_order_acquire);
}

std::uint64_t TickLoop::total_ticks() const noexcept {
    return total_ticks_.load(std::memory_order_acquire);
}

void TickLoop::loop() {
    using clock = std::chrono::steady_clock;
    const auto period = std::chrono::nanoseconds(nanosPerTick(config_.ticks_per_second));

    // 下一帧的目标时刻。用「绝对目标时刻」推进而不是「上次时刻 + 周期」，
    // 这样单帧耗时不会累积成 tick 漂移。
    auto next = clock::now() + period;

    while (!stopping_.load(std::memory_order_acquire)) {
        // 睡到下一帧目标时刻。
        std::this_thread::sleep_until(next);

        const auto frame_start = clock::now();
        run_tick(frame_start);

        // 推进目标时刻；若本帧超时（处理太慢），跳过已错过的帧而不是
        // 疯狂补帧——补帧会让延迟越积越多。
        next += period;
        const auto now = clock::now();
        if (next < now) {
            next = now + period;
        }
    }
}

void TickLoop::run_tick(std::chrono::steady_clock::time_point frame_start) {
    // 1) 取出本帧要处理的入站消息。
    std::vector<InboundMessage> batch;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::size_t count =
            std::min(inbound_.size(), config_.max_inbound_per_tick);
        batch.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            batch.push_back(std::move(inbound_.front()));
            inbound_.pop_front();
        }
    }

    // 2) 逻辑处理（单线程，确定性）。
    TickContext context;
    context.tick_ = current_tick_.load(std::memory_order_acquire) + 1;
    if (handler_) {
        for (const auto& message : batch) {
            handler_(message, context);
        }
    }
    processed_.fetch_add(batch.size(), std::memory_order_relaxed);

    // 2b) 逐帧推进：无论本帧是否有入站消息都执行，保证连续状态按 tick 前进。
    if (tick_action_) {
        tick_action_(context);
    }

    // 3) 帧末批量广播。
    if (broadcaster_ && !context.out_.empty()) {
        // 超出单帧上限的部分丢弃：广播风暴必须被限制，
        // 否则一个异常客户端能拖垮整个服务端。
        if (context.out_.size() > config_.max_outbound_per_tick) {
            context.out_.resize(config_.max_outbound_per_tick);
        }
        broadcaster_(context.out_);
    }

    // 4) 帧计数与观测。
    const std::uint64_t tick = context.tick_;
    current_tick_.store(tick, std::memory_order_release);
    total_ticks_.fetch_add(1, std::memory_order_relaxed);

    if (observer_) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - frame_start);
        observer_(tick, static_cast<std::int64_t>(elapsed.count()));
    }
}

} // namespace game::server
