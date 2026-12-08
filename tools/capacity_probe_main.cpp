// 容量探针入口：500 人同屏容量门禁（方案 2.2 / 6.1）。
//
// 用法：
//   game-capacity-probe --players 500 --duration 30 --moves 1
//
// 输出 JSON 结果到 stdout，退出码 0 表示达标，1 表示未达标。
// CI 用它做容量门禁：tick P99 < 16.6ms、广播 P99 < 50ms、零崩溃。

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "capacity_probe.hpp"

namespace {

long long argumentValue(int argc, char** argv, const std::string& name, long long fallback) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (name == argv[i]) {
            return std::strtoll(argv[i + 1], nullptr, 10);
        }
    }
    return fallback;
}

std::string stringArgument(int argc, char** argv, const std::string& name,
                           const std::string& fallback) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (name == argv[i]) return argv[i + 1];
    }
    return fallback;
}

} // namespace

int main(int argc, char** argv) {
    game::tools::CapacityConfig config;
    config.virtual_players = static_cast<std::size_t>(
        argumentValue(argc, argv, "--players", static_cast<long long>(config.virtual_players)));
    const auto duration_seconds = argumentValue(argc, argv, "--duration", 30);
    config.duration = std::chrono::seconds(duration_seconds > 0 ? duration_seconds : 30);
    config.ticks_per_second = static_cast<std::uint32_t>(
        argumentValue(argc, argv, "--ticks", static_cast<long long>(config.ticks_per_second)));
    config.moves_per_second = static_cast<std::size_t>(
        argumentValue(argc, argv, "--moves", static_cast<long long>(config.moves_per_second)));
    config.database_path =
        stringArgument(argc, argv, "--db", config.database_path);

    // 恢复演练模式：只产生带玩家数据的真实存档，不跑容量门禁判定。
    // 用少量玩家/短时长即可；退出码 0 表示存档已生成。
    if (stringArgument(argc, argv, "--seed-only", "") == "1") {
        config.duration = std::chrono::seconds(2);
        config.virtual_players = static_cast<std::size_t>(
            argumentValue(argc, argv, "--players", static_cast<long long>(config.virtual_players)));
        config.moves_per_second = 0;
        const auto seeded = game::tools::run_capacity_probe(config);
        if (!seeded.error.empty()) {
            std::fprintf(stderr, "[seed] %s\n", seeded.error.c_str());
            return 1;
        }
        std::printf("SEED_OK db=%s players=%zu\n", config.database_path.c_str(),
                    seeded.logged_in);
        return seeded.logged_in > 0 ? 0 : 1;
    }

    const auto result = game::tools::run_capacity_probe(config);

    std::printf("{\n");
    std::printf("  \"ok\": %s,\n", result.ok ? "true" : "false");
    std::printf("  \"players\": %zu,\n", config.virtual_players);
    std::printf("  \"duration_seconds\": %lld,\n",
                static_cast<long long>(config.duration.count()));
    std::printf("  \"logged_in\": %zu,\n", result.logged_in);
    std::printf("  \"move_updates\": %llu,\n",
                static_cast<unsigned long long>(result.move_updates));
    std::printf("  \"failed_frames\": %llu,\n",
                static_cast<unsigned long long>(result.failed_frames));
    std::printf("  \"tick_p50_ms\": %.3f,\n", result.tick_p50_ms);
    std::printf("  \"tick_p99_ms\": %.3f,\n", result.tick_p99_ms);
    std::printf("  \"broadcast_p99_ms\": %.3f,\n", result.broadcast_p99_ms);
    std::printf("  \"move_rtt_p99_ms\": %.3f,\n", result.move_rtt_p99_ms);
    std::printf("  \"bytes_sent\": %llu,\n",
                static_cast<unsigned long long>(result.bytes_sent));
    std::printf("  \"bytes_received\": %llu,\n",
                static_cast<unsigned long long>(result.bytes_received));
    std::printf("  \"peak_rss_mb\": %.1f,\n", result.peak_rss_mb);
    std::printf("  \"cpu_core_seconds\": %.2f,\n", result.cpu_core_seconds);
    std::printf("  \"tick_within_budget\": %s,\n",
                result.tick_within_budget ? "true" : "false");
    std::printf("  \"broadcast_within_budget\": %s,\n",
                result.broadcast_within_budget ? "true" : "false");
    std::printf("  \"tick_buckets\": [");
    for (std::size_t i = 0; i < result.tick_bucket_counts.size(); ++i) {
        if (i > 0) std::printf(", ");
        if (i < result.tick_bucket_boundaries.size()) {
            std::printf("{\"le\":%.1f,\"n\":%llu}", result.tick_bucket_boundaries[i],
                        static_cast<unsigned long long>(result.tick_bucket_counts[i]));
        } else {
            std::printf("{\"le\":\"+Inf\",\"n\":%llu}",
                        static_cast<unsigned long long>(result.tick_bucket_counts[i]));
        }
    }
    std::printf("],\n");
    std::printf("  \"error\": \"%s\"\n", result.error.c_str());
    std::printf("}\n");
    std::fflush(stdout);

    if (!result.error.empty()) {
        std::fprintf(stderr, "[capacity] %s\n", result.error.c_str());
    }
    return result.ok ? 0 : 1;
}
