#include "game/apps/game_server.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>
#include <thread>

#include "game/application/constants.hpp"
#include "game/apps/constants.hpp"
#include "game/domain/value_types.hpp"
#include "game/protocol/protocol.hpp"
#include "game/server/constants.hpp"

namespace game::apps {

using namespace game::server;
using game::application::GameplayTables;
using game::application::Notification;
using game::application::UseCaseOutcome;

namespace {

// 当前时刻（毫秒，自纪元起）：审计记录的时间戳。
std::int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// war.result 的 winner 是协议枚举（平局为 draw），与国战归属枚举不同。
std::string_view war_winner_name(game::domain::Nation winner) {
    switch (winner) {
    case game::domain::Nation::Wei:
        return game::application::kOwnerWei;
    case game::domain::Nation::Shu:
        return game::application::kOwnerShu;
    case game::domain::Nation::Wu:
        return game::application::kOwnerWu;
    default:
        return game::application::kWarWinnerDraw;
    }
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

    // 1a) 装配完整地图与服务端权威 A* 寻路器。
    //     地图与 NavGrid 来自同一份矩形表，保证"看到的墙就是走不过去的墙"。
    world_map_ = game_config_.world_map;
    game::domain::PathfindingRules path_rules;
    path_rules.maxExpandedNodes = kServerMaxPathExpandedNodes;
    path_rules.cacheCapacity = kServerPathCacheCapacity;
    pathfinder_ = std::make_unique<game::domain::Pathfinder>(world_map_.nav_grid(), path_rules);
    build_map_snapshot();

    // 1b) 装配应用用例层与演示世界（随机种子固定，便于复盘）。
    install_gameplay();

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

    // 4a) 逐帧推进：权威位置按 tick 前进，产生连续中间位置并广播；
    //     同时推进怪物 AI（巡逻/追击/攻击/重生），由配置驱动。
    tick_loop_.set_tick_action([this](TickLoop::TickContext& ctx) {
        advance_movements(ctx);
        advance_monsters(ctx);
    });

    // 4b) 帧末观测：记录 tick 处理延迟（方案 6.1 的 P99 < 16.6ms 指标），
    // 刷新瞬时仪表，并在广播完成后统一断开本帧违规会话。
    tick_loop_.set_observer([this](std::uint64_t, std::int64_t duration_us) {
        metrics_.tick_latency().observe(static_cast<double>(duration_us) /
                                            game::server::kMicrosPerMilli);
        refresh_gauges();
        flush_disconnects();
        // 帧末重置下一帧的 A* 扩展预算（handler 在本帧早于 tick_action 执行）。
        path_budget_remaining_ = kServerPathBudgetPerTick;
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
                if (const auto state = movements_.find(info.player_id);
                    state.has_value()) {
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

void GameServer::install_gameplay() {
    gameplay_rng_ = std::make_unique<game::domain::DeterministicRng>(kGameplayRngSeed);
    GameplayTables tables;
    tables.classes = &game_config_.classes;
    tables.skills = &game_config_.skills;
    tables.quests = &game_config_.quests;
    tables.progression = &game_config_.progression;
    tables.combat = &game_config_.combat;
    tables.equipment = &game_config_.equipment;
    // 装备模板来自 items.json（此前 equipmentTemplates 从未加载，掉落拾取链路因此断开）。
    tables.equipment_templates = &game_config_.itemTemplates;
    tables.sets = &game_config_.sets;
    tables.war = &game_config_.war;
    tables.war_objectives = &game_config_.warObjectives;
    tables.monsters = &game_config_.monsters;
    tables.world_map = &world_map_;
    // 玩家与怪物共用同一权威寻路器：同一份 NavGrid 阻挡位图与路径缓存，
    // 保证客户端画出来的墙与怪物绕行时依据的墙是同一堵。
    tables.pathfinder = pathfinder_.get();
    gameplay_ = std::make_unique<game::application::GameplayUseCases>(tables, *gameplay_rng_);
    gameplay_->seed_world();
    // 国战计时起点：服务端世界初始化时刻，供 war.result 的 duration_ms 使用。
    gameplay_->state().war_started_ms = static_cast<std::uint64_t>(nowMs());
}

void GameServer::emit_notifications(game::server::DispatchContext& ctx,
                                    const std::vector<Notification>& notifications,
                                    std::uint64_t player_id) {
    for (const auto& notification : notifications) {
        const bool is_request_reply =
            notification.type == "combat.cast_result" ||
            notification.type == "item.pickup_result" ||
            notification.type == "item.upgrade_result";
        if (notification.target_player != 0) {
            std::uint64_t target_session = 0;
            if (!sessions_.find_session_by_player(notification.target_player, &target_session)) {
                continue;
            }
            if (notification.target_player == player_id && is_request_reply) {
                ctx.reply(notification.type, notification.payload);
            } else {
                ctx.broadcast_to(target_session, notification.type, notification.payload);
            }
            continue;
        }

        if (!notification.recipients.empty()) {
            // 显式收件人：按实体可见范围投递（500 人同屏时避免全体广播）。
            for (const auto recipient : notification.recipients) {
                std::uint64_t target_session = 0;
                if (sessions_.find_session_by_player(recipient, &target_session)) {
                    ctx.broadcast_to(target_session, notification.type, notification.payload);
                }
            }
            continue;
        }

        if (notification.aoi_broadcast) {
            std::vector<std::uint64_t> online;
            sessions_.authenticated_players(&online);
            for (const auto online_player : online) {
                std::uint64_t target_session = 0;
                if (sessions_.find_session_by_player(online_player, &target_session)) {
                    ctx.broadcast_to(target_session, notification.type, notification.payload);
                }
            }
            continue;
        }
        ctx.push(notification.type, notification.payload);
    }
}

void GameServer::push_login_snapshots(game::server::DispatchContext& ctx,
                                      const PlayerRecord& record) {
    fw::Json inventory = fw::Json::Object{};
    fw::Json item_ids = fw::Json::Array{};
    for (const auto& item : record.equipment) {
        item_ids.push_back(fw::Json(static_cast<double>(item.item_id)));
    }
    inventory["item_ids"] = std::move(item_ids);
    inventory["silver"] = fw::Json(static_cast<double>(record.silver));
    inventory["capacity"] = fw::Json(static_cast<double>(record.equipment.size()));
    ctx.push("item.inventory_snapshot", std::move(inventory));

    const auto owner = gameplay_->state().quest_progress.find(record.player_id);
    for (const auto quest_id : record.active_quests) {
        fw::Json progress = fw::Json::Object{};
        progress["quest_id"] = fw::Json(static_cast<double>(quest_id));
        progress["objective_index"] = fw::Json(static_cast<double>(0));
        progress["current"] = fw::Json(static_cast<double>(0));
        progress["required"] = fw::Json(static_cast<double>(1));
        if (owner != gameplay_->state().quest_progress.end()) {
            const auto entry = owner->second.find(quest_id);
            if (entry != owner->second.end() && !entry->second.objectives.empty()) {
                const auto& objective = entry->second.objectives.front();
                progress["current"] = fw::Json(static_cast<double>(objective.progress));
                progress["required"] = fw::Json(static_cast<double>(objective.required));
            }
        }
        ctx.push("quest.progress", std::move(progress));
    }

    auto score_of = [this](game::domain::Nation nation) {
        for (const auto& entry : gameplay_->state().war.nations) {
            if (entry.nation == nation) return entry.score;
        }
        return 0;
    };
    fw::Json scores = fw::Json::Object{};
    scores["wei_score"] = fw::Json(static_cast<double>(score_of(game::domain::Nation::Wei)));
    scores["shu_score"] = fw::Json(static_cast<double>(score_of(game::domain::Nation::Shu)));
    scores["wu_score"] = fw::Json(static_cast<double>(score_of(game::domain::Nation::Wu)));
    scores["phase"] = fw::Json(std::string(game::application::kPhaseBattle));
    scores["tick"] = fw::Json(static_cast<double>(ctx.tick()));
    ctx.push("war.score_snapshot", std::move(scores));

    // 完整地图快照：客户端据此绘制真实地形（水域/墙体/密林不可通行），
    // 不再用本地程序化假地图；与服务端 NavGrid 同源。
    ctx.push_raw("map.snapshot", map_snapshot_payload_);

    // 权威怪物/掉落实体快照：登录后立即能看见并击杀怪物（M5 前置）。
    const auto entity_snapshot = gameplay_->entity_snapshot_for(record.player_id);
    ctx.push(entity_snapshot.type, entity_snapshot.payload);
}

void GameServer::build_map_snapshot() {
    fw::Json kinds = fw::Json::Array{};
    fw::Json xs = fw::Json::Array{};
    fw::Json ys = fw::Json::Array{};
    fw::Json ws = fw::Json::Array{};
    fw::Json hs = fw::Json::Array{};
    for (const auto& rect : world_map_.rects()) {
        kinds.push_back(fw::Json(static_cast<double>(rect.kind)));
        xs.push_back(fw::Json(static_cast<double>(rect.x)));
        ys.push_back(fw::Json(static_cast<double>(rect.y)));
        ws.push_back(fw::Json(static_cast<double>(rect.w)));
        hs.push_back(fw::Json(static_cast<double>(rect.h)));
    }
    fw::Json payload = fw::Json::Object{};
    payload["map_id"] = fw::Json(static_cast<double>(world_map_.id()));
    payload["name"] = fw::Json(world_map_.name());
    payload["columns"] = fw::Json(static_cast<double>(world_map_.columns()));
    payload["rows"] = fw::Json(static_cast<double>(world_map_.rows()));
    payload["spawn_x"] = fw::Json(static_cast<double>(world_map_.spawn().x));
    payload["spawn_y"] = fw::Json(static_cast<double>(world_map_.spawn().y));
    payload["rect_kinds"] = std::move(kinds);
    payload["rect_xs"] = std::move(xs);
    payload["rect_ys"] = std::move(ys);
    payload["rect_ws"] = std::move(ws);
    payload["rect_hs"] = std::move(hs);
    map_snapshot_payload_ = payload.dump();
}

void GameServer::persist_player(const PlayerRecord& record) {
    (void)repository_->save(record);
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
                // 新角色从地图配置的出生点进入世界；存档中的旧角色保持原坐标。
                record.x = world_map_.spawn().x;
                record.y = world_map_.spawn().y;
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

            // 应用用例运行时：魔法值与国战阵营在登录时初始化。
            auto& runtime = gameplay_->state().runtimes[record.player_id];
            runtime.mp = game::application::kDefaultMaxMp;
            runtime.max_mp = game::application::kDefaultMaxMp;
            // 玩家 HP 取职业基础 MaxHp；怪物 AI 攻击据此扣减。
            runtime.max_hp = game_config_.classes.attributesAt(
                                 static_cast<game::domain::ClassId>(record.class_id),
                                 record.level)
                                 .get(game::domain::StatType::MaxHp);
            if (runtime.max_hp <= 0) runtime.max_hp = game::application::kDefaultMaxMp;
            // 重登不丢：HP 满血恢复（存档不含当前 HP，属短周期运行时数据）。
            runtime.hp = runtime.max_hp;
            runtime.respawn_tick = 0;
            runtime.nation = game::domain::Nation::Wei;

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
            fw::Json quest_ids = fw::Json::Array{};
            for (const auto quest_id : record.active_quests) {
                quest_ids.push_back(fw::Json(static_cast<double>(quest_id)));
            }
            reply["active_quest_ids"] = std::move(quest_ids);
            ctx.reply("session.login_result", reply);
            push_login_snapshots(ctx, record);
            *outcome = DispatchOutcome::Ok;
        });

    // 移动：客户端只提交意图目标点；服务端做权威可达性校验 + A* 寻路，
    // 再逐 waypoint 推进权威位置。绝不直接改坐标——否则角色瞬移到终点。
    // move.update 是"当前位置确认帧"，move.path 下发完整规划路径供客户端绘制。
    dispatcher_.register_handler(
        "move.request", [this](DispatchContext& ctx, const fw::Json& payload,
                               DispatchOutcome* outcome) {
            const auto target_x = static_cast<std::int32_t>(payload.at("target_x").as_double());
            const auto target_y = static_cast<std::int32_t>(payload.at("target_y").as_double());
            const auto state = movements_.find(ctx.player_id());
            if (!state.has_value()) {
                *outcome = DispatchOutcome::Rejected;
                return;
            }
            metrics_.add_path_requests();

            // 1) 目标合法性：越界/落在阻挡地形（水域/墙体/密林）直接拒绝，
            //    不给出"看起来能走过去"的错误暗示。
            const auto goal = game::domain::GridPos{target_x, target_y};
            if (!world_map_.in_bounds(goal.x, goal.y) || world_map_.is_blocked(goal.x, goal.y)) {
                fw::Json error = fw::Json::Object{};
                error["code"] = fw::Json(static_cast<double>(kProtocolErrorCode));
                error["message"] = fw::Json(std::string("目标不可达：越界或阻挡地形"));
                ctx.reply("session.error", std::move(error));
                metrics_.add_path_rejected();
                *outcome = DispatchOutcome::Rejected;
                return;
            }

            // 2) 服务端 A*：起点用权威坐标所在格。
            const auto start = game::domain::GridPos{
                static_cast<int>(std::floor(state->x)),
                static_cast<int>(std::floor(state->y))};
            // 直线可见时无需 A*：绝大多数日常点击（同一区域内）走这条快路径，
            // 500 人压测也不会把逻辑帧预算耗在搜索上。
            const bool clear_line = pathfinder_->hasClearLine(start, goal);
            game::domain::PathResult result;
            if (!clear_line) {
                // 用本帧剩余预算作为本次寻路上限：先到先得，超出即降级。
                pathfinder_->set_max_expanded_nodes(std::max(
                    1, std::min(kServerMaxPathExpandedNodes, path_budget_remaining_)));
                result = pathfinder_->findPath(start, goal);
                path_budget_remaining_ =
                    std::max(0, path_budget_remaining_ - result.expandedNodes);
            }

            std::vector<game::server::Waypoint> waypoints;
            std::string status;
            bool degraded = false;
            if (clear_line || result.ok()) {
                if (!clear_line) {
                    // A* 路径含起点；逐格推进保证不穿墙。
                    waypoints.reserve(result.path.size());
                    for (const auto& cell : result.path) {
                        waypoints.push_back({static_cast<double>(cell.x),
                                             static_cast<double>(cell.y)});
                    }
                }
                // 补上精确终点（同一格内目标可能不等于格心）。
                waypoints.push_back({static_cast<double>(target_x),
                                     static_cast<double>(target_y)});
                status = "found";
                metrics_.add_path_found();
            } else if (result.degraded || result.status == game::domain::PathStatus::BudgetExceeded) {
                // 明确降级：超预算时用直线，必须有日志与指标（方案 5 要求）。
                waypoints.push_back({static_cast<double>(target_x),
                                     static_cast<double>(target_y)});
                status = "degraded";
                degraded = true;
                metrics_.add_path_degraded();
                // 采样打印：压测下全量日志的 IO 会把 tick P99 推爆，
                // 计数由指标完整记录，日志只保留抽样用于排障。
                if (metrics_.path_degraded() % kPathDegradeLogSampleRate == 1) {
                    std::fprintf(stderr,
                                 "[game-server] A* 降级为直线: player=%llu tick=%llu "
                                 "start=(%d,%d) goal=(%d,%d) expanded=%d\n",
                                 static_cast<unsigned long long>(ctx.player_id()),
                                 static_cast<unsigned long long>(ctx.tick()),
                                 start.x, start.y, goal.x, goal.y, result.expandedNodes);
                }
            } else {
                fw::Json error = fw::Json::Object{};
                error["code"] = fw::Json(static_cast<double>(kProtocolErrorCode));
                error["message"] = fw::Json(std::string("目标不可达：没有连通路径"));
                ctx.reply("session.error", std::move(error));
                metrics_.add_path_rejected();
                *outcome = DispatchOutcome::Rejected;
                return;
            }

            movements_.set_path(ctx.player_id(), waypoints);

            // 确认帧：当前位置，不是终点。
            fw::Json ack = fw::Json::Object{};
            ack["entity_id"] = fw::Json(static_cast<double>(ctx.player_id()));
            ack["x"] = fw::Json(state->x);
            ack["y"] = fw::Json(state->y);
            ack["tick"] = fw::Json(static_cast<double>(ctx.tick()));
            ctx.reply("move.update", ack);

            // 权威路径：客户端据此绘制路线，本地预测沿同一串 waypoint 推进。
            fw::Json xs = fw::Json::Array{};
            fw::Json ys = fw::Json::Array{};
            for (const auto& point : waypoints) {
                xs.push_back(fw::Json(point.x));
                ys.push_back(fw::Json(point.y));
            }
            fw::Json path = fw::Json::Object{};
            path["entity_id"] = fw::Json(static_cast<double>(ctx.player_id()));
            path["tick"] = fw::Json(static_cast<double>(ctx.tick()));
            path["xs"] = std::move(xs);
            path["ys"] = std::move(ys);
            path["status"] = fw::Json(status);
            path["degraded"] = fw::Json(degraded);
            ctx.reply("move.path", std::move(path));
            *outcome = DispatchOutcome::Ok;
        });

    auto reject = [this](DispatchContext& ctx, const std::string& reason,
                         DispatchOutcome* outcome) {
        fw::Json error = fw::Json::Object{};
        error["code"] = fw::Json(static_cast<double>(kProtocolErrorCode));
        error["message"] = fw::Json(reason);
        ctx.reply("session.error", std::move(error));
        *outcome = DispatchOutcome::Rejected;
    };
    auto load_player = [this](std::uint64_t player_id, PlayerRecord* out) {
        auto found = repository_->find_by_id(player_id);
        if (!found.ok() || !found.value().has_value()) return false;
        *out = *found.value();
        return true;
    };

    dispatcher_.register_handler(
        "combat.cast_request", [this, load_player, reject](DispatchContext& ctx,
                                                           const fw::Json& payload,
                                                           DispatchOutcome* outcome) {
            PlayerRecord record;
            if (!load_player(ctx.player_id(), &record)) {
                reject(ctx, "player_not_found", outcome);
                return;
            }
            auto& runtime = gameplay_->state().runtimes[ctx.player_id()];
            const auto skill_id = static_cast<game::domain::TemplateId>(
                payload.at("skill_id").as_uint());
            const auto target_id = payload.at("target_entity_id").as_uint();
            const auto result = gameplay_->cast_skill(record, runtime, skill_id,
                                                      target_id, ctx.tick());
            if (!result.ok) {
                fw::Json reply = fw::Json::Object{};
                reply["skill_id"] = fw::Json(static_cast<double>(skill_id));
                reply["accepted"] = fw::Json(false);
                reply["reason"] = fw::Json(result.reason);
                ctx.reply("combat.cast_result", std::move(reply));
                *outcome = DispatchOutcome::Rejected;
                return;
            }
            emit_notifications(ctx, result.notifications, ctx.player_id());
            if (result.persist) persist_player(record);
            *outcome = DispatchOutcome::Ok;
        });

    dispatcher_.register_handler(
        "item.pickup_request", [this, load_player, reject](DispatchContext& ctx,
                                                           const fw::Json& payload,
                                                           DispatchOutcome* outcome) {
            PlayerRecord record;
            if (!load_player(ctx.player_id(), &record)) {
                reject(ctx, "player_not_found", outcome);
                return;
            }
            const auto entity_id = payload.at("entity_id").as_uint();
            const auto result = gameplay_->pickup_item(record, entity_id);
            if (!result.ok) {
                fw::Json reply = fw::Json::Object{};
                reply["entity_id"] = fw::Json(static_cast<double>(entity_id));
                reply["success"] = fw::Json(false);
                ctx.reply("item.pickup_result", std::move(reply));
                *outcome = DispatchOutcome::Rejected;
                return;
            }
            emit_notifications(ctx, result.notifications, ctx.player_id());
            persist_player(record);
            *outcome = DispatchOutcome::Ok;
        });

    dispatcher_.register_handler(
        "item.equip_request", [this, load_player, reject](DispatchContext& ctx,
                                                          const fw::Json& payload,
                                                          DispatchOutcome* outcome) {
            PlayerRecord record;
            if (!load_player(ctx.player_id(), &record)) {
                reject(ctx, "player_not_found", outcome);
                return;
            }
            const auto result = gameplay_->equip_item(
                record, payload.at("item_id").as_uint(), payload.at("slot").as_string());
            if (!result.ok) {
                reject(ctx, result.reason, outcome);
                return;
            }
            emit_notifications(ctx, result.notifications, ctx.player_id());
            persist_player(record);
            *outcome = DispatchOutcome::Ok;
        });

    dispatcher_.register_handler(
        "item.unequip_request", [this, load_player, reject](DispatchContext& ctx,
                                                            const fw::Json& payload,
                                                            DispatchOutcome* outcome) {
            PlayerRecord record;
            if (!load_player(ctx.player_id(), &record)) {
                reject(ctx, "player_not_found", outcome);
                return;
            }
            const auto result = gameplay_->unequip_item(record, payload.at("item_id").as_uint());
            if (!result.ok) {
                reject(ctx, result.reason, outcome);
                return;
            }
            emit_notifications(ctx, result.notifications, ctx.player_id());
            persist_player(record);
            *outcome = DispatchOutcome::Ok;
        });

    dispatcher_.register_handler(
        "item.upgrade_request", [this, load_player, reject](DispatchContext& ctx,
                                                            const fw::Json& payload,
                                                            DispatchOutcome* outcome) {
            PlayerRecord record;
            if (!load_player(ctx.player_id(), &record)) {
                reject(ctx, "player_not_found", outcome);
                return;
            }
            const auto item_id = payload.at("item_id").as_uint();
            const auto target_star = static_cast<std::uint32_t>(
                payload.at("target_star").as_uint());
            const auto result = gameplay_->upgrade_item(record, item_id, target_star);
            if (!result.ok) {
                reject(ctx, result.reason, outcome);
                return;
            }
            emit_notifications(ctx, result.notifications, ctx.player_id());
            persist_player(record);

            AuditEvent event;
            event.type = AuditEventType::ItemUpgrade;
            event.player_id = ctx.player_id();
            event.session_id = ctx.session_id();
            event.timestamp_ms = nowMs();
            event.detail = fw::Json::Object{};
            event.detail["item_id"] = fw::Json(static_cast<double>(item_id));
            event.detail["target_star"] = fw::Json(static_cast<double>(target_star));
            audit_.append(event);
            *outcome = DispatchOutcome::Ok;
        });

    dispatcher_.register_handler(
        "quest.accept_request", [this, load_player, reject](DispatchContext& ctx,
                                                            const fw::Json& payload,
                                                            DispatchOutcome* outcome) {
            PlayerRecord record;
            if (!load_player(ctx.player_id(), &record)) {
                reject(ctx, "player_not_found", outcome);
                return;
            }
            const auto quest_id = static_cast<game::domain::TemplateId>(
                payload.at("quest_id").as_uint());
            const auto result = gameplay_->accept_quest(record, quest_id);
            if (!result.ok) {
                reject(ctx, result.reason, outcome);
                return;
            }
            emit_notifications(ctx, result.notifications, ctx.player_id());
            persist_player(record);
            *outcome = DispatchOutcome::Ok;
        });

    dispatcher_.register_handler(
        "quest.submit_request", [this, load_player, reject](DispatchContext& ctx,
                                                            const fw::Json& payload,
                                                            DispatchOutcome* outcome) {
            PlayerRecord record;
            if (!load_player(ctx.player_id(), &record)) {
                reject(ctx, "player_not_found", outcome);
                return;
            }
            const auto quest_id = static_cast<game::domain::TemplateId>(
                payload.at("quest_id").as_uint());
            const auto result = gameplay_->submit_quest(record, quest_id);
            if (!result.ok) {
                reject(ctx, result.reason, outcome);
                return;
            }
            emit_notifications(ctx, result.notifications, ctx.player_id());
            persist_player(record);

            AuditEvent event;
            event.type = AuditEventType::QuestReward;
            event.player_id = ctx.player_id();
            event.session_id = ctx.session_id();
            event.timestamp_ms = nowMs();
            event.detail = fw::Json::Object{};
            event.detail["quest_id"] = fw::Json(static_cast<double>(quest_id));
            audit_.append(event);
            *outcome = DispatchOutcome::Ok;
        });

    dispatcher_.register_handler(
        "chat.send", [this, load_player, reject](DispatchContext& ctx,
                                                 const fw::Json& payload,
                                                 DispatchOutcome* outcome) {
            PlayerRecord record;
            if (!load_player(ctx.player_id(), &record)) {
                reject(ctx, "player_not_found", outcome);
                return;
            }
            const auto result = gameplay_->send_chat(record, payload.at("channel").as_string(),
                                                     payload.at("text").as_string(),
                                                     static_cast<std::uint64_t>(nowMs()));
            if (!result.ok) {
                reject(ctx, result.reason, outcome);
                return;
            }
            emit_notifications(ctx, result.notifications, ctx.player_id());
            *outcome = DispatchOutcome::Ok;
        });

    dispatcher_.register_handler(
        "war.contribute", [this, load_player, reject](DispatchContext& ctx,
                                                      const fw::Json& payload,
                                                      DispatchOutcome* outcome) {
            PlayerRecord record;
            if (!load_player(ctx.player_id(), &record)) {
                reject(ctx, "player_not_found", outcome);
                return;
            }
            auto& runtime = gameplay_->state().runtimes[ctx.player_id()];
            const auto result = gameplay_->war_contribute(
                record, runtime, payload.at("target_id").as_uint(),
                payload.at("action").as_string(), static_cast<std::uint64_t>(nowMs()));
            if (!result.ok) {
                reject(ctx, result.reason, outcome);
                return;
            }
            emit_notifications(ctx, result.notifications, ctx.player_id());
            persist_player(record);

            // 国战结算：逐人落库奖励银两并写审计。
            if (result.settlement.has_value()) {
                const auto& settlement = *result.settlement;
                for (const auto& reward : settlement.rewards) {
                    auto stored = repository_->find_by_id(reward.player_id);
                    if (!stored.ok() || !stored.value().has_value()) {
                        continue;
                    }
                    PlayerRecord winner_record = *stored.value();
                    winner_record.silver += reward.silver;

                    AuditEvent event;
                    event.type = AuditEventType::SilverChange;
                    event.player_id = reward.player_id;
                    event.session_id = ctx.session_id();
                    event.timestamp_ms = nowMs();
                    event.detail = fw::Json::Object{};
                    event.detail["reason"] = fw::Json(std::string("war_result"));
                    event.detail["silver"] = fw::Json(static_cast<double>(reward.silver));
                    event.detail["contribution"] =
                        fw::Json(static_cast<double>(reward.contribution));
                    audit_.append(event);

                    persist_player(winner_record);
                }

                // 结算公告：所有在线玩家都收到结果，参战者带个人贡献，其他人为 0。
                // 发起人用 reply（回显 seq），其余用定向推送（seq=0）。
                std::vector<std::uint64_t> online_players;
                sessions_.authenticated_players(&online_players);
                for (const auto online_player : online_players) {
                    std::int64_t personal = 0;
                    for (const auto& reward : settlement.rewards) {
                        if (reward.player_id == online_player) {
                            personal = reward.contribution;
                            break;
                        }
                    }
                    fw::Json result_payload = fw::Json::Object{};
                    result_payload["winner"] =
                        fw::Json(std::string(war_winner_name(settlement.winner)));
                    result_payload["duration_ms"] =
                        fw::Json(static_cast<double>(settlement.duration_ms));
                    result_payload["personal_contribution"] =
                        fw::Json(static_cast<double>(personal));

                    if (online_player == ctx.player_id()) {
                        ctx.reply("war.result", result_payload);
                    } else {
                        std::uint64_t target_session = 0;
                        if (sessions_.find_session_by_player(online_player, &target_session)) {
                            ctx.broadcast_to(target_session, "war.result",
                                             std::move(result_payload));
                        }
                    }
                }
            }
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

void GameServer::emit_tick_notifications(
    TickLoop::TickContext& ctx,
    const std::vector<game::application::Notification>& notifications) {
    for (const auto& notification : notifications) {
        if (notification.target_player != 0) {
            std::uint64_t session_id = 0;
            if (!sessions_.find_session_by_player(notification.target_player, &session_id)) {
                continue;
            }
            ctx.send(session_id, notification.type, 0, notification.payload.dump());
            continue;
        }
        if (!notification.recipients.empty()) {
            // 显式收件人：按实体可见范围投递。序列化一次后复用。
            const std::string serialized = notification.payload.dump();
            for (const auto player_id : notification.recipients) {
                std::uint64_t session_id = 0;
                if (!sessions_.find_session_by_player(player_id, &session_id)) continue;
                ctx.send(session_id, notification.type, 0, serialized);
            }
            continue;
        }
        if (notification.aoi_broadcast) {
            // 其它 AOI 广播（战斗/任务/国战）发给全体在线玩家。
            std::vector<std::uint64_t> online;
            sessions_.authenticated_players(&online);
            // 序列化一次后复用：500 人同屏下避免 500× Json::dump()。
            const std::string serialized = notification.payload.dump();
            for (const auto player_id : online) {
                std::uint64_t session_id = 0;
                if (!sessions_.find_session_by_player(player_id, &session_id)) continue;
                ctx.send(session_id, notification.type, 0, serialized);
            }
            continue;
        }
        // 定向目标 0 且非 AOI：发给所有在线会话（如全局实体快照兜底）。
        std::vector<std::uint64_t> online;
        sessions_.authenticated_players(&online);
        for (const auto player_id : online) {
            std::uint64_t session_id = 0;
            if (!sessions_.find_session_by_player(player_id, &session_id)) continue;
            ctx.send(session_id, notification.type, 0, notification.payload.dump());
        }
    }
}

void GameServer::advance_monsters(TickLoop::TickContext& ctx) {
    if (gameplay_ == nullptr) return;
    // AI/实体快照按固定间隔推进；非推进帧直接返回，避免 500 人下逐帧装配
    // 观察列表带来的 O(在线数) 开销（此前每帧一次，tick P99 从 2ms 退化到 50ms）。
    if (ctx.tick() % game::application::kEntitySnapshotIntervalTicks != 0) return;

    // 装配当前在线玩家的权威位置快照。AI 只按位置决定追击/攻击，
    // 不读等级；位置直接取内存中的 MovementSystem——
    // 绝不在逻辑帧内做 DB 查询（500 人 × 60 tick/s 会拖垮 tick 并有线程风险）。
    std::vector<std::uint64_t> online;
    sessions_.authenticated_players(&online);
    std::vector<game::domain::PlayerObservation> players;
    players.reserve(online.size());
    for (const auto player_id : online) {
        const auto movement = movements_.find(player_id);
        if (!movement.has_value()) continue;
        game::domain::PlayerObservation observation;
        observation.player_id = player_id;
        observation.x = static_cast<std::int32_t>(movement->x);
        observation.y = static_cast<std::int32_t>(movement->y);
        observation.level = 1;  // AI 不读等级，仅位置参与距离判定。
        players.push_back(observation);
    }

    // 预筛能看见怪物的玩家由应用层完成（tick_monsters 内部按轮转批次投递），
    // 服务端不再重复扫描在线玩家 × 怪物。
    //
    // hp_base 仅在运行时 HP 未初始化时兜底；登录时已按职业配置设好 max_hp。
    const auto outcome = gameplay_->tick_monsters(
        ctx.tick(), players, static_cast<std::uint64_t>(game::application::kDefaultMaxMp));
    if (!outcome.notifications.empty()) {
        emit_tick_notifications(ctx, outcome.notifications);
    }
}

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
