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
        return false;
    }
    state.target_x = target_x;
    state.target_y = target_y;
    state.moving = true;
    return true;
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
        const double remaining = distance(state.x, state.y, state.target_x, state.target_y);
        if (remaining <= kMoveArrivalEpsilon) {
            state.x = state.target_x;
            state.y = state.target_y;
            state.moving = false;
            changed.emplace(entry.first, MovementStep{entry.first, state.x, state.y, true});
            continue;
        }
        const double advance = std::min(remaining, step);
        const double ratio = advance / remaining;
        state.x += (state.target_x - state.x) * ratio;
        state.y += (state.target_y - state.y) * ratio;
        const bool arrived = distance(state.x, state.y, state.target_x, state.target_y) <=
                             kMoveArrivalEpsilon;
        if (arrived) {
            state.x = state.target_x;
            state.y = state.target_y;
            state.moving = false;
        }
        changed.emplace(entry.first, MovementStep{entry.first, state.x, state.y, arrived});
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
