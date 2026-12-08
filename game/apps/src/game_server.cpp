#include "game/apps/game_server.hpp"

#include <algorithm>
#include <chrono>
#include <thread>

#include "game/protocol/protocol.hpp"
#include "game/server/constants.hpp"

namespace game::apps {

using namespace game::server;

namespace {

// 当前时刻（毫秒，自纪元起）：审计记录的时间戳。
std::int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// 玩家 ID 生成器：服务端分配，客户端不可自选。
std::uint64_t nextPlayerId(std::uint64_t& counter) {
    // 起始值避开 0（0 表示无效 ID）。
    if (counter == 0) counter = game::server::kFirstPlayerId;
    return ++counter;
}

} // namespace

GameServer::GameServer(ServerConfig config)
    : config_(std::move(config)),
      metrics_(),
      ops_(&metrics_),
      sessions_(config_.rate_limit),
      tick_loop_(TickConfig{config_.ticks_per_second, game::server::kMaxOutboundPerTick,
                          game::server::kMaxInboundPerTick}),
      dispatcher_(&sessions_, &tick_loop_),
      movements_(game::server::kDefaultMoveSpeedPerSecond, config_.ticks_per_second) {}

GameServer::~GameServer() { stop(); }

fw::Result<void> GameServer::start() {
    if (running_.exchange(true, std::memory_order_acq_rel)) {
        return fw::make_error(fw::ErrorCode::AlreadyExists, "服务端已在运行");
    }
    stopping_.store(false, std::memory_order_release);

    // 1) 加载配置表：缺字段或非法引用直接启动失败，不带病运行。
    auto config = game::infrastructure::loadGameConfig(config_.config_directory);
    if (!config.ok()) {
        running_.store(false, std::memory_order_release);
        return fw::make_error(config.error().code, config.error().message);
    }
    game_config_ = config.value();

    // 2) 打开存档库（含 schema 迁移）。
    auto repository = game::server::SqlitePlayerRepository::open(config_.database_path);
    if (!repository.ok()) {
        running_.store(false, std::memory_order_release);
        return fw::make_error(repository.error().code, repository.error().message);
    }
    repository_ = std::move(repository.value());

    // 2a) 启动异步落库线程：逻辑帧只入队，DB IO 在独立线程批量执行。
    persistence_stopping_.store(false, std::memory_order_release);
    persistence_thread_ = std::thread([this] { persistence_loop(); });

    // 3) 绑定业务用例。
    bindHandlers();

    // 4) 逻辑帧回调：把入站消息交给分发器。
    tick_loop_.set_handler([this](const InboundMessage& message, TickLoop::TickContext& ctx) {
        metrics_.add_messages_received();
        // 消息延迟：入队时刻由 push() 填充，这里观测「入队 -> 处理」的耗时。
        if (message.enqueued_at != std::chrono::steady_clock::time_point{}) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                                     std::chrono::steady_clock::now() - message.enqueued_at)
                                     .count();
            metrics_.message_latency().observe(
                static_cast<double>(elapsed) / game::server::kMicrosPerMilli);
        }
        std::string violation;
        const auto outcome = dispatcher_.dispatch(message, ctx, &violation);
        if (outcome != DispatchOutcome::Ok) {
            metrics_.add_messages_rejected();
        }
        if (!violation.empty()) {
            record_violation(message.session_id, violation);
        }
    });

    // 4a) 逐帧推进：权威位置按 tick 前进，产生连续中间位置并广播。
    tick_loop_.set_tick_action(
        [this](TickLoop::TickContext& ctx) { advance_movements(ctx); });

    // 4b) 帧末观测：记录 tick 处理延迟（方案 6.1 的 P99 < 16.6ms 指标），
    // 刷新瞬时仪表，并在广播完成后统一断开本帧违规会话。
    tick_loop_.set_observer([this](std::uint64_t, std::int64_t duration_us) {
        metrics_.tick_latency().observe(static_cast<double>(duration_us) /
                                            game::server::kMicrosPerMilli);
        refresh_gauges();
        flush_disconnects();
    });

    // 5) 帧末广播：把本帧产出的消息写回各会话。
    tick_loop_.set_broadcaster([this](const std::vector<OutboundMessage>& messages) {
        const auto broadcast_start = std::chrono::steady_clock::now();
        for (const auto& message : messages) {
            std::shared_ptr<fw::IServerSession> session;
            {
                std::lock_guard<std::mutex> lock(sessions_map_mutex_);
                const auto it = live_sessions_.find(message.session_id);
                if (it != live_sessions_.end()) {
                    session = it->second;
                }
            }
            if (!session) continue;

            fw::SessionMessage frame;
            frame.type = message.type;
            frame.seq = message.seq;
            auto parsed = fw::Json::parse(message.payload);
            frame.data = parsed.ok() ? parsed.value() : fw::Json(nullptr);
            (void)session->send(std::move(frame));
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                                 std::chrono::steady_clock::now() - broadcast_start)
                                 .count();
        metrics_.broadcast_latency().observe(
            static_cast<double>(elapsed) / game::server::kMicrosPerMilli);
    });

    // 6) 监听。
    fw::ServerSessionConfig listener_config;
    listener_config.max_connections = config_.max_connections;
    const auto heartbeat_interval_ms = config_.heartbeat_interval_ms != 0
                                           ? config_.heartbeat_interval_ms
                                           : game::server::kDefaultHeartbeatIntervalMs;
    const auto heartbeat_timeout_ms = config_.heartbeat_timeout_ms != 0
                                          ? config_.heartbeat_timeout_ms
                                          : game::server::kDefaultHeartbeatTimeoutMs;
    listener_config.heartbeat_interval = std::chrono::milliseconds(heartbeat_interval_ms);
    listener_config.heartbeat_timeout = std::chrono::milliseconds(heartbeat_timeout_ms);
    listener_ = fw::make_tcp_server_session_listener(listener_config);

    auto listened = listener_->listen(
        config_.listen_endpoint,
        [] { return nullptr; },
        [this](std::shared_ptr<fw::IServerSession> session) {
            // 新连接：注册会话。
            const std::uint64_t session_id = session->id();
            const std::string peer = session->peer_address();
            const std::string ip = peer.substr(0, peer.find(':'));

            if (!sessions_.register_session(session_id, ip)) {
                // IP 连接数超限：直接断开。
                session->close();
                return;
            }
            {
                std::lock_guard<std::mutex> lock(sessions_map_mutex_);
                live_sessions_[session_id] = std::move(session);
            }
            metrics_.add_connections_total();
        },
        [this](fw::IServerSession& session, const fw::SessionMessage& message) {
            // 网络线程收到消息：入队，交给逻辑帧处理。
            InboundMessage inbound;
            inbound.session_id = session.id();
            inbound.type = message.type;
            inbound.seq = message.seq;
            inbound.payload = message.data.dump();
            tick_loop_.push(std::move(inbound));
        },
        [this](fw::IServerSession& session, std::string) {
            // 断开：清理会话状态。
            const std::uint64_t session_id = session.id();
            SessionInfo info;
            if (sessions_.find(session_id, &info) && info.player_id != 0) {
                // 角色离开场景：移出 AOI、停止推进、落库当前位置。
                aoi_.remove_receiver(info.player_id);
                if (const MovementState* state = movements_.find(info.player_id);
                    state != nullptr) {
                    persist_position(info.player_id, state->x, state->y);
                }
                movements_.remove(info.player_id);

                AuditEvent event;
                event.type = AuditEventType::Logout;
                event.player_id = info.player_id;
                event.session_id = session_id;
                event.timestamp_ms = nowMs();
                event.detail = fw::Json::Object{};
                audit_.append(event);
            }
            sessions_.unregister_session(session_id);
            metrics_.add_disconnects_total();
            std::lock_guard<std::mutex> lock(sessions_map_mutex_);
            live_sessions_.erase(session_id);
        },
        [](const std::string& reason) {
            std::fprintf(stderr, "[game-server] 监听错误: %s\n", reason.c_str());
        });

    if (!listened.ok()) {
        listener_.reset();
        stop_persistence();
        repository_.reset();
        running_.store(false, std::memory_order_release);
        return fw::make_error(listened.error().code, listened.error().message);
    }

    // 7) 启动逻辑帧。
    tick_loop_.start();

    // 8) 运维端点：健康检查与指标（方案 2.7）。
    // 可选：测试不需要运维端口时留空即可。
    if (!config_.ops_endpoint.empty()) {
        auto parsed = fw::parse_endpoint(config_.ops_endpoint);
        if (!parsed.ok() || parsed.value().scheme != "tcp") {
            listener_.reset();
            repository_.reset();
            running_.store(false, std::memory_order_release);
            return fw::make_error(fw::ErrorCode::InvalidArgument,
                                  "运维端点格式无效: " + config_.ops_endpoint +
                                      "（期望 tcp://host:port）");
        }
        ops_server_ = std::make_unique<fw::HttpServer>(
            parsed.value().host, parsed.value().port,
            [this](const fw::Request& request) { return ops_.handle(request); });
        std::string error;
        if (!ops_server_->start(&error)) {
            ops_server_.reset();
            listener_.reset();
            repository_.reset();
            running_.store(false, std::memory_order_release);
            return fw::make_error(fw::ErrorCode::NetworkError,
                                  "运维端点启动失败: " + error);
        }
    }

    // 就绪：配置、存档、监听都已就绪，可以接流量。
    ops_.set_ready(true);
    return {};
}
void GameServer::run() {
    run([] { return false; });
}

void GameServer::run(const std::function<bool()>& stop_requested) {
    while (running_.load(std::memory_order_acquire) &&
           !stopping_.load(std::memory_order_acquire)) {
        // 外部停机信号（SIGTERM/SIGINT）：在主循环里做真正的优雅停机，
        // 而不是在 signal handler 里调用含锁与 IO 的 stop()。
        if (stop_requested && stop_requested()) {
            stop();
            break;
        }
        // 驱动 accept：连接接入由主循环完成，逻辑帧线程只处理逻辑。
        if (listener_) {
            listener_->poll_accept();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

void GameServer::stop() {
    if (!running_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    stopping_.store(true, std::memory_order_release);

    // 先摘流量：就绪探针立即失败，编排系统会把流量切走。
    ops_.set_ready(false);

    // 停机顺序（方案 2.8 优雅停机）：
    //   停止接客 -> drain 在途消息 -> 存档 -> 退出
    tick_loop_.stop();
    if (ops_server_) {
        ops_server_->stop();
        ops_server_.reset();
    }
    if (listener_) {
        listener_->stop();
        listener_.reset();
    }
    {
        std::lock_guard<std::mutex> lock(sessions_map_mutex_);
        live_sessions_.clear();
    }
    stop_persistence();
    repository_.reset();
}

std::string GameServer::endpoint() const {
    return listener_ != nullptr ? listener_->endpoint() : std::string();
}

std::size_t GameServer::online_sessions() const {
    return sessions_.session_count();
}

std::size_t GameServer::online_players() const {
    return sessions_.authenticated_count();
}

std::uint64_t GameServer::handled_messages() const {
    return dispatcher_.handled_count();
}

void GameServer::bindHandlers() {
    // 握手：版本不兼容时明确拒绝，不允许客户端带着错误语义进入业务消息。
    dispatcher_.register_handler(
        "session.hello", [this](DispatchContext& ctx, const fw::Json& payload,
                                DispatchOutcome* outcome) {
            const auto major = static_cast<std::uint16_t>(
                payload.at("version_major").as_uint());
            const auto minor = static_cast<std::uint16_t>(
                payload.at("version_minor").as_uint());
            const protocol::ProtocolVersion client_version{major, minor};
            if (!protocol::isCompatible(client_version, protocol::kProtocolVersion)) {
                fw::Json error = fw::Json::Object{};
                error["code"] = fw::Json(static_cast<double>(game::server::kProtocolErrorCode));
                error["message"] = fw::Json("协议版本不兼容，服务端要求 " +
                                            protocol::describeVersion(protocol::kProtocolVersion));
                ctx.reply("session.error", error);
                *outcome = DispatchOutcome::Rejected;
                return;
            }

            fw::Json reply = fw::Json::Object{};
            reply["version_major"] =
                fw::Json(static_cast<double>(protocol::kProtocolVersion.major));
            reply["version_minor"] =
                fw::Json(static_cast<double>(protocol::kProtocolVersion.minor));
            reply["tick_rate"] = fw::Json(static_cast<double>(config_.ticks_per_second));
            ctx.reply("session.hello_ok", reply);
            *outcome = DispatchOutcome::Ok;
        });

    // 登录：校验账号格式，绑定登录态，回复角色快照。
    dispatcher_.register_handler(
        "session.login", [this](DispatchContext& ctx, const fw::Json& payload,
                                DispatchOutcome* outcome) {
            const std::string account = payload.at("account").as_string();
            const std::string token = payload.at("token").as_string();

            // 账号与 token 都不得为空：空值是刷号脚本的典型特征。
            if (account.empty() || token.empty()) {
                *outcome = DispatchOutcome::Rejected;
                return;
            }

            // 查存档：不存在则创建。
            auto existing = repository_->find_by_account(account);
            if (!existing.ok()) {
                *outcome = DispatchOutcome::Rejected;
                return;
            }

            PlayerRecord record;
            if (existing.value().has_value()) {
                record = *existing.value();
            } else {
                static std::uint64_t player_id_counter = 0;
                record.player_id = nextPlayerId(player_id_counter);
                record.account = account;
                record.class_id = 0;
                record.level = 1;
                record.allocated_stats.assign(game::domain::kStatCount, 0);
                if (!repository_->create(record).ok()) {
                    *outcome = DispatchOutcome::Rejected;
                    return;
                }
            }

            // token 与会话绑定：同账号 token 已在旧会话在线时，新会话接管，
            // 旧会话在帧末被踢下线（重连语义，防止会话劫持）。
            std::uint64_t displaced_session_id = 0;
            if (!sessions_.authenticate(ctx.session_id(), account, record.player_id, token,
                                        &displaced_session_id)) {
                record_violation(ctx.session_id(), "session_not_found");
                *outcome = DispatchOutcome::Rejected;
                return;
            }
            if (displaced_session_id != 0) {
                pending_disconnects_.push_back(displaced_session_id);
            }

            // 运行时位置初始化：从存档坐标开始，目标即当前点（静止）。
            movements_.place(record.player_id, record.x, record.y);

            // 加入 AOI：登录角色进入场景视野管理。
            aoi_.add_receiver(record.player_id, record.x, record.y);

            // 审计：登录是安全事件，必须留痕。
            AuditEvent event;
            event.type = AuditEventType::Login;
            event.player_id = record.player_id;
            event.session_id = ctx.session_id();
            event.timestamp_ms = nowMs();
            event.detail = fw::Json::Object{};
            event.detail["account"] = fw::Json(account);
            audit_.append(event);

            // 回复角色快照。
            fw::Json reply = fw::Json::Object{};
            reply["player_id"] = fw::Json(static_cast<double>(record.player_id));
            reply["account"] = fw::Json(record.account);
            reply["class_id"] = fw::Json(static_cast<double>(record.class_id));
            reply["level"] = fw::Json(static_cast<double>(record.level));
            reply["experience"] = fw::Json(static_cast<double>(record.experience));
            reply["silver"] = fw::Json(static_cast<double>(record.silver));
            reply["x"] = fw::Json(static_cast<double>(record.x));
            reply["y"] = fw::Json(static_cast<double>(record.y));
            ctx.reply("session.login_result", reply);
            *outcome = DispatchOutcome::Ok;
        });

    // 移动：客户端只提交意图目标点；服务端逐帧推进权威位置。
    //
    // 这里不直接改坐标、不落库——否则角色会在收到请求时瞬移到终点。
    // 立即回一帧当前位置作为"请求已接受"的确认；后续每帧由 advance_movements
    // 广播中间位置，直到到达。这样客户端能看到连续的走路过程。
    dispatcher_.register_handler(
        "move.request", [this](DispatchContext& ctx, const fw::Json& payload,
                               DispatchOutcome* outcome) {
            const auto target_x = static_cast<std::int32_t>(payload.at("target_x").as_double());
            const auto target_y = static_cast<std::int32_t>(payload.at("target_y").as_double());

            if (!movements_.set_target(ctx.player_id(), target_x, target_y)) {
                // 目标与当前点重合：无需广播中间位置，但仍回一帧确认。
                const MovementState* state = movements_.find(ctx.player_id());
                if (state == nullptr) {
                    *outcome = DispatchOutcome::Rejected;
                    return;
                }
                fw::Json ack = fw::Json::Object{};
                ack["entity_id"] = fw::Json(static_cast<double>(ctx.player_id()));
                ack["x"] = fw::Json(state->x);
                ack["y"] = fw::Json(state->y);
                ack["tick"] = fw::Json(static_cast<double>(ctx.tick()));
                ctx.reply("move.update", ack);
                *outcome = DispatchOutcome::Ok;
                return;
            }

            const MovementState* state = movements_.find(ctx.player_id());
            fw::Json ack = fw::Json::Object{};
            ack["entity_id"] = fw::Json(static_cast<double>(ctx.player_id()));
            ack["x"] = fw::Json(state->x);
            ack["y"] = fw::Json(state->y);
            ack["tick"] = fw::Json(static_cast<double>(ctx.tick()));
            ctx.reply("move.update", ack);
            *outcome = DispatchOutcome::Ok;
        });
}

namespace {

// 每个会话本帧要收到的实体位置更新（方案 6.2 消息合并）。
// 500 人同屏时若每个实体单独推一条，会产生 O(n²) 消息风暴；
// 按会话聚合成一条 move.snapshot，把每帧消息数从 O(n²) 降到 O(n)。
struct SessionSnapshot {
    std::vector<std::uint64_t> entity_ids;
    std::vector<std::int64_t> xs;
    std::vector<std::int64_t> ys;
};

void appendToSnapshot(SessionSnapshot& snapshot, const MovementStep& step) {
    if (snapshot.entity_ids.size() >= game::server::kMaxSnapshotEntities) return;
    snapshot.entity_ids.push_back(step.entity_id);
    snapshot.xs.push_back(static_cast<std::int64_t>(step.x));
    snapshot.ys.push_back(static_cast<std::int64_t>(step.y));
}

} // namespace

void GameServer::advance_movements(TickLoop::TickContext& ctx) {
    const std::vector<MovementStep> steps = movements_.advance();
    const std::uint64_t tick = ctx.tick();

    // 先把本帧所有移动实体的位置写进 AOI 网格，保证视野判定一致。
    for (const MovementStep& step : steps) {
        if (step.arrived) {
            persist_position(step.entity_id, step.x, step.y);
        }
        aoi_.move_receiver(step.entity_id, static_cast<int>(step.x), static_cast<int>(step.y));
    }

    const bool broadcast_this_tick =
        tick % game::server::kMoveBroadcastIntervalTicks == 0;
    const bool has_arrived = std::any_of(steps.begin(), steps.end(),
                                         [](const MovementStep& s) { return s.arrived; });
    // 广播节流：中间位置每 N 帧推一次；到达帧无条件推，保证终点可达。
    if (!broadcast_this_tick && !has_arrived) return;

    // 广播预算：到达帧优先（保证终点可达），其余按 cursor 轮转，
    // 把 O(n²) 的 AOI 查询开销摊到多帧——这是 500 人同屏保持 tick 有界的关键。
    std::vector<const MovementStep*> selected;
    selected.reserve(std::min(steps.size(), game::server::kMaxBroadcastEntitiesPerTick));
    const std::size_t budget = game::server::kMaxBroadcastEntitiesPerTick;
    for (const auto& step : steps) {
        if (step.arrived && selected.size() < budget) selected.push_back(&step);
    }
    if (selected.size() < budget) {
        const std::size_t need = budget - selected.size();
        for (std::size_t i = 0; i < need && i < steps.size(); ++i) {
            const auto& step = steps[(broadcast_cursor_ + i) % steps.size()];
            if (step.arrived) continue;  // 已在上面加入
            selected.push_back(&step);
        }
    }
    broadcast_cursor_ = (broadcast_cursor_ + selected.size()) % std::max<std::size_t>(steps.size(), 1);

    // 按会话聚合：一个会话本帧只收一条快照，无论视野内多少实体在动。
    std::unordered_map<std::uint64_t, SessionSnapshot> snapshots;
    for (const MovementStep* step_ptr : selected) {
        const MovementStep& step = *step_ptr;

        AoiBroadcastRequest request;
        request.source_id = step.entity_id;
        request.type = "move.snapshot";

        // 源实体自己也收到位置（用于和解本地预测）。
        std::uint64_t self_session_id = 0;
        if (sessions_.find_session_by_player(step.entity_id, &self_session_id)) {
            appendToSnapshot(snapshots[self_session_id], step);
        }
        for (const auto target_player_id : aoi_.broadcast_targets(request)) {
            std::uint64_t target_session_id = 0;
            if (!sessions_.find_session_by_player(target_player_id, &target_session_id)) continue;
            appendToSnapshot(snapshots[target_session_id], step);
        }
    }

    // 每个会话发一条批量快照。
    for (const auto& entry : snapshots) {
        const SessionSnapshot& snapshot = entry.second;
        fw::Json ids = fw::Json::Array{};
        fw::Json xs = fw::Json::Array{};
        fw::Json ys = fw::Json::Array{};
        for (std::size_t i = 0; i < snapshot.entity_ids.size(); ++i) {
            ids.push_back(fw::Json(static_cast<double>(snapshot.entity_ids[i])));
            xs.push_back(fw::Json(static_cast<double>(snapshot.xs[i])));
            ys.push_back(fw::Json(static_cast<double>(snapshot.ys[i])));
        }
        fw::Json payload = fw::Json::Object{};
        payload["tick"] = fw::Json(static_cast<double>(tick));
        payload["entity_ids"] = std::move(ids);
        payload["xs"] = std::move(xs);
        payload["ys"] = std::move(ys);
        ctx.send(entry.first, "move.snapshot", 0, payload.dump());
    }
}

void GameServer::persist_position(std::uint64_t player_id, double x, double y) {
    // 逻辑帧只入队：SQLite 写入是阻塞 IO，绝不能留在 tick 里。
    // 同一玩家被连续入队时覆盖旧坐标，队列长度与「待落库的玩家数」相关，
    // 不与移动次数相关——500 人同屏下仍有界。
    {
        std::lock_guard<std::mutex> lock(persistence_mutex_);
        bool found = false;
        for (auto& pending : pending_positions_) {
            if (pending.player_id == player_id) {
                pending.x = x;
                pending.y = y;
                found = true;
                break;
            }
        }
        if (!found) pending_positions_.push_back(PendingPosition{player_id, x, y});
    }
    persistence_cv_.notify_one();
}

void GameServer::persistence_loop() {
    while (true) {
        std::vector<PendingPosition> batch;
        {
            std::unique_lock<std::mutex> lock(persistence_mutex_);
            persistence_cv_.wait_for(lock, std::chrono::milliseconds(
                                               game::server::kPersistenceBatchMs), [this] {
                return persistence_stopping_.load(std::memory_order_acquire) ||
                       !pending_positions_.empty();
            });
            if (pending_positions_.empty() &&
                persistence_stopping_.load(std::memory_order_acquire)) {
                break;
            }
            batch = std::move(pending_positions_);
            pending_positions_.clear();
        }
        for (const auto& pending : batch) {
            const auto start = std::chrono::steady_clock::now();
            auto found = repository_->find_by_id(pending.player_id);
            if (found.ok() && found.value().has_value()) {
                PlayerRecord record = *found.value();
                record.x = static_cast<std::int32_t>(pending.x);
                record.y = static_cast<std::int32_t>(pending.y);
                (void)repository_->save(record);
            }
            const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                                     std::chrono::steady_clock::now() - start)
                                     .count();
            metrics_.db_latency().observe(static_cast<double>(elapsed) /
                                          game::server::kMicrosPerMilli);
        }
    }
}

void GameServer::stop_persistence() {
    if (!persistence_thread_.joinable()) return;
    persistence_stopping_.store(true, std::memory_order_release);
    persistence_cv_.notify_all();
    persistence_thread_.join();
}

void GameServer::record_violation(std::uint64_t session_id, const std::string& reason) {
    AuditEvent event;
    event.type = AuditEventType::SecurityViolation;
    SessionInfo info;
    if (sessions_.find(session_id, &info)) {
        event.player_id = info.player_id;
    }
    event.session_id = session_id;
    event.timestamp_ms = nowMs();
    event.detail = fw::Json::Object{};
    event.detail["reason"] = fw::Json(reason);
    audit_.append(event);
    pending_disconnects_.push_back(session_id);
}

void GameServer::flush_disconnects() {
    if (pending_disconnects_.empty()) return;
    auto to_disconnect = std::move(pending_disconnects_);
    pending_disconnects_.clear();
    for (const auto session_id : to_disconnect) {
        std::shared_ptr<fw::IServerSession> session;
        {
            std::lock_guard<std::mutex> lock(sessions_map_mutex_);
            const auto it = live_sessions_.find(session_id);
            if (it != live_sessions_.end()) session = it->second;
        }
        if (session) session->close();
    }
}

void GameServer::refresh_gauges() {
    metrics_.set_online_sessions(sessions_.session_count());
    metrics_.set_online_players(sessions_.authenticated_count());
    metrics_.set_aoi_entities(aoi_.grid_entity_count());
}

} // namespace game::apps
