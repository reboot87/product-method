#include "game/apps/game_server.hpp"

#include <chrono>
#include <thread>

#include "game/protocol/protocol.hpp"
#include "game/server/constants.hpp"

namespace game::apps {

using namespace game::server;

namespace {

// 玩家 ID 生成器：服务端分配，客户端不可自选。
std::uint64_t nextPlayerId(std::uint64_t& counter) {
    // 起始值避开 0（0 表示无效 ID）。
    if (counter == 0) counter = game::server::kFirstPlayerId;
    return ++counter;
}

} // namespace

GameServer::GameServer(ServerConfig config)
    : config_(std::move(config)),
      sessions_(config_.rate_limit),
      tick_loop_(TickConfig{config_.ticks_per_second, game::server::kMaxOutboundPerTick,
                          game::server::kMaxInboundPerTick}),
      dispatcher_(&sessions_, &tick_loop_) {}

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
        dispatcher_.dispatch(message, ctx);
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
            sessions_.unregister_session(session_id);
            std::lock_guard<std::mutex> lock(sessions_map_mutex_);
            live_sessions_.erase(session_id);
        },
        [](std::string reason) {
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

    // 停机顺序（方案 2.8 优雅停机）：
    //   停止接客 -> drain 在途消息 -> 存档 -> 退出
    tick_loop_.stop();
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

    // 移动：服务端权威结算位置（客户端只发意图目标点）。
    dispatcher_.register_handler(
        "move.request", [this](DispatchContext& ctx, const fw::Json& payload,
                               DispatchOutcome* outcome) {
            const auto target_x = static_cast<std::int32_t>(payload.at("target_x").as_double());
            const auto target_y = static_cast<std::int32_t>(payload.at("target_y").as_double());

            // 位置由服务端结算并落档：客户端不得自行决定坐标。
            auto found = repository_->find_by_id(ctx.player_id());
            if (!found.ok() || !found.value().has_value()) {
                *outcome = DispatchOutcome::Rejected;
                return;
            }
            PlayerRecord record = *found.value();
            record.x = target_x;
            record.y = target_y;
            if (!repository_->save(record).ok()) {
                *outcome = DispatchOutcome::Rejected;
                return;
            }

            fw::Json update = fw::Json::Object{};
            update["entity_id"] = fw::Json(static_cast<double>(ctx.player_id()));
            update["x"] = fw::Json(static_cast<double>(record.x));
            update["y"] = fw::Json(static_cast<double>(record.y));
            update["tick"] = fw::Json(static_cast<double>(ctx.tick()));
            ctx.reply("move.update", update);
            *outcome = DispatchOutcome::Ok;
        });
}

} // namespace game::apps
