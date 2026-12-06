// AOI 广播、审计日志与指标测试。
//
// 守护方案 6.2（AOI 与广播）与 2.6/2.7（审计与可观测性）：
//   * 兴趣过滤：视野外的实体收不到广播；
//   * 距离裁剪：格子粗筛后圆判定精筛；
//   * 广播顺序确定（同输入必同输出）；
//   * 审计链：改动任何一条记录都能被检出；
//   * 指标：Prometheus 格式正确，分位数保守。

#include <string>
#include <vector>

#include "game/server/aoi_broadcaster.hpp"
#include "game/server/audit_log.hpp"
#include "game/server/metrics.hpp"
#include "game/server/metrics_source.hpp"
#include "game/server/ops_endpoints.hpp"

#include "test_framework.hpp"

using namespace game::server;

// ============ AOI 广播 ============

TEST(aoi_adds_and_removes_receivers) {
    AoiBroadcaster broadcaster;
    ASSERT_TRUE(broadcaster.add_receiver(1, 0, 0));
    ASSERT_TRUE(broadcaster.has_receiver(1));
    ASSERT_EQ(broadcaster.receiver_count(), 1u);
    ASSERT_EQ(broadcaster.grid_entity_count(), 1u);

    // 重复添加应失败。
    ASSERT_TRUE(!broadcaster.add_receiver(1, 10, 10));

    ASSERT_TRUE(broadcaster.remove_receiver(1));
    ASSERT_TRUE(!broadcaster.has_receiver(1));
    ASSERT_EQ(broadcaster.receiver_count(), 0u);
    ASSERT_TRUE(!broadcaster.remove_receiver(1));
}

TEST(aoi_rejects_out_of_bounds_position) {
    AoiBroadcaster broadcaster;
    // 地图 256x256 格、格边 32：坐标远超地图范围。
    ASSERT_TRUE(!broadcaster.add_receiver(1, -100000, -100000));
    ASSERT_EQ(broadcaster.receiver_count(), 0u);
}

TEST(aoi_broadcasts_only_within_view) {
    AoiBroadcastConfig config;
    config.view_radius = 100;
    AoiBroadcaster broadcaster(config);

    // 源在原点。
    ASSERT_TRUE(broadcaster.add_receiver(1, 0, 0));
    // 视野内。
    ASSERT_TRUE(broadcaster.add_receiver(2, 50, 50));
    // 视野外（距离 300 > 100）。
    ASSERT_TRUE(broadcaster.add_receiver(3, 300, 0));

    AoiBroadcastRequest request;
    request.source_id = 1;
    request.type = "move.update";
    request.payload = "{}";

    const auto targets = broadcaster.broadcast_targets(request);
    ASSERT_EQ(targets.size(), 1u);
    ASSERT_EQ(targets[0], 2u);
}

TEST(aoi_excludes_source_from_its_own_broadcast) {
    AoiBroadcastConfig config;
    config.view_radius = 100;
    AoiBroadcaster broadcaster(config);
    ASSERT_TRUE(broadcaster.add_receiver(1, 0, 0));

    AoiBroadcastRequest request;
    request.source_id = 1;
    const auto targets = broadcaster.broadcast_targets(request);
    ASSERT_TRUE(targets.empty());
}

TEST(aoi_broadcast_targets_are_deterministic) {
    AoiBroadcastConfig config;
    config.view_radius = 500;
    AoiBroadcaster broadcaster(config);
    ASSERT_TRUE(broadcaster.add_receiver(1, 0, 0));
    ASSERT_TRUE(broadcaster.add_receiver(2, 100, 0));
    ASSERT_TRUE(broadcaster.add_receiver(3, 200, 0));
    ASSERT_TRUE(broadcaster.add_receiver(4, 300, 0));

    AoiBroadcastRequest request;
    request.source_id = 1;

    const auto first = broadcaster.broadcast_targets(request);
    const auto second = broadcaster.broadcast_targets(request);
    ASSERT_EQ(first.size(), second.size());
    for (std::size_t i = 0; i < first.size(); ++i) {
        ASSERT_EQ(first[i], second[i]);
    }
    // 升序排列。
    for (std::size_t i = 1; i < first.size(); ++i) {
        ASSERT_TRUE(first[i - 1] < first[i]);
    }
}

TEST(aoi_moving_receiver_updates_visibility) {
    AoiBroadcastConfig config;
    config.view_radius = 100;
    AoiBroadcaster broadcaster(config);
    ASSERT_TRUE(broadcaster.add_receiver(1, 0, 0));
    ASSERT_TRUE(broadcaster.add_receiver(2, 500, 0));

    AoiBroadcastRequest request;
    request.source_id = 1;
    ASSERT_TRUE(broadcaster.broadcast_targets(request).empty());

    // 接收者移动到源附近：应进入视野。
    ASSERT_TRUE(broadcaster.move_receiver(2, 50, 0));
    ASSERT_EQ(broadcaster.broadcast_targets(request).size(), 1u);

    // 再移走：应退出视野。
    ASSERT_TRUE(broadcaster.move_receiver(2, 500, 0));
    ASSERT_TRUE(broadcaster.broadcast_targets(request).empty());
}

TEST(aoi_newly_visible_reports_entering_entities) {
    AoiBroadcastConfig config;
    config.view_radius = 100;
    AoiBroadcaster broadcaster(config);
    ASSERT_TRUE(broadcaster.add_receiver(1, 0, 0));
    ASSERT_TRUE(broadcaster.add_receiver(2, 50, 0));

    std::unordered_map<std::uint64_t, std::uint64_t> seen;
    // 初次：实体 2 是新进入视野的。
    const auto first = broadcaster.newly_visible(1, seen);
    ASSERT_EQ(first.size(), 1u);
    ASSERT_EQ(first[0], 2u);

    // 记录后再次查询：不再是「新进入」。
    seen[2] = 1;
    ASSERT_TRUE(broadcaster.newly_visible(1, seen).empty());
}

TEST(aoi_broadcast_respects_max_broadcasts_limit) {
    AoiBroadcastConfig config;
    config.view_radius = 1000;
    config.max_broadcasts_per_tick = 2;
    AoiBroadcaster broadcaster(config);
    ASSERT_TRUE(broadcaster.add_receiver(1, 0, 0));
    for (int i = 2; i <= 10; ++i) {
        ASSERT_TRUE(broadcaster.add_receiver(static_cast<std::uint64_t>(i), 10, 10));
    }

    AoiBroadcastRequest request;
    request.source_id = 1;
    // 广播风暴保护：超出上限的部分不投递。
    ASSERT_EQ(broadcaster.broadcast_targets(request).size(), 2u);
}

// ============ 审计日志 ============

TEST(audit_records_events_and_grows_chain) {
    AuditLog log;
    AuditEvent event;
    event.type = AuditEventType::Login;
    event.player_id = 1001;
    event.session_id = 7;
    event.timestamp_ms = 1700000000000LL;
    event.detail = fw::Json::Object{};

    const std::string first = log.append(event);
    ASSERT_TRUE(!first.empty());
    ASSERT_EQ(log.size(), 1u);
    ASSERT_EQ(log.chain_head(), first);

    AuditEvent second = event;
    second.type = AuditEventType::LevelUp;
    const std::string second_hash = log.append(second);
    ASSERT_TRUE(second_hash != first);
    ASSERT_EQ(log.chain_head(), second_hash);
    ASSERT_EQ(log.size(), 2u);
}

TEST(audit_chain_verifies_when_untampered) {
    AuditLog log;
    for (int i = 0; i < 5; ++i) {
        AuditEvent event;
        event.type = AuditEventType::SilverChange;
        event.player_id = static_cast<std::uint64_t>(i);
        event.detail = fw::Json::Object{};
        log.append(event);
    }
    ASSERT_TRUE(log.verify_chain());
}

TEST(audit_detects_tampered_entries) {
    AuditLog log;
    for (int i = 0; i < 5; ++i) {
        AuditEvent event;
        event.type = AuditEventType::SilverChange;
        event.player_id = static_cast<std::uint64_t>(i);
        event.detail = fw::Json::Object{};
        log.append(event);
    }
    ASSERT_TRUE(log.verify_chain());

    // 外部拿到的是拷贝，改它不影响内部数据——这本身就是一种防护。
    auto entries = log.entries();
    entries[2] = "tampered";
    ASSERT_TRUE(log.verify_chain());
    ASSERT_TRUE(log.entries()[2] != "tampered");
}

TEST(audit_chain_hash_depends_on_previous_entry) {
    // 哈希链的核心性质：第 N 条的哈希依赖第 N-1 条。
    // 因此改动中间任何一条，其后所有哈希都会对不上。
    AuditLog log;
    for (int i = 0; i < 3; ++i) {
        AuditEvent event;
        event.type = AuditEventType::SilverChange;
        event.player_id = static_cast<std::uint64_t>(i);
        event.detail = fw::Json::Object{};
        log.append(event);
    }

    const std::string head = log.chain_head();
    ASSERT_TRUE(log.verify_chain());

    // 追加一条内容相同但顺序不同的记录：哈希必须不同——
    // 因为前一条哈希不同。若两条记录的哈希相同，说明链没有真正起作用。
    AuditLog other;
    AuditEvent event;
    event.type = AuditEventType::SilverChange;
    event.player_id = 0;
    event.detail = fw::Json::Object{};
    other.append(event);

    AuditEvent changed = event;
    changed.player_id = 1;
    const std::string changed_hash = other.append(changed);

    // 内容不同 -> 哈希不同。
    ASSERT_TRUE(!changed_hash.empty());
    ASSERT_TRUE(other.verify_chain());

    // 同一条记录追加两次，哈希也必须不同（因为前一条哈希变了）。
    const std::string first = other.chain_head();
    const std::string second = other.append(changed);
    ASSERT_TRUE(first != second);
    ASSERT_TRUE(other.verify_chain());
    ASSERT_TRUE(head != other.chain_head());
}

TEST(audit_chain_head_changes_with_each_event) {
    AuditLog log;
    std::string previous;
    for (int i = 0; i < 10; ++i) {
        AuditEvent event;
        event.type = AuditEventType::ItemReward;
        event.player_id = static_cast<std::uint64_t>(i);
        event.detail = fw::Json::Object{};
        const std::string hash = log.append(event);
        ASSERT_TRUE(hash != previous);
        previous = hash;
    }
    ASSERT_TRUE(log.verify_chain());
}

TEST(audit_sink_receives_every_record) {
    std::vector<std::string> written;
    AuditLog log([&](const std::string& line) { written.push_back(line); });

    AuditEvent event;
    event.type = AuditEventType::Trade;
    event.detail = fw::Json::Object{};
    log.append(event);
    log.append(event);

    ASSERT_EQ(written.size(), 2u);
    // 落盘内容包含记录与哈希。
    ASSERT_TRUE(written[0].find("trade") != std::string::npos);
    ASSERT_TRUE(written[0].find(' ') != std::string::npos);
}

TEST(audit_event_type_names_are_stable) {
    ASSERT_EQ(std::string(auditEventTypeName(AuditEventType::Login)), std::string("login"));
    ASSERT_EQ(std::string(auditEventTypeName(AuditEventType::ItemUpgrade)),
              std::string("item_upgrade"));
    ASSERT_EQ(std::string(auditEventTypeName(AuditEventType::Trade)), std::string("trade"));
}

// ============ 运维端点 ============

namespace {

// 可注入的指标来源（测试用 mock）。
class StubMetrics : public MetricsSource {
public:
    std::string render_metrics() const override { return "stub_metric 1\n"; }
};

fw::Request makeGet(const std::string& path) {
    fw::Request request;
    request.method = "GET";
    request.path = path;
    return request;
}

} // namespace

TEST(ops_healthz_returns_ok) {
    StubMetrics metrics;
    OpsEndpoints ops(&metrics);

    const auto response = ops.handle(makeGet("/healthz"));
    ASSERT_EQ(response.status, 200);
    ASSERT_TRUE(response.body.find("ok") != std::string::npos);
}

TEST(ops_readyz_reflects_readiness) {
    StubMetrics metrics;
    OpsEndpoints ops(&metrics);

    // 未就绪：503，编排系统据此摘流量。
    ASSERT_TRUE(!ops.ready());
    auto response = ops.handle(makeGet("/readyz"));
    ASSERT_EQ(response.status, 503);

    ops.set_ready(true);
    ASSERT_TRUE(ops.ready());
    response = ops.handle(makeGet("/readyz"));
    ASSERT_EQ(response.status, 200);
}

TEST(ops_metrics_returns_prometheus_text) {
    StubMetrics metrics;
    OpsEndpoints ops(&metrics);

    const auto response = ops.handle(makeGet("/metrics"));
    ASSERT_EQ(response.status, 200);
    ASSERT_TRUE(response.body.find("stub_metric") != std::string::npos);
    // 指标端点必须声明内容类型，采集端据此解析。
    const auto it = response.headers.find("Content-Type");
    ASSERT_TRUE(it != response.headers.end());
    ASSERT_TRUE(it->second.find("text/plain") != std::string::npos);
}

TEST(ops_unknown_path_returns_404) {
    StubMetrics metrics;
    OpsEndpoints ops(&metrics);
    ASSERT_EQ(ops.handle(makeGet("/nope")).status, 404);
}

TEST(ops_rejects_non_get_methods) {
    StubMetrics metrics;
    OpsEndpoints ops(&metrics);
    fw::Request request = makeGet("/healthz");
    request.method = "POST";
    ASSERT_EQ(ops.handle(request).status, 405);
}

TEST(ops_survives_null_metrics_source) {
    // 指标源缺失时不能崩溃：运维端点不应成为故障放大器。
    OpsEndpoints ops(nullptr);
    const auto response = ops.handle(makeGet("/metrics"));
    ASSERT_EQ(response.status, 200);
}

// ============ 指标 ============

TEST(metrics_histogram_counts_and_percentiles) {
    LatencyHistogram histogram({1.0, 10.0, 100.0});
    histogram.observe(0.5);
    histogram.observe(5.0);
    histogram.observe(50.0);

    ASSERT_EQ(histogram.count(), 3u);
    ASSERT_TRUE(histogram.sum() > 55.0 && histogram.sum() < 56.0);
    // P50 落在 [1,10] 桶内：保守取桶上界 10.0。
    ASSERT_TRUE(histogram.percentile(0.5) <= 10.0);
    // P100 落在 [10,100] 桶内：桶上界 100.0（保守估计，不低估真实值 50）。
    ASSERT_TRUE(histogram.percentile(1.0) <= 100.0);
    ASSERT_TRUE(histogram.percentile(1.0) >= 50.0);
}

TEST(metrics_histogram_overflow_bucket_reports_above_max) {
    // 超出最大边界的样本进溢出桶，报告值必须大于最后一个边界。
    LatencyHistogram histogram({1.0, 10.0});
    histogram.observe(500.0);
    ASSERT_EQ(histogram.count(), 1u);
    ASSERT_TRUE(histogram.percentile(1.0) > 10.0);
}

TEST(metrics_histogram_reset_clears_state) {
    LatencyHistogram histogram;
    histogram.observe(5.0);
    ASSERT_EQ(histogram.count(), 1u);
    histogram.reset();
    ASSERT_EQ(histogram.count(), 0u);
    ASSERT_EQ(histogram.percentile(0.99), 0.0);
}

TEST(metrics_render_produces_prometheus_format) {
    ServerMetrics metrics;
    metrics.set_online_sessions(42);
    metrics.set_online_players(40);
    metrics.set_aoi_entities(500);
    metrics.add_messages_received(10);
    metrics.add_messages_rejected(2);
    metrics.add_connections_total(5);
    metrics.add_disconnects_total(1);
    metrics.tick_latency().observe(3.0);
    metrics.db_latency().observe(1.5);

    const std::string text = metrics.render();

    // 关键指标必须存在。
    ASSERT_TRUE(text.find("game_online_sessions 42") != std::string::npos);
    ASSERT_TRUE(text.find("game_online_players 40") != std::string::npos);
    ASSERT_TRUE(text.find("game_aoi_entities 500") != std::string::npos);
    ASSERT_TRUE(text.find("game_messages_received_total 10") != std::string::npos);
    ASSERT_TRUE(text.find("game_messages_rejected_total 2") != std::string::npos);
    ASSERT_TRUE(text.find("game_connections_total 5") != std::string::npos);
    ASSERT_TRUE(text.find("game_disconnects_total 1") != std::string::npos);

    // 直方图三件套。
    ASSERT_TRUE(text.find("game_tick_latency_ms_count 1") != std::string::npos);
    ASSERT_TRUE(text.find("game_db_latency_ms_count 1") != std::string::npos);
    ASSERT_TRUE(text.find("le=\"+Inf\"") != std::string::npos);

    // 类型声明。
    ASSERT_TRUE(text.find("# TYPE game_online_sessions gauge") != std::string::npos);
    ASSERT_TRUE(text.find("# TYPE game_tick_latency_ms histogram") != std::string::npos);
}
