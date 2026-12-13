#include "game/server/metrics.hpp"

#include "game/server/constants.hpp"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace game::server {

namespace {

} // namespace

std::string formatDouble(double value) {
    std::ostringstream oss;
    oss.precision(6);
    oss << std::fixed << value;
    std::string text = oss.str();
    // 去掉多余的尾随零：Prometheus 接受，但更紧凑。
    if (text.find('.') != std::string::npos) {
        while (!text.empty() && text.back() == '0') {
            text.pop_back();
        }
        if (!text.empty() && text.back() == '.') {
            text.pop_back();
        }
    }
    return text;
}

void LatencyHistogram::render(const std::string& name, const std::string& help,
                              std::ostringstream& out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    out << "# HELP " << name << " " << help << "（毫秒）\n";
    out << "# TYPE " << name << " histogram\n";
    for (std::size_t i = 0; i < boundaries_.size(); ++i) {
        out << name << "_bucket{le=\"" << formatDouble(boundaries_[i]) << "\"} "
            << buckets_[i] << "\n";
    }
    out << name << "_bucket{le=\"+Inf\"} " << buckets_.back() << "\n";
    out << name << "_sum " << formatDouble(sum_) << "\n";
    out << name << "_count " << count_ << "\n";
}

LatencyHistogram::LatencyHistogram(std::vector<double> boundaries)    : boundaries_(std::move(boundaries)) {
    if (boundaries_.empty()) {
        boundaries_ = tickLatencyBuckets();
    }
    std::sort(boundaries_.begin(), boundaries_.end());
    // 桶数 = 边界数 + 1（最后一个是溢出桶）。
    buckets_.assign(boundaries_.size() + 1, 0);
}

void LatencyHistogram::observe(double milliseconds) {
    std::lock_guard<std::mutex> lock(mutex_);
    ++count_;
    sum_ += milliseconds;
    // 找到第一个大于等于观测值的边界。
    const auto it = std::lower_bound(boundaries_.begin(), boundaries_.end(), milliseconds);
    const std::size_t index =
        static_cast<std::size_t>(std::distance(boundaries_.begin(), it));
    ++buckets_[index];
}

double LatencyHistogram::percentile(double p) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (count_ == 0) {
        return 0.0;
    }
    // 目标排名（向上取整）。
    const auto target = static_cast<std::uint64_t>(
        std::ceil(p * static_cast<double>(count_)));
    std::uint64_t cumulative = 0;
    for (std::size_t i = 0; i < buckets_.size(); ++i) {
        cumulative += buckets_[i];
        if (cumulative >= target) {
            // 返回桶的上界：保守估计，不低估延迟。
            if (i < boundaries_.size()) {
                return boundaries_[i];
            }
            // 溢出桶：用最后一个边界乘 2 作为上界估计。
            return boundaries_.empty() ? 0.0 : boundaries_.back() * 2.0;
        }
    }
    return boundaries_.empty() ? 0.0 : boundaries_.back() * 2.0;
}

std::uint64_t LatencyHistogram::count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return count_;
}

double LatencyHistogram::sum() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return sum_;
}

std::vector<double> LatencyHistogram::boundaries() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return boundaries_;
}

std::vector<std::uint64_t> LatencyHistogram::bucket_counts() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return buckets_;
}

std::uint64_t LatencyHistogram::count_over(double milliseconds) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::uint64_t over = 0;
    for (std::size_t i = 0; i < boundaries_.size(); ++i) {
        if (boundaries_[i] > milliseconds) over += buckets_[i];
    }
    // 溢出桶（最后一个）里的样本一定超过最大边界，因此也超过任何有效阈值。
    if (!buckets_.empty()) over += buckets_.back();
    return over;
}

void LatencyHistogram::reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::fill(buckets_.begin(), buckets_.end(), 0);
    count_ = 0;
    sum_ = 0.0;
}

ServerMetrics::ServerMetrics()
    : tick_latency_(tickLatencyBuckets()),
      message_latency_(messageLatencyBuckets()),
      db_latency_(dbLatencyBuckets()),
      broadcast_latency_(broadcastLatencyBuckets()) {}

std::string ServerMetrics::render() const {
    std::ostringstream out;

    out << "# HELP game_online_sessions 当前在线会话数\n";
    out << "# TYPE game_online_sessions gauge\n";
    out << "game_online_sessions "
        << online_sessions_.load(std::memory_order_relaxed) << "\n";

    out << "# HELP game_online_players 当前在线玩家数\n";
    out << "# TYPE game_online_players gauge\n";
    out << "game_online_players " << online_players_.load(std::memory_order_relaxed) << "\n";

    out << "# HELP game_aoi_entities AOI 网格中的实体数\n";
    out << "# TYPE game_aoi_entities gauge\n";
    out << "game_aoi_entities " << aoi_entities_.load(std::memory_order_relaxed) << "\n";

    out << "# HELP game_messages_received_total 收到的消息总数\n";
    out << "# TYPE game_messages_received_total counter\n";
    out << "game_messages_received_total "
        << messages_received_.load(std::memory_order_relaxed) << "\n";

    out << "# HELP game_messages_rejected_total 被拒绝的消息总数\n";
    out << "# TYPE game_messages_rejected_total counter\n";
    out << "game_messages_rejected_total "
        << messages_rejected_.load(std::memory_order_relaxed) << "\n";

    out << "# HELP game_connections_total 累计连接数\n";
    out << "# TYPE game_connections_total counter\n";
    out << "game_connections_total " << connections_total_.load(std::memory_order_relaxed)
        << "\n";

    out << "# HELP game_disconnects_total 累计断线数\n";
    out << "# TYPE game_disconnects_total counter\n";
    out << "game_disconnects_total " << disconnects_total_.load(std::memory_order_relaxed)
        << "\n";

    out << "# HELP game_path_requests_total 服务端权威寻路请求总数\n";
    out << "# TYPE game_path_requests_total counter\n";
    out << "game_path_requests_total " << path_requests_.load(std::memory_order_relaxed) << "\n";
    out << "# HELP game_path_found_total A* 成功找到路径的次数\n";
    out << "# TYPE game_path_found_total counter\n";
    out << "game_path_found_total " << path_found_.load(std::memory_order_relaxed) << "\n";
    out << "# HELP game_path_degraded_total 超出节点预算降级为直线的次数\n";
    out << "# TYPE game_path_degraded_total counter\n";
    out << "game_path_degraded_total " << path_degraded_.load(std::memory_order_relaxed) << "\n";
    out << "# HELP game_path_rejected_total 目标非法或不可达被拒绝的次数\n";
    out << "# TYPE game_path_rejected_total counter\n";
    out << "game_path_rejected_total " << path_rejected_.load(std::memory_order_relaxed) << "\n";

    // 延迟直方图：Prometheus 的 _bucket / _sum / _count 三件套。
    tick_latency_.render("game_tick_latency_ms", "逻辑帧处理延迟", out);
    message_latency_.render("game_message_latency_ms", "消息处理延迟", out);
    db_latency_.render("game_db_latency_ms", "数据库操作延迟", out);
    broadcast_latency_.render("game_broadcast_latency_ms", "广播投递延迟", out);

    return out.str();
}

} // namespace game::server
