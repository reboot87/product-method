#include <atomic>
#include <chrono>
#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "framework/net/envelope.hpp"
#include "framework/net/net_backend.hpp"
#include "framework/net/transport.hpp"
#include "framework/sdk/api_client.hpp"

namespace {

using Clock = std::chrono::steady_clock;

struct Options {
    std::string backend = "native";
    std::chrono::seconds duration{30};
    int requests = 5000;
    int port = 19100;
    int threads = 8;
};

bool parse_int(const std::string& text, int& out) {
    char* end = nullptr;
    const long value = std::strtol(text.c_str(), &end, 10);
    if (end == text.c_str() || *end != '\0' || value <= 0 || value > 1000000) {
        return false;
    }
    out = static_cast<int>(value);
    return true;
}

bool parse_options(int argc, char** argv, Options& options) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg.rfind("--backend=", 0) == 0) {
            options.backend = arg.substr(10);
        } else if (arg.rfind("--duration=", 0) == 0) {
            int value = 0;
            if (!parse_int(arg.substr(11), value)) return false;
            options.duration = std::chrono::seconds(value);
        } else if (arg.rfind("--requests=", 0) == 0) {
            if (!parse_int(arg.substr(11), options.requests)) return false;
        } else if (arg.rfind("--port=", 0) == 0) {
            if (!parse_int(arg.substr(7), options.port)) return false;
        } else if (arg.rfind("--threads=", 0) == 0) {
            if (!parse_int(arg.substr(10), options.threads)) return false;
        } else {
            return false;
        }
    }
    return options.backend == "native" || options.backend == "asio";
}

std::size_t count_entries(const char* path) {
    DIR* dir = ::opendir(path);
    if (dir == nullptr) return 0;
    std::size_t count = 0;
    while (::readdir(dir) != nullptr) ++count;
    ::closedir(dir);
    return count >= 2 ? count - 2 : 0;  // 排除 . 和 ..
}

long rss_kb() {
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line)) {
        if (line.rfind("VmRSS:", 0) != 0) continue;
        const auto pos = line.find_first_of("0123456789");
        if (pos == std::string::npos) return -1;
        return std::strtol(line.c_str() + pos, nullptr, 10);
    }
    return -1;
}

struct Resources {
    std::size_t fds;
    std::size_t threads;
    long rss_kb;
};

Resources sample_resources() {
    return {count_entries("/proc/self/fd"), count_entries("/proc/self/task"),
            rss_kb()};
}

}  // namespace

// 短时稳定性探针：固定端口 + 多线程并发请求，统计零失败与资源增长。
// 由 tools/stability_gate.sh 在 CI 里对 native/asio 各调用一次。
int main(int argc, char** argv) {
    Options options;
    if (!parse_options(argc, argv, options)) {
        std::cerr << "用法: stability_probe --backend=native|asio "
                     "[--duration=秒 --requests=次 --port=端口 --threads=数]\n";
        return 2;
    }
    fw::set_net_backend(options.backend == "asio" ? fw::NetBackend::Asio
                                                  : fw::NetBackend::Native);

    fw::Server server([](const fw::Request&) {
        return fw::Response::json(
            200,
            fw::ApiEnvelope::success(fw::Json(R"({"stable":true})"))
                .to_json()
                .dump());
    });
    const std::string endpoint =
        "tcp://127.0.0.1:" + std::to_string(options.port);
    std::string error;
    if (!server.listen(endpoint, &error)) {
        std::cerr << "listen " << endpoint << " 失败: " << error << '\n';
        return 2;
    }

    const auto started = Clock::now();
    const auto deadline = started + options.duration;
    const Resources before = sample_resources();
    std::atomic<long> succeeded{0};
    std::atomic<long> failed{0};
    std::atomic<long> timed_out{0};
    std::atomic<int> error_reports{0};

    std::vector<std::thread> workers;
    workers.reserve(static_cast<std::size_t>(options.threads));
    for (int i = 0; i < options.threads; ++i) {
        workers.emplace_back([&] {
            auto client = fw::ApiClient::from_endpoint(endpoint, "dev-token");
            if (!client.ok()) {
                failed.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            // 两个条件都必须满足才停：跑满时长且达到最低请求数，
            // 否则 5000 次请求 1 秒就打完，根本测不出持续性稳定性。
            // 失败早停避免服务端异常时每个请求等 2s 超时拖到 CI 超时。
            while ((Clock::now() < deadline ||
                    succeeded.load(std::memory_order_relaxed) +
                            failed.load(std::memory_order_relaxed) <
                        options.requests) &&
                   failed.load(std::memory_order_relaxed) < 50) {
                auto result = client.value()->get(
                    "/api/ping",
                    fw::CallContext{.timeout = std::chrono::seconds(2),
                                    .cancel = nullptr});
                if (result.ok()) {
                    succeeded.fetch_add(1, std::memory_order_relaxed);
                } else {
                    failed.fetch_add(1, std::memory_order_relaxed);
                    if (result.error().code == fw::ErrorCode::Timeout) {
                        timed_out.fetch_add(1, std::memory_order_relaxed);
                    }
                    if (error_reports.fetch_add(1, std::memory_order_relaxed) < 5) {
                        std::cerr << "[error] " << result.error().message << '\n';
                    }
                }
            }
        });
    }
    for (auto& worker : workers) worker.join();

    const Resources after = sample_resources();
    server.stop();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        Clock::now() - started);

    const auto fd_growth =
        static_cast<long>(after.fds) - static_cast<long>(before.fds);
    const auto thread_growth =
        static_cast<long>(after.threads) - static_cast<long>(before.threads);
    const auto rss_growth = after.rss_kb - before.rss_kb;

    std::cout << "backend=" << options.backend
              << " elapsed_ms=" << elapsed.count()
              << " ok=" << succeeded.load() << " failed=" << failed.load()
              << " timeout=" << timed_out.load() << " fd=" << before.fds
              << "->" << after.fds << " threads=" << before.threads << "->"
              << after.threads << " rss_kb=" << before.rss_kb << "->"
              << after.rss_kb << '\n';

    bool stable = true;
    if (failed.load() != 0) {
        std::cerr << "[FAILED] 请求失败数 " << failed.load() << '\n';
        stable = false;
    }
    if (fd_growth > 32) {
        std::cerr << "[FAILED] fd 增长 " << fd_growth << " 超过阈值 32\n";
        stable = false;
    }
    if (thread_growth > 16) {
        std::cerr << "[FAILED] 线程增长 " << thread_growth
                  << " 超过阈值 16\n";
        stable = false;
    }
    if (rss_growth > 65536) {
        std::cerr << "[FAILED] RSS 增长 " << rss_growth
                  << " KB 超过阈值 64MB\n";
        stable = false;
    }
    std::cout << (stable ? "ALL_PASS\n" : "FAILED\n");
    return stable ? 0 : 1;
}
