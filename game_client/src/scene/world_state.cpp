#include "game_client/scene/world_state.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "game_client/constants.hpp"

namespace game::client {

namespace {

double number(const fw::Json& data, std::string_view key, double fallback = 0.0) {
    return data.has(key) && data.at(key).is_number() ? data.at(key).as_double() : fallback;
}

std::uint64_t uint_number(const fw::Json& data, std::string_view key,
                          std::uint64_t fallback = 0) {
    return data.has(key) && data.at(key).is_number() ? data.at(key).as_uint() : fallback;
}

std::string text(const fw::Json& data, std::string_view key, std::string fallback = {}) {
    return data.has(key) && data.at(key).is_string() ? data.at(key).as_string()
                                                     : std::move(fallback);
}

double distance(double ax, double ay, double bx, double by) {
    return std::hypot(bx - ax, by - ay);
}

template <class T>
void trim_back(std::vector<T>* values, std::size_t limit) {
    if (values->size() > limit) {
        const auto remove_count = static_cast<typename std::vector<T>::difference_type>(
            values->size() - limit);
        values->erase(values->begin(), values->begin() + remove_count);
    }
}

// 与 game/domain/world_map.hpp 的 TerrainKind 数值对齐；客户端不引入领域依赖。
constexpr int kTerrainWater = 3;
constexpr int kTerrainWall = 4;
constexpr int kTerrainForest = 5;

} // namespace

int MapView::terrain_at(int x, int y) const {
    if (!received || x < 0 || y < 0 || x >= columns || y >= rows) return -1;
    int result = 0;  // 默认草地
    for (const auto& rect : rects) {
        if (x >= rect.x && x < rect.x + rect.w && y >= rect.y && y < rect.y + rect.h) {
            result = rect.kind;
        }
    }
    return result;
}

bool MapView::is_blocked(int x, int y) const {
    const int kind = terrain_at(x, y);
    return kind < 0 || kind == kTerrainWater || kind == kTerrainWall ||
           kind == kTerrainForest;
}

WorldState::WorldState() = default;

void WorldState::apply_message(const fw::SessionMessage& message) {
    const fw::Json& data = message.data;
    if (message.type == "session.hello_ok") {
        ui_.tick_rate = static_cast<std::uint32_t>(uint_number(data, "tick_rate"));
        push_log("握手完成，服务端 tick=" + std::to_string(ui_.tick_rate));
    } else if (message.type == "session.login_result") {
        apply_login_result(data);
    } else if (message.type == "session.error") {
        set_error_text(text(data, "message", "服务端错误"));
    } else if (message.type == "map.snapshot") {
        apply_map_snapshot(data);
    } else if (message.type == "move.path") {
        apply_move_path(data);
    } else if (message.type == "move.update") {
        apply_move_update(data);
    } else if (message.type == "move.snapshot") {
        apply_move_snapshot(data);
    } else if (message.type == "aoi.enter" || message.type == "aoi.leave") {
        apply_aoi(message);
    } else if (message.type == "combat.damage") {
        apply_combat_damage(data);
    } else if (message.type == "entity.snapshot") {
        apply_entity_snapshot(data);
    } else if (message.type == "combat.kill_reward") {
        apply_kill_reward(data);
    } else if (message.type == "player.dead") {
        apply_player_dead(data);
    } else if (message.type == "combat.cast_result") {
        const bool accepted = data.has("accepted") && data.at("accepted").is_bool() &&
                              data.at("accepted").as_bool();
        push_log(std::string("技能释放") + (accepted ? "成功" : "失败") + ": " +
                 text(data, "reason"));
    } else if (message.type == "item.inventory_snapshot") {
        apply_inventory(data);
    } else if (message.type == "item.pickup_result") {
        push_log(data.has("success") && data.at("success").as_bool() ? "拾取成功" : "拾取失败");
    } else if (message.type == "item.upgrade_result") {
        push_log(data.has("upgraded") && data.at("upgraded").as_bool() ? "升星成功" : "升星失败");
    } else if (message.type == "quest.progress") {
        apply_quest_progress(data);
    } else if (message.type == "quest.complete") {
        apply_quest_complete(data);
    } else if (message.type == "chat.broadcast") {
        apply_chat(data);
    } else if (message.type == "war.score_snapshot") {
        apply_war_score(data);
    } else if (message.type == "war.objective_state") {
        apply_war_objective(data);
    } else if (message.type == "war.result") {
        apply_war_result(data);
    }
}

void WorldState::set_move_target(double x, double y) {
    if (local_player_id_ == 0) return;
    EntityState* local = find_entity(local_player_id_);
    if (local == nullptr) return;
    // 同一目标重复点击不产生新的预测，避免 pending 队列膨胀。
    if (!pending_moves_.empty() &&
        std::abs(pending_moves_.back().target_x - x) < kArrivalEpsilon &&
        std::abs(pending_moves_.back().target_y - y) < kArrivalEpsilon) {
        return;
    }
    PendingMove pending;
    pending.target_x = x;
    pending.target_y = y;
    pending_moves_.push_back(pending);
    if (pending_moves_.size() > kDefaultMaxInboxMessages) {
        pending_moves_.erase(pending_moves_.begin());
    }
    local->target_x = x;
    local->target_y = y;
}

void WorldState::note_move_sent(std::uint64_t seq) {
    if (pending_moves_.empty()) return;
    pending_moves_.back().seq = seq;
    pending_moves_.back().issued_tick = ++next_local_tick_;
}

void WorldState::update(std::chrono::steady_clock::time_point now, double dt_seconds) {
    if (dt_seconds <= 0.0) return;
    const double capped_dt = std::min(dt_seconds, kMaxFrameDeltaMs / 1000.0);

    // 本地预测沿权威 waypoint 序列推进：走到一个点再切下一个，
    // 这样即使服务端 8Hz 广播，中间过程也不会直线穿墙。
    if (has_local_player() && path_.entity_id == local_player_id_ &&
        waypoint_cursor_ < path_.waypoints.size()) {
        EntityState* local = find_entity(local_player_id_);
        if (local != nullptr) {
            const auto& point = path_.waypoints[waypoint_cursor_];
            local->target_x = point.first;
            local->target_y = point.second;
            if (distance(local->render_x, local->render_y,
                         point.first, point.second) <= kArrivalEpsilon &&
                waypoint_cursor_ + 1 < path_.waypoints.size()) {
                ++waypoint_cursor_;
            }
        }
    }

    for (EntityState& entity : entities_) {
        const double speed = entity.local ? kDefaultMoveSpeedPerSecond
                                          : kDefaultInterpolationSpeedPerSecond;
        const double remaining = distance(entity.render_x, entity.render_y,
                                          entity.target_x, entity.target_y);
        if (remaining <= kArrivalEpsilon) {
            entity.render_x = entity.target_x;
            entity.render_y = entity.target_y;
            continue;
        }
        const double step = std::min(remaining, speed * capped_dt);
        const double ratio = step / remaining;
        entity.render_x += (entity.target_x - entity.render_x) * ratio;
        entity.render_y += (entity.target_y - entity.render_y) * ratio;
    }

    // 权威怪物/掉落实体：按服务端快照目标平滑插值，避免瞬移。
    for (WorldEntity& entity : world_entities_) {
        const double remaining = distance(entity.render_x, entity.render_y,
                                          entity.target_x, entity.target_y);
        if (remaining <= kArrivalEpsilon) {
            entity.render_x = entity.target_x;
            entity.render_y = entity.target_y;
            continue;
        }
        const double step = std::min(remaining, kDefaultInterpolationSpeedPerSecond * capped_dt);
        const double ratio = step / remaining;
        entity.render_x += (entity.target_x - entity.render_x) * ratio;
        entity.render_y += (entity.target_y - entity.render_y) * ratio;
    }

    if (floating_texts_.empty()) return;
    const auto lifetime = std::chrono::milliseconds(kFloatingTextLifetimeMs);
    floating_texts_.erase(
        std::remove_if(floating_texts_.begin(), floating_texts_.end(),
                       [now, lifetime](const FloatingText& entry) {
                           return now - entry.created_at >= lifetime;
                       }),
        floating_texts_.end());
}

const EntityState* WorldState::find_entity(std::uint64_t id) const {
    const auto it = std::find_if(entities_.begin(), entities_.end(),
                                 [id](const EntityState& entity) { return entity.id == id; });
    return it == entities_.end() ? nullptr : &*it;
}

EntityState* WorldState::find_entity(std::uint64_t id) {
    const auto it = std::find_if(entities_.begin(), entities_.end(),
                                 [id](const EntityState& entity) { return entity.id == id; });
    return it == entities_.end() ? nullptr : &*it;
}

void WorldState::set_connection_text(std::string value) {
    ui_.connection_text = std::move(value);
}

void WorldState::set_error_text(std::string value) {
    ui_.error_text = std::move(value);
    push_log("错误: " + ui_.error_text);
}

void WorldState::toggle_inventory() { ui_.inventory_open = !ui_.inventory_open; }

void WorldState::toggle_quest_tracker() { ui_.quest_tracker_open = !ui_.quest_tracker_open; }

void WorldState::apply_map_snapshot(const fw::Json& data) {
    const auto array = [&data](const char* key) -> const fw::Json::Array* {
        if (!data.has(key) || !data.at(key).is_array()) return nullptr;
        return &data.at(key).as_array();
    };
    const auto* kinds = array("rect_kinds");
    const auto* xs = array("rect_xs");
    const auto* ys = array("rect_ys");
    const auto* ws = array("rect_ws");
    const auto* hs = array("rect_hs");
    if (kinds == nullptr || xs == nullptr || ys == nullptr || ws == nullptr || hs == nullptr) {
        return;
    }
    MapView map;
    map.map_id = uint_number(data, "map_id");
    map.name = text(data, "name");
    map.columns = static_cast<int>(number(data, "columns"));
    map.rows = static_cast<int>(number(data, "rows"));
    map.spawn_x = static_cast<int>(number(data, "spawn_x"));
    map.spawn_y = static_cast<int>(number(data, "spawn_y"));
    if (map.columns <= 0 || map.rows <= 0) return;

    const std::size_t count = std::min({kinds->size(), xs->size(), ys->size(),
                                        ws->size(), hs->size()});
    map.rects.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        MapRect rect;
        rect.kind = static_cast<int>((*kinds)[i].as_double());
        rect.x = static_cast<int>((*xs)[i].as_double());
        rect.y = static_cast<int>((*ys)[i].as_double());
        rect.w = static_cast<int>((*ws)[i].as_double());
        rect.h = static_cast<int>((*hs)[i].as_double());
        map.rects.push_back(rect);
    }
    map.received = true;
    map_ = std::move(map);
    push_log("地图已加载: " + map_.name + " (" + std::to_string(map_.columns) + "x" +
             std::to_string(map_.rows) + ")");
}

void WorldState::apply_move_path(const fw::Json& data) {
    if (!data.has("xs") || !data.at("xs").is_array() ||
        !data.has("ys") || !data.at("ys").is_array()) {
        return;
    }
    PathView path;
    path.entity_id = uint_number(data, "entity_id");
    path.tick = uint_number(data, "tick");
    path.status = text(data, "status");
    path.degraded = data.has("degraded") && data.at("degraded").is_bool() &&
                    data.at("degraded").as_bool();
    const auto& xs = data.at("xs").as_array();
    const auto& ys = data.at("ys").as_array();
    const std::size_t count = std::min(xs.size(), ys.size());
    path.waypoints.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        path.waypoints.emplace_back(xs[i].as_double(), ys[i].as_double());
    }
    const bool relevant = path.entity_id == local_player_id_ || !has_local_player();
    path_ = std::move(path);
    waypoint_cursor_ = 0;
    if (!relevant || path_.waypoints.empty()) return;

    // 本地预测沿服务端同一条路径走，而不是直线切过墙角。
    EntityState* local = find_entity(local_player_id_);
    if (local != nullptr) {
        local->target_x = path_.waypoints.front().first;
        local->target_y = path_.waypoints.front().second;
    }
    push_log(std::string("权威路径 ") + path_.status + "：" +
             std::to_string(path_.waypoints.size()) + " 个路点" +
             (path_.degraded ? "（已降级为直线）" : ""));
}

void WorldState::apply_login_result(const fw::Json& data) {
    local_player_id_ = uint_number(data, "player_id");
    ui_.player_id = local_player_id_;
    ui_.class_id = static_cast<std::uint32_t>(uint_number(data, "class_id"));
    ui_.level = static_cast<std::uint32_t>(uint_number(data, "level", 1));
    ui_.experience = static_cast<std::int64_t>(number(data, "experience"));
    ui_.silver = static_cast<std::int64_t>(number(data, "silver"));

    EntityState& local = ensure_entity(local_player_id_);
    local.local = true;
    local.class_id = ui_.class_id;
    local.authoritative_x = number(data, "x");
    local.authoritative_y = number(data, "y");
    local.render_x = local.authoritative_x;
    local.render_y = local.authoritative_y;
    local.target_x = local.authoritative_x;
    local.target_y = local.authoritative_y;
    visible_ids_.insert(local_player_id_);
    push_log("登录成功，角色ID=" + std::to_string(local_player_id_));
}

void WorldState::apply_move_update(const fw::Json& data) {
    const auto entity_id = uint_number(data, "entity_id");
    const double x = number(data, "x");
    const double y = number(data, "y");
    const std::uint64_t tick = uint_number(data, "tick");
    EntityState& entity = ensure_entity(entity_id);
    entity.authoritative_x = x;
    entity.authoritative_y = y;
    entity.last_tick = tick;
    ui_.last_server_tick = std::max(ui_.last_server_tick, tick);

    if (!entity.local) {
        entity.target_x = x;
        entity.target_y = y;
        return;
    }

    // 和解：服务端逐帧推送的是"当前进度点"，不是本次移动的终点。
    // 因此只把权威坐标用于纠正渲染偏差，绝不覆盖本地预测目标——
    // 否则每收到一帧就把 target 拉回当前位置，角色会看起来原地踏步。
    pending_moves_.erase(
        std::remove_if(pending_moves_.begin(), pending_moves_.end(),
                       [tick](const PendingMove& move) { return move.issued_tick <= tick; }),
        pending_moves_.end());
    const double drift = distance(entity.render_x, entity.render_y, x, y);
    if (drift > kReconcileErrorThreshold) {
        // 偏差过大（预测与权威不一致、被服务端纠正或长时间停顿）：
        // 直接吸附到权威坐标，并放弃在途预测目标。
        entity.render_x = x;
        entity.render_y = y;
        entity.target_x = x;
        entity.target_y = y;
        pending_moves_.clear();
    }
    // 偏差在阈值内：保留 entity.target_*（本地最终目标），继续平滑走过去。
}

void WorldState::apply_move_snapshot(const fw::Json& data) {
    // 批量快照：entity_ids/xs/ys 三个平行数组按索引一一对应。
    // 把每个实体拆成单条 move.update 的等价载荷，复用既有和解逻辑。
    if (!data.has("entity_ids") || !data.at("entity_ids").is_array() ||
        !data.has("xs") || !data.at("xs").is_array() ||
        !data.has("ys") || !data.at("ys").is_array()) {
        return;
    }
    const auto& ids = data.at("entity_ids").as_array();
    const auto& xs = data.at("xs").as_array();
    const auto& ys = data.at("ys").as_array();
    const std::size_t count = std::min({ids.size(), xs.size(), ys.size()});
    const double tick = data.has("tick") && data.at("tick").is_number()
                            ? data.at("tick").as_double()
                            : 0.0;
    for (std::size_t i = 0; i < count; ++i) {
        fw::Json single = fw::Json::Object{};
        single["entity_id"] = fw::Json(ids[i].is_number() ? ids[i].as_double() : 0.0);
        single["x"] = fw::Json(xs[i].is_number() ? xs[i].as_double() : 0.0);
        single["y"] = fw::Json(ys[i].is_number() ? ys[i].as_double() : 0.0);
        single["tick"] = fw::Json(tick);
        apply_move_update(single);
    }
}

void WorldState::apply_aoi(const fw::SessionMessage& message) {
    const fw::Json& data = message.data;
    if (!data.has("entity_ids") || !data.at("entity_ids").is_array()) return;
    if (message.type == "aoi.enter") {
        for (const auto& item : data.at("entity_ids").as_array()) {
            const auto id = item.is_number() ? item.as_uint() : 0;
            if (id == 0 || id == local_player_id_) continue;
            visible_ids_.insert(id);
            if (visible_ids_.size() > kVisibleEntityHardLimit) {
                visible_ids_.erase(visible_ids_.begin());
            }
            ensure_entity(id);
        }
    } else {
        for (const auto& item : data.at("entity_ids").as_array()) {
            const auto id = item.is_number() ? item.as_uint() : 0;
            if (id == 0 || id == local_player_id_) continue;
            visible_ids_.erase(id);
            entities_.erase(std::remove_if(entities_.begin(), entities_.end(),
                                           [id](const EntityState& entity) {
                                               return entity.id == id && !entity.local;
                                           }),
                            entities_.end());
        }
    }
}

void WorldState::apply_combat_damage(const fw::Json& data) {
    const auto target_id = uint_number(data, "target_id");
    const auto source_id = uint_number(data, "source_id");
    const auto damage = static_cast<std::int64_t>(number(data, "damage"));
    const bool critical = data.has("critical") && data.at("critical").as_bool();
    const EntityState* target = find_entity(target_id);
    FloatingText entry;
    entry.text = std::string(critical ? "暴击 " : "-") +
                 (critical ? std::to_string(damage) : std::to_string(damage));
    entry.x = target != nullptr ? target->render_x : 0.0;
    entry.y = target != nullptr ? target->render_y : 0.0;
    entry.created_at = std::chrono::steady_clock::now();
    floating_texts_.push_back(std::move(entry));
    trim_back(&floating_texts_, kDefaultMaxInboxMessages);
    push_log("战斗: " + std::to_string(source_id) + " -> " + std::to_string(target_id) +
             " 伤害=" + std::to_string(damage));
}

void WorldState::apply_entity_snapshot(const fw::Json& data) {
    // 服务端权威实体快照：平行数组按索引对应；本帧快照即全集（未出现的实体被移除）。
    const auto read_array = [&data](const char* key) -> const std::vector<fw::Json>* {
        if (!data.has(key) || !data.at(key).is_array()) return nullptr;
        return &data.at(key).as_array();
    };
    const auto* ids = read_array("entity_ids");
    const auto* kinds = read_array("kinds");
    const auto* templates = read_array("template_ids");
    const auto* xs = read_array("xs");
    const auto* ys = read_array("ys");
    const auto* hps = read_array("hps");
    const auto* max_hps = read_array("max_hps");
    if (ids == nullptr || kinds == nullptr || templates == nullptr ||
        xs == nullptr || ys == nullptr) {
        return;
    }
    const std::size_t count = std::min({ids->size(), kinds->size(), templates->size(),
                                        xs->size(), ys->size()});
    std::vector<WorldEntity> next;
    next.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        WorldEntity entity;
        entity.id = (*ids)[i].is_number() ? (*ids)[i].as_uint() : 0;
        if (entity.id == 0) continue;
        entity.kind = static_cast<std::uint32_t>(
            (*kinds)[i].is_number() ? (*kinds)[i].as_uint() : 0);
        entity.template_id = static_cast<std::uint32_t>(
            (*templates)[i].is_number() ? (*templates)[i].as_uint() : 0);
        entity.target_x = (*xs)[i].is_number() ? (*xs)[i].as_double() : 0.0;
        entity.target_y = (*ys)[i].is_number() ? (*ys)[i].as_double() : 0.0;
        entity.hp = (hps != nullptr && i < hps->size() && (*hps)[i].is_number())
                        ? static_cast<int>((*hps)[i].as_int()) : 0;
        entity.max_hp = (max_hps != nullptr && i < max_hps->size() && (*max_hps)[i].is_number())
                            ? static_cast<int>((*max_hps)[i].as_int()) : 0;
        // 沿用旧坐标作为插值起点，保证移动平滑。
        const auto it = std::find_if(world_entities_.begin(), world_entities_.end(),
                                     [&entity](const WorldEntity& old) {
                                         return old.id == entity.id;
                                     });
        if (it != world_entities_.end()) {
            entity.render_x = it->render_x;
            entity.render_y = it->render_y;
        } else {
            entity.render_x = entity.target_x;
            entity.render_y = entity.target_y;
        }
        next.push_back(std::move(entity));
    }
    world_entities_ = std::move(next);
}

void WorldState::apply_kill_reward(const fw::Json& data) {
    ui_.experience = static_cast<std::int64_t>(number(data, "experience"));
    ui_.silver = static_cast<std::int64_t>(number(data, "silver"));
    const auto level = static_cast<std::uint32_t>(uint_number(data, "level"));
    if (level > 0) ui_.level = level;
    push_log("击杀奖励: 经验 +" + std::to_string(static_cast<std::int64_t>(number(data, "experience"))) +
             " 银两 +" + std::to_string(static_cast<std::int64_t>(number(data, "silver"))));
}

void WorldState::apply_player_dead(const fw::Json& data) {
    if (static_cast<std::uint64_t>(number(data, "player_id")) == local_player_id_) {
        push_log("你已阵亡，等待复活…");
    }
}

void WorldState::apply_inventory(const fw::Json& data) {
    ui_.silver = static_cast<std::int64_t>(number(data, "silver"));
    ui_.inventory_capacity = static_cast<std::uint32_t>(uint_number(data, "capacity"));
    ui_.inventory_items.clear();
    if (data.has("item_ids") && data.at("item_ids").is_array()) {
        for (const auto& item : data.at("item_ids").as_array()) {
            ui_.inventory_items.push_back(item.is_number() ? item.as_uint() : 0);
        }
    }
    ui_.inventory_count = static_cast<std::uint32_t>(ui_.inventory_items.size());
}

void WorldState::apply_quest_progress(const fw::Json& data) {
    QuestTrackerEntry entry;
    entry.quest_id = static_cast<std::uint32_t>(uint_number(data, "quest_id"));
    entry.current = static_cast<std::int64_t>(number(data, "current"));
    entry.required = static_cast<std::int64_t>(number(data, "required"));
    const auto it = std::find_if(ui_.quests.begin(), ui_.quests.end(),
                                 [&entry](const QuestTrackerEntry& existing) {
                                     return existing.quest_id == entry.quest_id;
                                 });
    if (it == ui_.quests.end()) {
        ui_.quests.push_back(entry);
    } else {
        *it = entry;
    }
    trim_back(&ui_.quests, kEventLogLimit);
}

void WorldState::apply_quest_complete(const fw::Json& data) {
    const auto quest_id = static_cast<std::uint32_t>(uint_number(data, "quest_id"));
    ui_.experience = static_cast<std::int64_t>(number(data, "experience"));
    ui_.silver = static_cast<std::int64_t>(number(data, "silver"));
    ui_.level = static_cast<std::uint32_t>(uint_number(data, "level", ui_.level));
    ui_.quests.erase(std::remove_if(ui_.quests.begin(), ui_.quests.end(),
                                    [quest_id](const QuestTrackerEntry& entry) {
                                        return entry.quest_id == quest_id;
                                    }),
                     ui_.quests.end());
    push_log("任务完成: " + std::to_string(quest_id) + "，等级 " +
             std::to_string(ui_.level));
}

void WorldState::apply_chat(const fw::Json& data) {
    push_chat(text(data, "channel", "world"), text(data, "sender_name", "?"),
              text(data, "text"));
}

void WorldState::apply_war_score(const fw::Json& data) {
    push_log("国战: 魏=" + std::to_string(static_cast<std::int64_t>(number(data, "wei_score"))) +
             " 蜀=" + std::to_string(static_cast<std::int64_t>(number(data, "shu_score"))) +
             " 吴=" + std::to_string(static_cast<std::int64_t>(number(data, "wu_score"))) +
             " 阶段=" + text(data, "phase"));
}

void WorldState::apply_war_objective(const fw::Json& data) {
    push_log("目标点 " + std::to_string(uint_number(data, "objective_id")) + " 归属=" +
             text(data, "owner") + " 进度=" + std::to_string(number(data, "progress")));
}

void WorldState::apply_war_result(const fw::Json& data) {
    ui_.war_result.winner = text(data, "winner");
    ui_.war_result.duration_ms = uint_number(data, "duration_ms");
    ui_.war_result.personal_contribution =
        static_cast<std::int64_t>(number(data, "personal_contribution"));
    ui_.war_result.received = true;
    ui_.war_result.received_at = std::chrono::steady_clock::now();
    push_log("国战结算: 胜方=" + ui_.war_result.winner + " 个人贡献=" +
             std::to_string(ui_.war_result.personal_contribution) + " 时长=" +
             std::to_string(ui_.war_result.duration_ms) + "ms");
}

EntityState& WorldState::ensure_entity(std::uint64_t id) {
    auto it = std::find_if(entities_.begin(), entities_.end(),
                           [id](const EntityState& entity) { return entity.id == id; });
    if (it != entities_.end()) return *it;
    EntityState entity;
    entity.id = id;
    entities_.push_back(entity);
    return entities_.back();
}

void WorldState::push_log(std::string value) {
    ui_.event_log.push_back(std::move(value));
    trim_back(&ui_.event_log, kEventLogLimit);
}

void WorldState::push_chat(std::string channel, std::string sender, std::string value) {
    ChatLine line;
    line.channel = std::move(channel);
    line.sender = std::move(sender);
    line.text = std::move(value);
    ui_.chat.push_back(std::move(line));
    trim_back(&ui_.chat, kChatHistoryLimit);
}

} // namespace game::client
