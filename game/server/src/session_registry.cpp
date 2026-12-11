#include "game/server/session_registry.hpp"

#include <algorithm>

#include "framework/serial/sha256.hpp"

namespace game::server {

std::string SessionRegistry::hashToken(const std::string& token) {
    return fw::toHex(fw::sha256(token));
}

namespace {

// token 绑定键：账号 + token 摘要。分隔符用 NUL，避免账号里含冒号造成歧义。
std::string tokenKey(const std::string& account, const std::string& token_hash) {
    std::string key = account;
    key.push_back('\0');
    key += token_hash;
    return key;
}

} // namespace

bool SessionRegistry::register_session(std::uint64_t session_id, const std::string& peer_ip) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (sessions_.find(session_id) != sessions_.end()) {
        return false;
    }
    const std::size_t current = ip_counts_[peer_ip];
    if (config_.max_connections_per_ip > 0 && current >= config_.max_connections_per_ip) {
        return false;
    }

    SessionInfo info;
    info.session_id = session_id;
    info.peer_ip = peer_ip;
    info.state = SessionState::Connected;
    info.connected_at = std::chrono::steady_clock::now();
    sessions_.emplace(session_id, std::move(info));
    ip_counts_[peer_ip] = current + 1;
    rates_.emplace(session_id, RateState{});
    return true;
}

void SessionRegistry::unregister_session(std::uint64_t session_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) {
        return;
    }
    const auto ip = it->second.peer_ip;
    // 释放该会话占用的 token 绑定：断线后同一 token 可在新会话重新登录。
    if (!it->second.token_key.empty()) {
        const auto token_it = token_sessions_.find(it->second.token_key);
        if (token_it != token_sessions_.end() && token_it->second == session_id) {
            token_sessions_.erase(token_it);
        }
    }
    // 释放 player_id 反向索引。
    if (it->second.player_id != 0) {
        const auto player_it = player_sessions_.find(it->second.player_id);
        if (player_it != player_sessions_.end() && player_it->second == session_id) {
            player_sessions_.erase(player_it);
        }
    }
    sessions_.erase(it);
    rates_.erase(session_id);

    const auto count_it = ip_counts_.find(ip);
    if (count_it != ip_counts_.end()) {
        if (count_it->second > 1) {
            --count_it->second;
        } else {
            ip_counts_.erase(count_it);
        }
    }
}

bool SessionRegistry::exists(std::uint64_t session_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = sessions_.find(session_id);
    return it != sessions_.end() && it->second.state != SessionState::Closed;
}

bool SessionRegistry::find(std::uint64_t session_id, SessionInfo* out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) {
        return false;
    }
    if (out != nullptr) {
        *out = it->second;
    }
    return true;
}

bool SessionRegistry::authenticate(std::uint64_t session_id, const std::string& account,
                                   std::uint64_t player_id, const std::string& token,
                                   std::uint64_t* displaced_session_id) {
    if (displaced_session_id != nullptr) *displaced_session_id = 0;
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) {
        return false;
    }

    // 先释放本会话可能持有的旧绑定（重复登录场景）。
    if (!it->second.token_key.empty()) {
        const auto old = token_sessions_.find(it->second.token_key);
        if (old != token_sessions_.end() && old->second == session_id) {
            token_sessions_.erase(old);
        }
        it->second.token_key.clear();
    }

    if (!token.empty()) {
        const std::string key = tokenKey(account, hashToken(token));
        const auto bound = token_sessions_.find(key);
        if (bound != token_sessions_.end() && bound->second != session_id) {
            // 同一账号 token 已在线：新会话接管，旧会话由组合根踢下线。
            if (displaced_session_id != nullptr) *displaced_session_id = bound->second;
        }
        token_sessions_[key] = session_id;
        it->second.token_key = key;
    }
    // 先移除本会话旧的 player 索引（重复登录场景）。
    if (it->second.player_id != 0) {
        const auto old_player = player_sessions_.find(it->second.player_id);
        if (old_player != player_sessions_.end() && old_player->second == session_id) {
            player_sessions_.erase(old_player);
        }
    }
    // 新玩家 ID 可能已被旧会话持有（接管场景），一并覆盖。
    player_sessions_[player_id] = session_id;
    it->second.account = account;
    it->second.player_id = player_id;
    it->second.state = SessionState::Authenticated;
    return true;
}

bool SessionRegistry::authenticate(std::uint64_t session_id, const std::string& account,
                                   std::uint64_t player_id) {
    return authenticate(session_id, account, player_id, std::string{});
}

void SessionRegistry::deauthenticate(std::uint64_t session_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) {
        return;
    }
    if (!it->second.token_key.empty()) {
        const auto token_it = token_sessions_.find(it->second.token_key);
        if (token_it != token_sessions_.end() && token_it->second == session_id) {
            token_sessions_.erase(token_it);
        }
    }
    it->second.token_key.clear();
    it->second.account.clear();
    if (it->second.player_id != 0) {
        const auto player_it = player_sessions_.find(it->second.player_id);
        if (player_it != player_sessions_.end() && player_it->second == session_id) {
            player_sessions_.erase(player_it);
        }
    }
    it->second.player_id = 0;
    it->second.state = SessionState::Connected;
}

bool SessionRegistry::find_session_by_player(std::uint64_t player_id,
                                            std::uint64_t* session_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = player_sessions_.find(player_id);
    if (it == player_sessions_.end()) return false;
    if (session_id != nullptr) *session_id = it->second;
    return true;
}

void SessionRegistry::authenticated_players(std::vector<std::uint64_t>* out) const {
    if (out == nullptr) return;
    out->clear();
    std::lock_guard<std::mutex> lock(mutex_);
    out->reserve(player_sessions_.size());
    for (const auto& entry : player_sessions_) {
        out->push_back(entry.first);
    }
}

bool SessionRegistry::allow_message(std::uint64_t session_id, bool* should_disconnect) {
    if (should_disconnect != nullptr) {
        *should_disconnect = false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto session_it = sessions_.find(session_id);
    if (session_it == sessions_.end()) {
        return false;
    }
    const auto rate_it = rates_.find(session_id);
    if (rate_it == rates_.end()) {
        return false;
    }

    const auto now = std::chrono::steady_clock::now();
    auto& stamps = rate_it->second.stamps;
    // 丢弃窗口外的记录。
    const auto window = config_.window;
    while (!stamps.empty() && now - stamps.front() >= window) {
        stamps.pop_front();
    }

    if (config_.max_messages_per_window > 0 &&
        stamps.size() >= config_.max_messages_per_window) {
        if (config_.disconnect_on_exceed && should_disconnect != nullptr) {
            *should_disconnect = true;
        }
        return false;
    }

    stamps.push_back(now);
    return true;
}

std::size_t SessionRegistry::session_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return sessions_.size();
}

std::size_t SessionRegistry::connection_count_for_ip(const std::string& peer_ip) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = ip_counts_.find(peer_ip);
    return it == ip_counts_.end() ? 0 : it->second;
}

std::size_t SessionRegistry::authenticated_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::size_t count = 0;
    for (const auto& entry : sessions_) {
        if (entry.second.state == SessionState::Authenticated) {
            ++count;
        }
    }
    return count;
}

} // namespace game::server
