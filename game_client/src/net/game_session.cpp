#include "game_client/net/game_session.hpp"

#include <algorithm>
#include <utility>

#include "game/protocol/protocol.hpp"

namespace game::client {

namespace {

fw::SessionConfig make_transport_config(const GameSessionConfig& config) {
    fw::SessionConfig transport;
    transport.heartbeat_interval = config.heartbeat_interval;
    transport.heartbeat_timeout = config.heartbeat_timeout;
    transport.max_frame_bytes = kDefaultMaxFrameBytes;
    return transport;
}

std::chrono::milliseconds backoff_for(const GameSessionConfig& config, std::uint64_t attempt) {
    // 指数退避，显式封顶；避免重连风暴，也避免整数溢出。
    const std::uint64_t base = static_cast<std::uint64_t>(config.reconnect_base_delay.count());
    const std::uint64_t cap = static_cast<std::uint64_t>(config.reconnect_max_delay.count());
    const std::uint64_t shift = std::min<std::uint64_t>(attempt, 20);
    const std::uint64_t scaled = base << shift;
    const std::uint64_t clamped = std::min<std::uint64_t>(scaled, cap);
    return std::chrono::milliseconds(static_cast<std::int64_t>(clamped));
}

} // namespace

GameSession::GameSession(GameSessionConfig config, SessionFactory factory)
    : config_(std::move(config)),
      factory_(std::move(factory)),
      inbox_(config_.max_inbox_messages) {}

GameSession::~GameSession() { stop(); }

fw::Result<void> GameSession::start() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_ != ConnectionState::Offline) {
            return fw::make_error(fw::ErrorCode::AlreadyExists, "客户端会话已启动");
        }
        login_required_ = true;
        authenticated_ = false;
        generation_ = 0;
        seq_ = kFirstRequestSeq;
        reconnect_attempts_ = 0;
    }
    connect(std::chrono::steady_clock::now());
    return {};
}

void GameSession::stop() {
    std::unique_ptr<fw::ISession> current;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ++generation_;
        state_ = ConnectionState::Offline;
        authenticated_ = false;
        current.swap(session_);
    }
    if (current) current->close();
    retire_all();
    inbox_.clear();
}

void GameSession::update(std::chrono::steady_clock::time_point now) {
    // retired_ 会话的 I/O 线程已经退出；在这里析构不会在回调栈内 join 自己。
    retire_all();

    std::chrono::steady_clock::time_point retry_at{};
    bool should_connect = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (session_ && !session_->connected() && state_ == ConnectionState::Reconnecting) {
            retired_.push_back(std::move(session_));
        }
        if (state_ == ConnectionState::Reconnecting && now >= next_retry_) {
            should_connect = true;
            retry_at = now;
        }
    }
    if (should_connect) connect(retry_at);
}

fw::Result<void> GameSession::send(const std::string& type, fw::Json payload) {
    const auto message_type = protocol::messageTypeFromName(type);
    if (!message_type.has_value()) {
        return fw::make_error(fw::ErrorCode::InvalidArgument, "未知客户端消息类型: " + type);
    }
    auto validated = protocol::validateMessagePayload(*message_type, payload);
    if (!validated.ok()) {
        return fw::make_error(fw::ErrorCode::ProtocolError, validated.error().message);
    }

    fw::SessionMessage message;
    message.type = type;
    message.data = std::move(payload);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!session_ || !session_->connected()) {
            return fw::make_error(fw::ErrorCode::NetworkError, "客户端会话未连接");
        }
        message.seq = seq_++;
        auto sent = session_->send(std::move(message));
        if (!sent.ok()) return sent;
        ++sent_messages_;
    }
    return {};
}

bool GameSession::drain(std::vector<fw::SessionMessage>* out) { return inbox_.drain(out); }

ConnectionState GameSession::state() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_;
}

bool GameSession::authenticated() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return authenticated_;
}

std::string GameSession::last_error() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_error_;
}

std::uint64_t GameSession::next_seq() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return seq_;
}

std::uint64_t GameSession::reconnect_attempts() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return reconnect_attempts_;
}

std::uint64_t GameSession::sent_messages() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return sent_messages_;
}

void GameSession::connect(std::chrono::steady_clock::time_point now) {
    const auto transport_config = make_transport_config(config_);
    auto created = factory_ ? factory_(transport_config) : fw::make_tcp_session(transport_config);
    if (!created) {
        std::lock_guard<std::mutex> lock(mutex_);
        last_error_ = "会话工厂返回空实例";
        state_ = ConnectionState::Failed;
        next_retry_ = now + backoff_for(config_, reconnect_attempts_);
        return;
    }

    std::uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        generation = ++generation_;
        session_ = std::move(created);
        state_ = ConnectionState::Connecting;
        ++reconnect_attempts_;
    }

    auto connected = session_->connect(
        config_.endpoint,
        [this](fw::SessionMessage message) { on_message(std::move(message)); },
        [this, generation](std::string reason) { on_close(generation, std::move(reason)); });

    if (!connected.ok()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            last_error_ = connected.error().message;
            if (generation == generation_) {
                state_ = ConnectionState::Reconnecting;
                next_retry_ = std::chrono::steady_clock::now() +
                              backoff_for(config_, reconnect_attempts_);
            }
        }
        retire_current();
        return;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (generation != generation_ || state_ != ConnectionState::Connecting) {
            // 连接刚建立就断开：由 on_close 负责安排重连。
            return;
        }
        state_ = ConnectionState::Handshaking;
        last_error_.clear();
    }
    (void)send_handshake();
}

void GameSession::on_message(fw::SessionMessage message) {
    if (message.type == "session.hello_ok") {
        const auto major = message.data.has("version_major")
                               ? message.data.at("version_major").as_uint()
                               : 0;
        const auto minor = message.data.has("version_minor")
                               ? message.data.at("version_minor").as_uint()
                               : 0;
        if (!protocol::isCompatible(
                protocol::ProtocolVersion{static_cast<std::uint16_t>(major),
                                          static_cast<std::uint16_t>(minor)},
                protocol::kProtocolVersion)) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                last_error_ = "协议版本不兼容";
                state_ = ConnectionState::Failed;
            }
            inbox_.push(std::move(message));
            return;
        }
        bool should_login = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            should_login = state_ == ConnectionState::Handshaking && login_required_;
        }
        if (should_login) {
            // 登录在 I/O 线程里只入队，不做阻塞操作；send() 会自行加锁。
            (void)send_login();
        }
    } else if (message.type == "session.login_result") {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            authenticated_ = true;
            login_required_ = true;
            state_ = ConnectionState::Online;
            last_error_.clear();
            reconnect_attempts_ = 0;
        }
    } else if (message.type == "session.error") {
        std::lock_guard<std::mutex> lock(mutex_);
        last_error_ = message.data.has("message")
                          ? message.data.at("message").as_string()
                          : std::string("服务端返回错误");
    }
    inbox_.push(std::move(message));
}

void GameSession::on_close(std::uint64_t generation, std::string reason) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (generation != generation_ || state_ == ConnectionState::Offline) return;
    last_error_ = std::move(reason);
    authenticated_ = false;
    login_required_ = true;
    state_ = ConnectionState::Reconnecting;
    next_retry_ = std::chrono::steady_clock::now() +
                  backoff_for(config_, reconnect_attempts_);
}

fw::Result<void> GameSession::send_handshake() {
    fw::Json payload = fw::Json::Object{};
    payload["version_major"] = fw::Json(static_cast<double>(protocol::kProtocolVersion.major));
    payload["version_minor"] = fw::Json(static_cast<double>(protocol::kProtocolVersion.minor));
    payload["client_build"] = fw::Json(config_.client_build);
    return send("session.hello", std::move(payload));
}

fw::Result<void> GameSession::send_login() {
    fw::Json payload = fw::Json::Object{};
    payload["account"] = fw::Json(config_.account);
    payload["token"] = fw::Json(config_.token);
    return send("session.login", std::move(payload));
}

void GameSession::retire_current() {
    std::unique_ptr<fw::ISession> current;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        current.swap(session_);
        if (current) retired_.push_back(std::move(current));
    }
}

void GameSession::retire_all() {
    std::vector<std::unique_ptr<fw::ISession>> retired;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        retired.swap(retired_);
    }
    // unique_ptr 在这里析构：join 发生在主线程，不在 I/O 回调栈内。
    retired.clear();
}

} // namespace game::client
