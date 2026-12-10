#include "capacity_probe.hpp"

#include "framework/core/signals.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <numeric>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <psapi.h>
using socket_t = SOCKET;
constexpr socket_t kInvalidSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
constexpr socket_t kInvalidSocket = -1;
#endif

#include "game/apps/game_server.hpp"
#include "game/protocol/protocol.hpp"

namespace game::tools {
namespace {

using clock = std::chrono::steady_clock;

// 帧长度上限，与 fw::LengthPrefixedJsonCodec 一致（16MB）。
constexpr std::uint32_t kMaxFrameBytes = 16u * 1024u * 1024u;
constexpr std::size_t kRecvChunk = 4096;
constexpr int kPollTimeoutMs = 5;
constexpr std::size_t kRttSampleCap = 100000;

struct WsaInit {
    bool ok{true};
    WsaInit() {
#ifdef _WIN32
        WSADATA data{};
        ok = WSAStartup(MAKEWORD(2, 2), &data) == 0;
#endif
    }
    ~WsaInit() {
#ifdef _WIN32
        if (ok) WSACleanup();
#endif
    }
};

void set_nonblocking(socket_t fd) {
#ifdef _WIN32
    unsigned long mode = 1;
    (void)ioctlsocket(fd, static_cast<int>(FIONBIO), &mode);
#else
    const int flags = fcntl(fd, F_GETFL, 0);
    (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
#endif
}

void close_socket(socket_t fd) noexcept {
#ifdef _WIN32
    closesocket(fd);
#else
    close(fd);
#endif
}

std::string make_frame(const std::string& payload) {
    std::string out;
    out.reserve(4 + payload.size());
    const auto n = static_cast<std::uint32_t>(payload.size());
    out.push_back(static_cast<char>((n >> 24) & 0xFF));
    out.push_back(static_cast<char>((n >> 16) & 0xFF));
    out.push_back(static_cast<char>((n >> 8) & 0xFF));
    out.push_back(static_cast<char>(n & 0xFF));
    out.append(payload);
    return out;
}

bool take_frame(std::string& buffer, std::string* payload, std::string* error) {
    if (buffer.size() < 4) return false;
    const auto b = reinterpret_cast<const unsigned char*>(buffer.data());
    const std::uint32_t n =
        (static_cast<std::uint32_t>(b[0]) << 24) |
        (static_cast<std::uint32_t>(b[1]) << 16) |
        (static_cast<std::uint32_t>(b[2]) << 8) |
        static_cast<std::uint32_t>(b[3]);
    if (n > kMaxFrameBytes) {
        *error = "帧长度超过上限";
        buffer.clear();
        return false;
    }
    if (buffer.size() < 4 + static_cast<std::size_t>(n)) return false;
    *payload = buffer.substr(4, n);
    buffer.erase(0, 4 + static_cast<std::size_t>(n));
    return true;
}

// 虚拟玩家状态机。
struct VirtualPlayer {
    socket_t fd{kInvalidSocket};
    std::string rx;
    bool login_sent{false};
    bool logged_in{false};
    std::uint64_t player_id{0};
    clock::time_point next_move_at{};
    // 自己发出的 move.request 发起时刻，用于算端到端 RTT。
    bool move_pending{false};
    clock::time_point pending_at{};
};

double percentile(std::vector<double> values, double p) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const auto index = std::min<std::size_t>(
        values.size() - 1,
        static_cast<std::size_t>(p * static_cast<double>(values.size() - 1)));
    return values[index];
}

std::string locate_config_directory() {
    namespace fs = std::filesystem;
    fs::path current = fs::current_path();
    for (int i = 0; i < 8; ++i) {
        const fs::path candidate = current / "config" / "game";
        if (fs::exists(candidate / "classes.json")) return candidate.string();
        if (!current.has_parent_path() || current.parent_path() == current) break;
        current = current.parent_path();
    }
    return {};
}

// 真实进程资源采样：峰值常驻内存与 CPU 核·秒。
// Windows 用 GetProcessMemoryInfo/GetProcessTimes，Linux 用 rusage/clock。
struct ResourceUsage {
    double peak_rss_mb{0.0};
    double cpu_core_seconds{0.0};
};

ResourceUsage sample_resource_usage() {
    ResourceUsage usage;
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS counters{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) {
        usage.peak_rss_mb = static_cast<double>(counters.PeakWorkingSetSize) /
                            (1024.0 * 1024.0);
    }
    FILETIME create{}, exit{}, kernel{}, user{};
    if (GetProcessTimes(GetCurrentProcess(), &create, &exit, &kernel, &user)) {
        const auto to_seconds = [](const FILETIME& time) {
            return (static_cast<double>(time.dwHighDateTime) * 4294967296.0 +
                    static_cast<double>(time.dwLowDateTime)) /
                   10000000.0;
        };
        usage.cpu_core_seconds = to_seconds(kernel) + to_seconds(user);
    }
#else
    rusage usage_info{};
    if (getrusage(RUSAGE_SELF, &usage_info) == 0) {
        usage.peak_rss_mb = static_cast<double>(usage_info.ru_maxrss) / 1024.0; // KB -> MB
        usage.cpu_core_seconds = static_cast<double>(usage_info.ru_utime.tv_sec) +
                                 static_cast<double>(usage_info.ru_stime.tv_sec) +
                                 static_cast<double>(usage_info.ru_utime.tv_usec) / 1000000.0 +
                                 static_cast<double>(usage_info.ru_stime.tv_usec) / 1000000.0;
    }
#endif
    return usage;
}

} // namespace

CapacityResult run_capacity_probe(const CapacityConfig& config) {
    CapacityResult result;
    // 500 连接下服务端会主动关闭部分连接；向已关闭的 socket send() 会触发
    // SIGPIPE，默认动作是杀死进程（CTest 表现为 SegFault），必须显式忽略。
    fw::ignore_sigpipe();
    WsaInit wsa;
    if (!wsa.ok) {
        result.error = "Winsock 初始化失败";
        return result;
    }

    // 1) 进程内启动真实服务端。
    game::apps::ServerConfig server_config;
    server_config.listen_endpoint = "tcp://127.0.0.1:" + std::to_string(config.port);
    server_config.config_directory = locate_config_directory();
    server_config.database_path = config.database_path;
    server_config.ticks_per_second = config.ticks_per_second;
    // 容量测试所有连接来自 127.0.0.1：必须放开每 IP 限制，否则 8 个之后全被拒。
    server_config.rate_limit.max_connections_per_ip = config.virtual_players + 1;
    server_config.rate_limit.max_messages_per_window = 4096;
    server_config.max_connections = config.virtual_players + 16;

    game::apps::GameServer server(server_config);
    auto started = server.start();
    if (!started.ok()) {
        result.error = "服务端启动失败: " + started.error().message;
        return result;
    }
    std::thread accept_thread([&server] { server.run(); });
    struct ServerGuard {
        game::apps::GameServer& server;
        std::thread& thread;
        ~ServerGuard() {
            server.stop();
            if (thread.joinable()) thread.join();
        }
    } guard{server, accept_thread};

    const std::string endpoint = server.endpoint();
    const auto colon = endpoint.rfind(':');
    if (colon == std::string::npos) {
        result.error = "服务端端点无效: " + endpoint;
        return result;
    }
    const std::uint16_t port = static_cast<std::uint16_t>(std::stoul(endpoint.substr(colon + 1)));

    // 2) 建立全部虚拟连接（非阻塞 connect）。
    std::vector<VirtualPlayer> players(config.virtual_players);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    for (auto& player : players) {
        player.fd = socket(AF_INET, SOCK_STREAM, 0);
        if (player.fd == kInvalidSocket) continue;
        set_nonblocking(player.fd);
        (void)connect(player.fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
    }

    // 3) poll 事件循环。
    const auto deadline = clock::now() + config.duration;
    std::vector<double> rtt_samples;
    rtt_samples.reserve(config.virtual_players * 4);
    std::uint64_t bytes_sent = 0;
    std::uint64_t bytes_received = 0;

    const auto move_payload = [](double x, double y) {
        fw::Json payload = fw::Json::Object{};
        payload["target_x"] = fw::Json(x);
        payload["target_y"] = fw::Json(y);
        fw::Json envelope = fw::Json::Object{};
        envelope["t"] = fw::Json(std::string("move.request"));
        envelope["seq"] = fw::Json(static_cast<double>(0));
        envelope["d"] = payload;
        return make_frame(envelope.dump());
    };
    const auto login_frame = [](std::size_t index) {
        fw::Json payload = fw::Json::Object{};
        payload["account"] = fw::Json(std::string("capacity_player_") + std::to_string(index));
        payload["token"] = fw::Json(std::string("capacity_token_") + std::to_string(index));
        fw::Json envelope = fw::Json::Object{};
        envelope["t"] = fw::Json(std::string("session.login"));
        envelope["seq"] = fw::Json(static_cast<double>(1));
        envelope["d"] = payload;
        return make_frame(envelope.dump());
    };
    // server 不强制握手：登录消息即可。首次连接后立刻登录。
    const auto login_bytes = std::vector<std::string>([&] {
        std::vector<std::string> out;
        out.reserve(config.virtual_players);
        for (std::size_t i = 0; i < config.virtual_players; ++i) out.push_back(login_frame(i));
        return out;
    }());

    std::vector<pollfd> pfds;
    pfds.reserve(players.size());
    for (std::size_t i = 0; i < players.size(); ++i) {
        pfds.push_back(pollfd{players[i].fd, POLLIN | POLLOUT, 0});
    }

    while (clock::now() < deadline) {
        // 构造 poll 集合：只监听仍有效的连接。
        pfds.clear();
        for (auto& player : players) {
            if (player.fd == kInvalidSocket) continue;
            pfds.push_back(pollfd{player.fd, POLLIN | POLLOUT, 0});
        }
        if (pfds.empty()) break;
#ifdef _WIN32
        (void)WSAPoll(pfds.data(), static_cast<ULONG>(pfds.size()), kPollTimeoutMs);
#else
        (void)::poll(pfds.data(), pfds.size(), kPollTimeoutMs);
#endif

        // fd -> 玩家下标：避免每个事件都线性扫描 500 个玩家（O(n²) 自旋）。
        std::unordered_map<socket_t, std::size_t> fd_to_player;
        fd_to_player.reserve(players.size());
        for (std::size_t i = 0; i < players.size(); ++i) {
            if (players[i].fd != kInvalidSocket) fd_to_player[players[i].fd] = i;
        }

        for (const auto& event : pfds) {
            const auto found = fd_to_player.find(event.fd);
            if (found == fd_to_player.end()) continue;
            VirtualPlayer* player = &players[found->second];

            if (event.revents & (POLLERR | POLLNVAL | POLLHUP)) {
                close_socket(player->fd);
                player->fd = kInvalidSocket;
                ++result.failed_frames;
                continue;
            }

            // 连接建立后发送登录（只发一次，POLLOUT 就绪）。
            if (!player->login_sent && (event.revents & POLLOUT)) {
                player->login_sent = true;
                const std::size_t index = static_cast<std::size_t>(player - players.data());
                const std::string& frame = login_bytes[index];
#ifdef _WIN32
                const int sent = send(player->fd, frame.data(), static_cast<int>(frame.size()), 0);
#else
                const auto sent = send(player->fd, frame.data(), frame.size(), 0);
#endif
                if (sent > 0) bytes_sent += static_cast<std::uint64_t>(sent);
                player->next_move_at = clock::now() + std::chrono::seconds(1);
            }

            // 读帧。
            if (event.revents & POLLIN) {
                std::array<char, kRecvChunk> buffer{};
#ifdef _WIN32
                const int received = recv(player->fd, buffer.data(), static_cast<int>(buffer.size()), 0);
#else
                const auto received = ::recv(player->fd, buffer.data(), buffer.size(), 0);
#endif
                if (received > 0) {
                    bytes_received += static_cast<std::uint64_t>(received);
                }
                if (received <= 0) {
                    close_socket(player->fd);
                    player->fd = kInvalidSocket;
                    ++result.failed_frames;
                    continue;
                }
                player->rx.append(buffer.data(), static_cast<std::size_t>(received));
                std::string payload;
                std::string error;
                while (take_frame(player->rx, &payload, &error)) {
                    if (!error.empty()) {
                        ++result.failed_frames;
                        break;
                    }
                    auto parsed = fw::SessionMessage::from_json(payload);
                    if (!parsed.ok()) {
                        ++result.failed_frames;
                        continue;
                    }
                    const auto& message = parsed.value();
                    if (message.type == "session.login_result") {
                        if (!player->logged_in) {
                            player->logged_in = true;
                            if (message.data.has("player_id")) {
                                player->player_id = message.data.at("player_id").as_uint();
                            }
                            ++result.logged_in;
                        }
                    } else if (message.type == "move.update" ||
                               message.type == "move.snapshot") {
                        // 批量快照里每个实体算一次更新；顺带找自己的实体算 RTT。
                        if (message.type == "move.snapshot" &&
                            message.data.has("entity_ids") &&
                            message.data.at("entity_ids").is_array()) {
                            const auto& ids = message.data.at("entity_ids").as_array();
                            result.move_updates += ids.size();
                            if (player->move_pending) {
                                for (const auto& id : ids) {
                                    if (id.is_number() && id.as_uint() == player->player_id) {
                                        const auto elapsed = clock::now() - player->pending_at;
                                        if (rtt_samples.size() < kRttSampleCap) {
                                            rtt_samples.push_back(
                                                std::chrono::duration<double, std::milli>(
                                                    elapsed).count());
                                        }
                                        player->move_pending = false;
                                        break;
                                    }
                                }
                            }
                        } else {
                            ++result.move_updates;
                            if (player->move_pending && message.data.has("entity_id") &&
                                message.data.at("entity_id").as_uint() == player->player_id) {
                                const auto elapsed = clock::now() - player->pending_at;
                                if (rtt_samples.size() < kRttSampleCap) {
                                    rtt_samples.push_back(
                                        std::chrono::duration<double, std::milli>(elapsed).count());
                                }
                                player->move_pending = false;
                            }
                        }
                    }
                }
            }

            // 周期性发移动请求，制造广播负载。
            if (player->logged_in && clock::now() >= player->next_move_at) {
                const std::size_t index = static_cast<std::size_t>(player - players.data());
                // 分散目标点，让 AOI 网格与广播路径都在真实负载下运行。
                const double tx = static_cast<double>(index % 200);
                const double ty = static_cast<double>((index / 200) % 200);
                const std::string frame = move_payload(tx, ty);
#ifdef _WIN32
                const int sent = send(player->fd, frame.data(), static_cast<int>(frame.size()), 0);
#else
                const auto sent = send(player->fd, frame.data(), frame.size(), 0);
#endif
                if (sent > 0) bytes_sent += static_cast<std::uint64_t>(sent);
                player->move_pending = true;
                player->pending_at = clock::now();
                const auto interval = std::chrono::milliseconds(
                    config.moves_per_second == 0 ? 1000 : 1000 / config.moves_per_second);
                player->next_move_at = clock::now() + interval;
            }
        }
    }

    // 4) 清理连接。
    for (auto& player : players) {
        if (player.fd != kInvalidSocket) {
            close_socket(player.fd);
            player.fd = kInvalidSocket;
        }
    }

    // 5) 汇总服务端指标。
    result.connected = result.logged_in;
    result.tick_p99_ms = server.metrics().tick_latency().percentile(0.99);
    result.tick_p50_ms = server.metrics().tick_latency().percentile(0.50);
    result.broadcast_p99_ms = server.metrics().broadcast_latency().percentile(0.99);
    result.move_rtt_p99_ms = percentile(rtt_samples, 0.99);
    result.bytes_sent = bytes_sent;
    result.bytes_received = bytes_received;
    const auto resources = sample_resource_usage();
    result.peak_rss_mb = resources.peak_rss_mb;
    result.cpu_core_seconds = resources.cpu_core_seconds;
    result.tick_bucket_boundaries = server.metrics().tick_latency().boundaries();
    result.tick_bucket_counts = server.metrics().tick_latency().bucket_counts();
    // 验收口径 = 方案原文的「P99 < 阈值」：
    // 直方图 percentile() 返回桶上界（保守估计），当样本恰好落在 le=16.6 桶时
    // 会返回 16.6 而被严格小于判定误伤。这里按 P99 的定义直接判定：
    // 超过阈值的样本数不超过总数的 1%。这既忠实于原文，也不受桶上界影响。
    const auto tick_total = server.metrics().tick_latency().count();
    const auto broadcast_total = server.metrics().broadcast_latency().count();
    const auto tick_over = server.metrics().tick_latency().count_over(16.6);
    const auto broadcast_over = server.metrics().broadcast_latency().count_over(50.0);
    result.tick_within_budget = tick_total > 0 && tick_over * 100 <= tick_total;
    result.broadcast_within_budget = broadcast_total > 0 && broadcast_over * 100 <= broadcast_total;
    // 崩溃判定：进程走到这里即未崩溃；再要求零失败帧、达到足够在线数与样本。
    result.ok = result.logged_in >= config.virtual_players * 9 / 10 &&
                result.move_updates > 0 && result.failed_frames == 0 &&
                result.tick_within_budget && result.broadcast_within_budget;
    if (!result.ok) {
        result.error = "容量门禁未达标";
    }
    return result;
}

} // namespace game::tools
