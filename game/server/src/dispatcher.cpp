#include "game/server/dispatcher.hpp"

#include "game/protocol/protocol.hpp"

namespace game::server {

namespace {

// 需要登录态才能访问的消息前缀/名称。
// 握手与登录本身不需要登录态；其余业务消息一律要求。
bool requiresAuthenticationImpl(const std::string& type) {
    return type != "session.hello" && type != "session.login" && type != "session.logout";
}

// 记录一条安全违规原因（组合据此断线并写审计）。
void setViolation(std::string* violation, std::string reason) {
    if (violation != nullptr) {
        *violation = std::move(reason);
    }
}

} // namespace

GameDispatcher::GameDispatcher(SessionRegistry* sessions, TickLoop* tick)
    : sessions_(sessions), tick_(tick) {}

void GameDispatcher::register_handler(const std::string& type, MessageHandler handler) {
    handlers_[type] = std::move(handler);
}

bool GameDispatcher::requiresAuthentication(const std::string& type) {
    return requiresAuthenticationImpl(type);
}

DispatchOutcome GameDispatcher::dispatch(const InboundMessage& message,
                                        TickLoop::TickContext& tick,
                                        std::string* violation) {
    if (violation != nullptr) violation->clear();

    // 1) 速率限制：先于任何解析工作，避免恶意客户端用解析开销打垮服务端。
    bool should_disconnect = false;
    if (sessions_ != nullptr &&
        !sessions_->allow_message(message.session_id, &should_disconnect)) {
        ++rejected_;
        if (should_disconnect) {
            // 触发踢下线：关闭会话由外部的会话管理层负责。
            // 这里只标记，避免在逻辑线程里做 socket 操作。
            setViolation(violation, "rate_limit_exceeded");
        }
        return DispatchOutcome::RateLimited;
    }

    // 2) 解析消息类型。
    const auto type = protocol::messageTypeFromName(message.type);
    if (!type.has_value()) {
        ++rejected_;
        setViolation(violation, "unknown_message_type");
        return DispatchOutcome::UnknownMessage;
    }

    // 3) 解析载荷。
    auto parsed = fw::Json::parse(message.payload);
    if (!parsed.ok()) {
        ++rejected_;
        setViolation(violation, "malformed_json");
        return DispatchOutcome::Rejected;
    }
    const fw::Json& payload = parsed.value();

    // 4) 协议层字段校验（越界、类型错、未知字段一律拒绝）。
    auto validated = protocol::validateMessagePayload(*type, payload);
    if (!validated.ok()) {
        ++rejected_;
        setViolation(violation, validated.error().message);
        return DispatchOutcome::Rejected;
    }

    // 5) 登录态检查。
    if (sessions_ != nullptr && requiresAuthentication(message.type)) {
        SessionInfo info;
        if (!sessions_->find(message.session_id, &info) ||
            info.state != SessionState::Authenticated) {
            ++rejected_;
            setViolation(violation, "not_authenticated");
            return DispatchOutcome::NotAuthenticated;
        }
    }

    // 6) 路由到用例。
    const auto handler = handlers_.find(message.type);
    if (handler == handlers_.end()) {
        ++rejected_;
        return DispatchOutcome::UnknownMessage;
    }

    DispatchContext context(tick);
    context.session_id_ = message.session_id;
    context.seq_ = message.seq;
    if (sessions_ != nullptr) {
        SessionInfo info;
        if (sessions_->find(message.session_id, &info)) {
            context.player_id_ = info.player_id;
        }
    }

    DispatchOutcome outcome = DispatchOutcome::Ok;
    handler->second(context, payload, &outcome);
    if (outcome == DispatchOutcome::Ok) {
        ++handled_;
    } else {
        ++rejected_;
    }
    return outcome;
}

} // namespace game::server
