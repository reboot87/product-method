#include "game/server/aoi_broadcaster.hpp"

#include <algorithm>
#include <set>

namespace game::server {

AoiBroadcaster::AoiBroadcaster(AoiBroadcastConfig config)
    : config_(config),
      grid_(config.cell_size, config.columns, config.rows) {}

bool AoiBroadcaster::add_receiver(std::uint64_t entity_id, int x, int y) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (receivers_.find(entity_id) != receivers_.end()) {
        return false;
    }
    if (!grid_.insert(entity_id, x, y)) {
        return false;
    }
    receivers_[entity_id] = AoiEntityState{entity_id, x, y};
    return true;
}

bool AoiBroadcaster::remove_receiver(std::uint64_t entity_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = receivers_.find(entity_id);
    if (it == receivers_.end()) {
        return false;
    }
    receivers_.erase(it);
    grid_.remove(entity_id);
    return true;
}

bool AoiBroadcaster::move_receiver(std::uint64_t entity_id, int x, int y) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = receivers_.find(entity_id);
    if (it == receivers_.end()) {
        return false;
    }
    if (!grid_.move(entity_id, x, y)) {
        return false;
    }
    it->second.x = x;
    it->second.y = y;
    return true;
}

bool AoiBroadcaster::has_receiver(std::uint64_t entity_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return receivers_.find(entity_id) != receivers_.end();
}

std::size_t AoiBroadcaster::receiver_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return receivers_.size();
}

std::size_t AoiBroadcaster::grid_entity_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return grid_.entityCount();
}

std::vector<std::uint64_t> AoiBroadcaster::broadcast_targets(
    const AoiBroadcastRequest& request) {
    std::vector<std::uint64_t> targets;
    // 整段持锁：网格查询与接收者表必须来自同一份一致快照，
    // 否则并发移除接收者时可能读到已失效的实体。
    std::lock_guard<std::mutex> lock(mutex_);
    const auto source = receivers_.find(request.source_id);
    if (source == receivers_.end()) {
        return targets;
    }

    // 兴趣过滤 + 距离裁剪：
    // queryCircle 先按格子范围粗筛，再做精确距离判定。
    // 复杂度取决于视野内的实体数，与场景总实体数无关。
    const auto visible = grid_.queryCircle(source->second.x, source->second.y,
                                          config_.view_radius);

    for (const auto entity_id : visible) {
        if (entity_id == request.source_id) {
            // 源实体自己不需要收到「自己移动了」的广播。
            continue;
        }
        if (receivers_.find(entity_id) == receivers_.end()) {
            continue;
        }
        if (targets.size() >= config_.max_broadcasts_per_tick) {
            // 广播风暴保护：超出的接收者本帧收不到。
            break;
        }
        targets.push_back(entity_id);
    }
    // 稳定顺序：广播内容必须确定，否则同样输入会产生不同输出，无法复现。
    std::sort(targets.begin(), targets.end());
    return targets;
}

std::vector<std::uint64_t> AoiBroadcaster::newly_visible(
    std::uint64_t receiver_id,
    const std::unordered_map<std::uint64_t, std::uint64_t>& seen) {
    std::vector<std::uint64_t> result;
    std::lock_guard<std::mutex> lock(mutex_);
    const auto receiver = receivers_.find(receiver_id);
    if (receiver == receivers_.end()) {
        return result;
    }

    const auto visible = grid_.queryCircle(receiver->second.x, receiver->second.y,
                                          config_.view_radius);
    for (const auto entity_id : visible) {
        if (entity_id == receiver_id) {
            continue;
        }
        // seen 里没有的才是「新进入视野」。
        if (seen.find(entity_id) == seen.end()) {
            result.push_back(entity_id);
        }
    }
    // 稳定顺序：广播给客户端时顺序必须确定，否则同内容多次推送会有差异。
    std::sort(result.begin(), result.end());
    return result;
}

} // namespace game::server
