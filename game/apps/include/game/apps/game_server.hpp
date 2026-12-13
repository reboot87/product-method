#pragma once

// 游戏服务端主体：组合根。
//
// 装配关系（方案 4 依赖方向）：
//   配置表（infrastructure） -> 领域规则（domain）
//   仓储（infrastructure）   -> 领域模型（domain）
//   逻辑帧 / 会话 / 分发（server）-> 协议契约（protocol）+ 领域
//   传输层（framework/net）  -> 只被组合根接触
//
// 本类是唯一允许同时看见「领域 + 传输 + 持久化」的地方——
// 其他层只见自己该见的那部分。这是分层架构的收口点。
//
// 线程模型：
//   * 主线程：跑逻辑帧循环（60 tick/s），帧内处理消息、结算规则；
//   * 网络线程：会话 I/O 线程（每连接一个），只负责收发；
//   * 两者通过队列解耦，逻辑处理始终单线程。

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include <unordered_map>
#include <vector>

#include "framework/net/http.hpp"
#include "framework/net/session_server.hpp"
#include "game/application/gameplay_use_cases.hpp"
#include "game/domain/pathfinding.hpp"
#include "game/domain/rng.hpp"
#include "game/domain/world_map.hpp"
#include "game/infrastructure/config_loader.hpp"
#include "game/infrastructure/sqlite_player_repository.hpp"
#include "game/server/aoi_broadcaster.hpp"
#include "game/server/audit_log.hpp"
#include "game/server/dispatcher.hpp"
#include "game/server/metrics.hpp"
#include "game/server/movement_system.hpp"
#include "game/server/ops_endpoints.hpp"
#include "game/server/session_registry.hpp"
#include "game/server/tick_loop.hpp"

namespace game::apps {

// 组合根同时使用应用层（game::server）与基础设施层（game::infrastructure）
// 的类型，这里显式限定避免歧义。
using game::server::RateLimitConfig;
using game::server::SessionRegistry;
using game::server::TickLoop;
using game::server::GameDispatcher;
using game::server::ServerMetrics;
using game::server::AuditLog;
using game::server::AoiBroadcaster;
using game::server::AoiBroadcastRequest;
using game::server::MovementState;
using game::server::MovementSystem;
using game::server::OutboundMessage;
using game::server::InboundMessage;
using game::server::PlayerRecord;
using game::infrastructure::GameConfig;
using game::server::SqlitePlayerRepository;

// 服务端配置。
struct ServerConfig {
    // 监听端点。端口 0 表示由系统分配（测试用）。
    std::string listen_endpoint{"tcp://127.0.0.1:0"};
    // 配置表目录。
    std::string config_directory{"config/game"};
    // 存档数据库路径。":memory:" 表示内存库（测试用）。
    std::string database_path{":memory:"};
    // 运维端点监听地址。空表示不启动（测试用）。
    // 格式 tcp://host:port。
    std::string ops_endpoint{};
    // 逻辑帧率。
    std::uint32_t ticks_per_second{60};
    // 速率限制。
    RateLimitConfig rate_limit;
    // 最大连接数。
    std::size_t max_connections{1024};
    // 心跳间隔/超时（毫秒）。测试可缩短以便快速验证超时踢线。
    // 0 表示使用服务端默认值。
    std::int64_t heartbeat_interval_ms{0};
    std::int64_t heartbeat_timeout_ms{0};
};

// 游戏服务端。
class GameServer {
public:
    explicit GameServer(ServerConfig config);
    ~GameServer();

    GameServer(const GameServer&) = delete;
    GameServer& operator=(const GameServer&) = delete;

    // 装配并启动：加载配置、打开存档、绑定用例、开始监听。
    // 失败返回错误，不进入运行态。
    fw::Result<void> start();

    // 运行主循环直到 stop()。逻辑帧在独立线程，主线程在此等待。
    void run();

    // 带外部停机谓词的运行循环：返回 true 时主动触发优雅停机。
    // 供进程入口把 signal handler 的 volatile sig_atomic_t 标志传进来——
    // signal handler 本身只置标志，不做锁/线程/IO 等非 async-signal-safe 操作。
    void run(const std::function<bool()>& stop_requested);

    // 停止：停止逻辑帧、关闭所有连接、关闭数据库。幂等。
    void stop();

    // 实际监听端点（端口 0 时为系统分配的���实端口）。
    std::string endpoint() const;

    // 当前在线会话数。
    std::size_t online_sessions() const;

    // 已认证玩家数。
    std::size_t online_players() const;

    // 已处理消息数。
    std::uint64_t handled_messages() const;

    // 逻辑帧循环（供集成测试驱动）。
    TickLoop& tick_loop() noexcept { return tick_loop_; }

    // 会话注册表（供集成测试查询）。
    SessionRegistry& sessions() noexcept { return sessions_; }

    // 指标（供运维抓取与集成测试断言）。
    ServerMetrics& metrics() noexcept { return metrics_; }

    // 审计日志（经济行为的不可篡改记录）。
    AuditLog& audit() noexcept { return audit_; }

    // AOI 广播器。
    AoiBroadcaster& aoi() noexcept { return aoi_; }

    // 运维端点处理器（健康检查与指标）。
    game::server::OpsEndpoints& ops() noexcept { return ops_; }

private:
    // 绑定业务用例。
    void bindHandlers();
    // 从已加载的配置表装配应用用例层与演示世界。
    void install_gameplay();
    // 预序列化 map.snapshot 载荷（登录时直接推送）。
    void build_map_snapshot();
    // 把用例产出通知路由给请求方/目标玩家/在线玩家。
    void emit_notifications(game::server::DispatchContext& ctx,
                            const std::vector<game::application::Notification>& notifications,
                            std::uint64_t player_id);
    // 登录后下发完整玩法快照。
    void push_login_snapshots(game::server::DispatchContext& ctx,
                              const PlayerRecord& record);
    // 关键事件同步落库。
    void persist_player(const PlayerRecord& record);
    // 逐帧推进权威移动并广播位置更新。
    void advance_movements(TickLoop::TickContext& ctx);
    // 逐帧推进怪物 AI 并把玩法通知路由到各会话。
    void advance_monsters(TickLoop::TickContext& ctx);
    // 把逐帧玩法通知按目标路由（定向/全体）。
    void emit_tick_notifications(TickLoop::TickContext& ctx,
                                 const std::vector<game::application::Notification>& notifications);
    // 把实体位置放入异步落库队列（逻辑帧只入队，DB IO 在独立线程）。
    void persist_position(std::uint64_t player_id, double x, double y);
    // 异步落库线程：批量消费位置更新队列并写 SQLite。
    void persistence_loop();
    // 停止并排空落库线程（幂等，必须在 repository_ 释放前调用）。
    void stop_persistence();
    // 处理安全违规：写审计并登记待断线的会话（在逻辑线程收集）。
    void record_violation(std::uint64_t session_id, const std::string& reason);
    // 把本帧登记的违规会话从服务端断开（帧末执行，避免逻辑线程持锁做 IO）。
    void flush_disconnects();
    // 刷新在线数/AOI 实体数等瞬时指标。
    void refresh_gauges();

    ServerConfig config_;

    // 配置与规则。
    GameConfig game_config_;

    // 应用用例层：随机源与运行时状态由组合根持有。
    std::unique_ptr<game::domain::Rng> gameplay_rng_;
    std::unique_ptr<game::application::GameplayUseCases> gameplay_;

    // 持久化。
    std::unique_ptr<SqlitePlayerRepository> repository_;

    // 可观测性。
    ServerMetrics metrics_;
    AuditLog audit_;

    // AOI 广播。
    AoiBroadcaster aoi_;

    // 运维端点。
    game::server::OpsEndpoints ops_;

    // 运维 HTTP 服务（可选）。
    std::unique_ptr<fw::HttpServer> ops_server_;

    // 会话与逻辑。
    SessionRegistry sessions_;
    TickLoop tick_loop_;
    GameDispatcher dispatcher_;
    // 权威运行时位置：逻辑帧单线程访问。
    MovementSystem movements_;

    // 完整地图 + 服务端权威 A*：地图由 config/game/map.json 加载，
    // Pathfinder 持有 NavGrid 的共享句柄（地图变更自动使旧缓存失效）。
    game::domain::WorldMap world_map_;
    std::unique_ptr<game::domain::Pathfinder> pathfinder_;
    // map.snapshot 只需在登录时下发；预序列化一次，避免 500 人登录时
    // 每次都重新构造 16 条矩形的 JSON 数组。
    std::string map_snapshot_payload_;
    // 本帧剩余 A* 扩展预算（由 tick_action 前重置，handler 内消费）。
    int path_budget_remaining_{game::server::kServerPathBudgetPerTick};

    // 传输。
    std::unique_ptr<fw::IServerSessionListener> listener_;
    // 会话 ID -> 会话对象（供服务端主动推送）。
    std::unordered_map<std::uint64_t, std::shared_ptr<fw::IServerSession>> live_sessions_;
    std::mutex sessions_map_mutex_;
    // 本帧待断开的会话（逻辑线程收集，帧末统一处理）。
    std::vector<std::uint64_t> pending_disconnects_;
    // 广播轮转游标：500 人同屏时把广播开销摊到多帧，保持 tick 延迟有界。
    std::size_t broadcast_cursor_{0};

    // 异步落库队列：逻辑帧只入队，独立线程批量写库，避免 SQLite IO 阻塞 tick。
    struct PendingPosition {
        std::uint64_t player_id{0};
        double x{0.0};
        double y{0.0};
    };
    std::mutex persistence_mutex_;
    std::condition_variable persistence_cv_;
    std::vector<PendingPosition> pending_positions_;
    std::thread persistence_thread_;
    std::atomic<bool> persistence_stopping_{false};

    // 运行状态。
    std::atomic<bool> running_{false};
    std::atomic<bool> stopping_{false};
};

} // namespace game::apps
