#include "game/server/movement_system.hpp"

#include <algorithm>
#include <cmath>
#include <map>

namespace game::server {

namespace {

double distance(double ax, double ay, double bx, double by) {
    return std::hypot(bx - ax, by - ay);
}

} // namespace

MovementSystem::MovementSystem(double speed_per_second, std::uint32_t ticks_per_second)
    : speed_per_second_(speed_per_second > 0.0 ? speed_per_second
                                               : kDefaultMoveSpeedPerSecond),
      ticks_per_second_(ticks_per_second > 0 ? ticks_per_second
                                             : kDefaultMoveTicksPerSecond) {}

double MovementSystem::step_distance() const noexcept {
    return speed_per_second_ / static_cast<double>(ticks_per_second_);
}

void MovementSystem::place(std::uint64_t entity_id, double x, double y) {
    std::lock_guard<std::mutex> lock(mutex_);
    MovementState& state = states_[entity_id];
    state.x = x;
    state.y = y;
    state.target_x = x;
    state.target_y = y;
    state.moving = false;
    paths_.erase(entity_id);
}

bool MovementSystem::set_target(std::uint64_t entity_id, double target_x, double target_y) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = states_.find(entity_id);
    if (it == states_.end()) return false;
    MovementState& state = it->second;
    if (distance(state.x, state.y, target_x, target_y) <= kMoveArrivalEpsilon) {
        state.target_x = state.x;
        state.target_y = state.y;
        state.moving = false;
        paths_.erase(entity_id);
        return false;
    }
    paths_.erase(entity_id);
    state.target_x = target_x;
    state.target_y = target_y;
    state.moving = true;
    return true;
}

bool MovementSystem::set_path(std::uint64_t entity_id,
                              const std::vector<Waypoint>& waypoints) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = states_.find(entity_id);
    if (it == states_.end() || waypoints.empty()) return false;
    MovementState& state = it->second;

    PathProgress progress;
    progress.points.reserve(waypoints.size());
    // 跳过起点及与当前位置重合的 waypoint，避免首帧原地等待。
    for (const Waypoint& point : waypoints) {
        if (distance(state.x, state.y, point.x, point.y) <= kMoveArrivalEpsilon) {
            continue;
        }
        progress.points.push_back(point);
    }
    if (progress.points.empty()) {
        state.target_x = state.x;
        state.target_y = state.y;
        state.moving = false;
        paths_.erase(entity_id);
        return false;
    }
    state.target_x = progress.points.front().x;
    state.target_y = progress.points.front().y;
    state.moving = true;
    paths_[entity_id] = std::move(progress);
    return true;
}

void MovementSystem::advance_to_waypoint(std::uint64_t entity_id, MovementState& state,
                                         PathProgress* path, double step) {
    // 一帧的步长预算可跨多个 waypoint：短 waypoint 不该浪费整帧，
    // 否则密集路径会让角色看起来一顿一顿的。
    double budget = step;
    // 注意：这里不能用 kMoveArrivalEpsilon 作为预算下限。
    // 120 tick/s、12 单位/秒时单帧步长仅 0.1，小于 0.5 的到达阈值；
    // 用阈值判断会让每帧都直接跳过推进，角色完全不动。
    while (state.moving && budget > 1e-9) {
        const double remaining = distance(state.x, state.y, state.target_x, state.target_y);
        if (remaining > kMoveArrivalEpsilon) {
            const double advance = std::min(remaining, budget);
            const double ratio = advance / remaining;
            state.x += (state.target_x - state.x) * ratio;
            state.y += (state.target_y - state.y) * ratio;
            budget -= advance;
        }
        if (distance(state.x, state.y, state.target_x, state.target_y) >
            kMoveArrivalEpsilon) {
            break;
        }
        state.x = state.target_x;
        state.y = state.target_y;

        const bool has_next = path != nullptr && path->index + 1 < path->points.size();
        if (!has_next) {
            state.moving = false;
            if (path != nullptr) paths_.erase(entity_id);
            break;
        }
        ++path->index;
        state.target_x = path->points[path->index].x;
        state.target_y = path->points[path->index].y;
    }
}

std::vector<MovementStep> MovementSystem::advance() {
    std::vector<MovementStep> steps;
    std::lock_guard<std::mutex> lock(mutex_);
    if (states_.empty()) return steps;

    // 用 map 中转，保证返回顺序按 entity_id 升序（确定性、可复现）。
    std::map<std::uint64_t, MovementStep> changed;
    const double step = step_distance();

    for (auto& entry : states_) {
        MovementState& state = entry.second;
        if (!state.moving) continue;
        const double before_x = state.x;
        const double before_y = state.y;
        const bool was_moving = state.moving;

        auto path_it = paths_.find(entry.first);
        PathProgress* path = path_it == paths_.end() ? nullptr : &path_it->second;
        advance_to_waypoint(entry.first, state, path, step);

        const bool moved = distance(before_x, before_y, state.x, state.y) > 0.0;
        if (moved || !was_moving || !state.moving) {
            changed.emplace(entry.first,
                            MovementStep{entry.first, state.x, state.y, !state.moving});
        }
    }

    steps.reserve(changed.size());
    for (const auto& entry : changed) {
        steps.push_back(entry.second);
    }
    return steps;
}

void MovementSystem::remove(std::uint64_t entity_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    states_.erase(entity_id);
    paths_.erase(entity_id);
}

std::optional<MovementState> MovementSystem::find(std::uint64_t entity_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = states_.find(entity_id);
    if (it == states_.end()) return std::nullopt;
    return it->second;
}

std::size_t MovementSystem::size() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return states_.size();
}

} // namespace game::server
