#pragma once

// 服务端指标（方案 2.7）。
//
// 指标用 Prometheus 文本格式暴露，供采集端抓取。
// 需要的指标（方案 2.7 原文）：
//   在线数、tick 延迟 P50/P99、消息延迟 P99、DB 延迟、AOI 实体数、丢包重传数。
//
// 本实现覆盖前五项；丢包重传属于 UDP 通道（第 7 步客户端配套），
// 在 UDP 通道落地前没有数据来源，因此不提供空指标——
// 提供恒为 0 的指标比不提供更有害：它会让人以为「在测量但没异常」。
//
// 纯逻辑 + 内存计数，无 IO：暴露格式由外部取用。

#include "game/server/metrics_source.hpp"

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace game::server {

// 延迟直方图：固定分桶，内存占用与样本数无关。
//
// 为什么不用精确分位数：精确分位需要保留全部样本，内存随运行时长增长；
// 固定分桶的内存是常数，代价是分位有桶宽误差——对「P99 是否超过 16.6ms」
// 这种判断，桶宽取 1ms 足够。
class LatencyHistogram {
public:
    // 桶边界（毫秒）。超过最大桶的样本计入最后一个桶。
    explicit LatencyHistogram(std::vector<double> boundaries = {});

    // 记录一次观测（毫秒）。
    void observe(double milliseconds);

    // 估算分位数（毫秒）。返回的是桶的上界，保守（不低估）。
    double percentile(double p) const;

    // 样本数。
    std::uint64_t count() const;

    // 观测总和（毫秒），用于算平均值。
    double sum() const;

    // 重置。
    void reset();

    // 导出桶边界与各桶计数（诊断用：定位 P99 卡顿落在哪个延迟区间）。
    std::vector<double> boundaries() const;
    std::vector<std::uint64_t> bucket_counts() const;
    // 超过给定阈值的样本数（按桶保守统计：落在跨越阈值的桶中的样本全部计入）。
    std::uint64_t count_over(double milliseconds) const;

    // 渲染为 Prometheus 直方图三件套（_bucket / _sum / _count）。
    void render(const std::string& name, const std::string& help,
                std::ostringstream& out) const;

private:
    std::vector<double> boundaries_;
    std::vector<std::uint64_t> buckets_;
    std::uint64_t count_{0};
    double sum_{0.0};
    mutable std::mutex mutex_;
};

// 服务端指标集合。
class ServerMetrics final : public MetricsSource {
public:
    ServerMetrics();

    // tick 延迟（逻辑帧处理耗时）。
    LatencyHistogram& tick_latency() noexcept { return tick_latency_; }
    // 消息处理延迟（从入队到处理完成）。
    LatencyHistogram& message_latency() noexcept { return message_latency_; }
    // 数据库操作延迟。
    LatencyHistogram& db_latency() noexcept { return db_latency_; }
    // 广播延迟（帧末把消息写给各会话的耗时，方案 6.1 的 P99 < 50ms）。
    LatencyHistogram& broadcast_latency() noexcept { return broadcast_latency_; }

    // 在线会话数 / 在线玩家数。
    void set_online_sessions(std::size_t value) noexcept {
        online_sessions_.store(value, std::memory_order_relaxed);
    }
    void set_online_players(std::size_t value) noexcept {
        online_players_.store(value, std::memory_order_relaxed);
    }
    // AOI 网格中的实体数。
    void set_aoi_entities(std::size_t value) noexcept {
        aoi_entities_.store(value, std::memory_order_relaxed);
    }

    // 累计计数。
    void add_messages_received(std::uint64_t n = 1) noexcept {
        messages_received_.fetch_add(n, std::memory_order_relaxed);
    }
    void add_messages_rejected(std::uint64_t n = 1) noexcept {
        messages_rejected_.fetch_add(n, std::memory_order_relaxed);
    }
    void add_connections_total(std::uint64_t n = 1) noexcept {
        connections_total_.fetch_add(n, std::memory_order_relaxed);
    }
    void add_disconnects_total(std::uint64_t n = 1) noexcept {
        disconnects_total_.fetch_add(n, std::memory_order_relaxed);
    }

    // 权威寻路：请求数、成功数、降级数、拒绝数、缓存命中数。
    void add_path_requests(std::uint64_t n = 1) noexcept {
        path_requests_.fetch_add(n, std::memory_order_relaxed);
    }
    void add_path_found(std::uint64_t n = 1) noexcept {
        path_found_.fetch_add(n, std::memory_order_relaxed);
    }
    void add_path_degraded(std::uint64_t n = 1) noexcept {
        path_degraded_.fetch_add(n, std::memory_order_relaxed);
    }
    void add_path_rejected(std::uint64_t n = 1) noexcept {
        path_rejected_.fetch_add(n, std::memory_order_relaxed);
    }
    std::uint64_t path_requests() const noexcept {
        return path_requests_.load(std::memory_order_relaxed);
    }
    std::uint64_t path_degraded() const noexcept {
        return path_degraded_.load(std::memory_order_relaxed);
    }

    // 渲染为 Prometheus 文本格式。
    std::string render() const;

    // MetricsSource 接口。
    std::string render_metrics() const override { return render(); }

private:
    LatencyHistogram tick_latency_;
    LatencyHistogram message_latency_;
    LatencyHistogram db_latency_;
    LatencyHistogram broadcast_latency_;

    std::atomic<std::size_t> online_sessions_{0};
    std::atomic<std::size_t> online_players_{0};
    std::atomic<std::size_t> aoi_entities_{0};

    std::atomic<std::uint64_t> messages_received_{0};
    std::atomic<std::uint64_t> messages_rejected_{0};
    std::atomic<std::uint64_t> connections_total_{0};
    std::atomic<std::uint64_t> disconnects_total_{0};

    std::atomic<std::uint64_t> path_requests_{0};
    std::atomic<std::uint64_t> path_found_{0};
    std::atomic<std::uint64_t> path_degraded_{0};
    std::atomic<std::uint64_t> path_rejected_{0};
};

} // namespace game::server
