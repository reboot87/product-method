#pragma once

// 容量探针：用单线程 poll 复用驱动大量 TCP 客户端，避免为每个虚拟玩家
// 起一个 I/O 线程（否则 500 人压测本身就会成为瓶颈，测不出服务端真实容量）。
//
// 协议与 fw::ISession 完全一致：
//   帧 = [4 字节大端长度][{"t":..,"seq":..,"d":..}]
//   session.login -> session.login_result -> move.request -> move.update
//
// 采集的指标：
//   * 服务端 /metrics 的 tick P99 / 广播 P99（通过内嵌 GameServer 直接读 metrics）；
//   * 端到端「移动请求 -> 收到终点 update」延迟（客户端侧计时）；
//   * 在线会话数、崩溃/异常退出。
//
// 不依赖 SDL，可在 CI 无显示器环境跑。

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace game::tools {

struct CapacityConfig {
    std::uint16_t port{0};                 // 0 = 由系统分配
    std::size_t virtual_players{500};
    std::chrono::seconds duration{30};      // 稳态压测时长
    std::uint32_t ticks_per_second{120};
    std::size_t moves_per_second{1};        // 每虚拟玩家每秒发起的移动次数
    // 存档路径。默认 ":memory:"（容量门禁用内存库，避免 DB IO 干扰指标）；
    // 恢复演练时可指定真实文件库，用来产生带玩家数据的存档。
    std::string database_path{":memory:"};
};

struct CapacityResult {
    bool ok{false};
    std::string error;
    std::size_t connected{0};
    std::size_t logged_in{0};
    std::uint64_t move_updates{0};
    std::uint64_t failed_frames{0};
    double tick_p99_ms{0.0};
    double tick_p50_ms{0.0};
    double broadcast_p99_ms{0.0};
    double move_rtt_p99_ms{0.0};
    // 诊断：tick 延迟直方图的桶计数（与 boundaries 一一对应，最后为溢出桶）。
    std::vector<double> tick_bucket_boundaries;
    std::vector<std::uint64_t> tick_bucket_counts;
    // 验收判定：tick P99 < 16.6ms、广播 P99 < 50ms、零崩溃。
    bool tick_within_budget{false};
    bool broadcast_within_budget{false};
    // 容量规划实测资源数据（不是估算，来自 send/recv 返回值与 OS 进程计数）。
    std::uint64_t bytes_sent{0};        // 探针进程发出的字节数
    std::uint64_t bytes_received{0};    // 探针进程收到的字节数
    double peak_rss_mb{0.0};            // 进程峰值常驻内存（MB）
    double cpu_core_seconds{0.0};       // 进程消耗的 CPU 核·秒
};

// 在进程内启动真实 GameServer，用 virtual_players 个复用连接压测 duration 时长。
// 返回采集结果；无论成功失败都不留下后台线程/监听端口。
CapacityResult run_capacity_probe(const CapacityConfig& config);

} // namespace game::tools
