#include "game/server/audit_log.hpp"

#include <mutex>

namespace game::server {

const char* auditEventTypeName(AuditEventType type) {
    switch (type) {
    case AuditEventType::Login: return "login";
    case AuditEventType::Logout: return "logout";
    case AuditEventType::ItemUpgrade: return "item_upgrade";
    case AuditEventType::ItemReward: return "item_reward";
    case AuditEventType::QuestReward: return "quest_reward";
    case AuditEventType::Trade: return "trade";
    case AuditEventType::SilverChange: return "silver_change";
    case AuditEventType::LevelUp: return "level_up";
    case AuditEventType::AdminAction: return "admin_action";
    case AuditEventType::SecurityViolation: return "security_violation";
    }
    return "unknown";
}

AuditLog::AuditLog(Sink sink) : sink_(std::move(sink)) {}

std::string AuditLog::computeHash(const std::string& previous_hash,
                                  const std::string& payload) {
    // 哈希链：把前一条的哈希与本条内容一起哈希。
    // 改动任何一条，后续所有哈希都会对不上。
    const std::string combined = previous_hash + "\n" + payload;
    return fw::toHex(fw::sha256(combined));
}

std::string AuditLog::append(const AuditEvent& event) {
    fw::Json record = fw::Json::Object{};
    record["type"] = fw::Json(std::string(auditEventTypeName(event.type)));
    record["player_id"] = fw::Json(static_cast<double>(event.player_id));
    record["session_id"] = fw::Json(static_cast<double>(event.session_id));
    record["timestamp_ms"] = fw::Json(static_cast<double>(event.timestamp_ms));
    record["detail"] = event.detail.is_null() ? fw::Json(fw::Json::Object{}) : event.detail;
    const std::string payload = record.dump();

    std::string hash;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        hash = computeHash(head_, payload);
        entries_.push_back(payload);
        hashes_.push_back(hash);
        head_ = hash;
    }

    // 落盘在锁外：IO 慢，不该阻塞其他审计写入。
    if (sink_) {
        sink_(payload + " " + hash);
    }
    return hash;
}

std::string AuditLog::chain_head() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return head_;
}

std::size_t AuditLog::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}

std::vector<std::string> AuditLog::entries() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_;
}

bool AuditLog::verify_chain() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string previous = "genesis";
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        const std::string expected = computeHash(previous, entries_[i]);
        if (expected != hashes_[i]) {
            return false;
        }
        previous = hashes_[i];
    }
    return previous == head_;
}

void AuditLog::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
    hashes_.clear();
    head_ = "genesis";
}

} // namespace game::server
