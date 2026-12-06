#include "game/server/session_registry.hpp"

#include <algorithm>

namespace game::server {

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
                                   std::uint64_t player_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) {
        return false;
    }
    it->second.account = account;
    it->second.player_id = player_id;
    it->second.state = SessionState::Authenticated;
    return true;
}

void SessionRegistry::deauthenticate(std::uint64_t session_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) {
        return;
    }
    it->second.account.clear();
    it->second.player_id = 0;
    it->second.state = SessionState::Connected;
}

bool SessionRegistry::find_session_by_player(std::uint64_t player_id,
                                            std::uint64_t* session_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& entry : sessions_) {
        if (entry.second.player_id == player_id &&
            entry.second.state == SessionState::Authenticated) {
            if (session_id != nullptr) {
                *session_id = entry.first;
            }
            return true;
        }
    }
    return false;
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
