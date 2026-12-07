#include "game/apps/game_server.hpp"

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

    // 3) 绑定业务用例。
    bindHandlers();

    // 4) 逻辑帧回调：把入站消息交给分发器。
    tick_loop_.set_handler([this](const InboundMessage& message, TickLoop::TickContext& ctx) {
        metrics_.add_messages_received();
        const auto outcome = dispatcher_.dispatch(message, ctx);
        if (outcome != DispatchOutcome::Ok) {
            metrics_.add_messages_rejected();
        }
    });

    // 4a) 逐帧推进：权威位置按 tick 前进，产生连续中间位置并广播。
    tick_loop_.set_tick_action(
        [this](TickLoop::TickContext& ctx) { advance_movements(ctx); });

    // 4b) 帧末观测：记录 tick 处理延迟（方案 6.1 的 P99 < 16.6ms 指标）。
    tick_loop_.set_observer([this](std::uint64_t, std::int64_t duration_us) {
        metrics_.tick_latency().observe(static_cast<double>(duration_us) /
                                            game::server::kMicrosPerMilli);
    });

    // 5) 帧末广播：把本帧产出的消息写回各会话。
    tick_loop_.set_broadcaster([this](const std::vector<OutboundMessage>& messages) {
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
    });

    // 6) 监听。
    fw::ServerSessionConfig listener_config;
    listener_config.max_connections = config_.max_connections;
    listener_config.heartbeat_interval =
        std::chrono::milliseconds(game::server::kHeartbeatIntervalMs);
    listener_config.heartbeat_timeout =
        std::chrono::milliseconds(game::server::kHeartbeatTimeoutMs);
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
            std::lock_guard<std::mutex> lock(sessions_map_mutex_);
            live_sessions_.erase(session_id);
        },
        [](const std::string& reason) {
            std::fprintf(stderr, "[game-server] 监听错误: %s\n", reason.c_str());
        });

    if (!listened.ok()) {
        listener_.reset();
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
    while (running_.load(std::memory_order_acquire) &&
           !stopping_.load(std::memory_order_acquire)) {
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

            sessions_.authenticate(ctx.session_id(), account, record.player_id);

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

void GameServer::advance_movements(TickLoop::TickContext& ctx) {
    const std::vector<MovementStep> steps = movements_.advance();
    const std::uint64_t tick = ctx.tick();
    for (const MovementStep& step : steps) {
        // 到达时落库一次：位置是低频关键数据，不必每帧写 SQLite。
        if (step.arrived) {
            persist_position(step.entity_id, step.x, step.y);
        }

        // 更新 AOI 网格：每帧都更新，保证视野判定与实际位置一致。
        aoi_.move_receiver(step.entity_id, static_cast<int>(step.x), static_cast<int>(step.y));

        // 广播节流：中间位置每 N 帧推一次；到达帧无条件推，保证终点可达。
        if (!step.arrived && tick % game::server::kMoveBroadcastIntervalTicks != 0) {
            continue;
        }

        fw::Json update = fw::Json::Object{};
        update["entity_id"] = fw::Json(static_cast<double>(step.entity_id));
        update["x"] = fw::Json(step.x);
        update["y"] = fw::Json(step.y);
        update["tick"] = fw::Json(static_cast<double>(ctx.tick()));

        AoiBroadcastRequest request;
        request.source_id = step.entity_id;
        request.type = "move.update";
        request.payload = update.dump();
        for (const auto target_player_id : aoi_.broadcast_targets(request)) {
            std::uint64_t target_session_id = 0;
            if (!sessions_.find_session_by_player(target_player_id, &target_session_id)) {
                continue;
            }
            ctx.send(target_session_id, "move.update", 0, update.dump());
        }

        // 本人也收到逐帧位置：客户端据此和解本地预测。
        std::uint64_t self_session_id = 0;
        if (sessions_.find_session_by_player(step.entity_id, &self_session_id)) {
            ctx.send(self_session_id, "move.update", 0, update.dump());
        }
    }
}

void GameServer::persist_position(std::uint64_t player_id, double x, double y) {
    auto found = repository_->find_by_id(player_id);
    if (!found.ok() || !found.value().has_value()) return;
    PlayerRecord record = *found.value();
    record.x = static_cast<std::int32_t>(x);
    record.y = static_cast<std::int32_t>(y);
    (void)repository_->save(record);
}

} // namespace game::apps
