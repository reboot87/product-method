#pragma once

// 客户端场景状态：服务端快照 + 本地预测 + 渲染插值。
//
// 该层不依赖 SDL、不依赖网络、不依赖 game/domain：
//   * 输入是 fw::SessionMessage 中已解析好的服务端推送；
//   * 输出是渲染器与 UI 可消费的只读视图。
// 因此移动预测、AOI 增量、UI 数据聚合都能用确定性单测覆盖。

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "framework/net/session.hpp"

namespace game::client {

struct EntityState {
    std::uint64_t id{0};
    double render_x{0.0};
    double render_y{0.0};
    double authoritative_x{0.0};
    double authoritative_y{0.0};
    double target_x{0.0};
    double target_y{0.0};
    std::uint32_t class_id{0};
    std::uint64_t last_tick{0};
    bool local{false};
};

struct PendingMove {
    std::uint64_t seq{0};
    std::uint64_t issued_tick{0};
    double target_x{0.0};
    double target_y{0.0};
};

// 权威世界实体：由服务端 entity.snapshot 驱动，与装饰实体严格区分。
// kind: 1=怪物（显示血条），2=掉落物（显示拾取光效）。
struct WorldEntity {
    std::uint64_t id{0};
    std::uint32_t kind{0};
    std::uint32_t template_id{0};
    double render_x{0.0};
    double render_y{0.0};
    double target_x{0.0};
    double target_y{0.0};
    int hp{0};
    int max_hp{0};
};

// 客户端地形视图：由服务端 map.snapshot 的矩形表重建，数值与领域 TerrainKind 对齐。
// 客户端不依赖 game/domain：这里只是协议数值的本地镜像。
struct MapRect {
    int kind{0};
    int x{0};
    int y{0};
    int w{0};
    int h{0};
};

struct MapView {
    std::uint64_t map_id{0};
    std::string name;
    int columns{0};
    int rows{0};
    int spawn_x{0};
    int spawn_y{0};
    std::vector<MapRect> rects;
    bool received{false};
    // 查询瓦片地形；未加载地图时返回 -1。
    int terrain_at(int x, int y) const;
    bool is_blocked(int x, int y) const;
};

// 服务端权威寻路结果：客户端据此绘制规划路线并沿同一串 waypoint 预测。
struct PathView {
    std::uint64_t entity_id{0};
    std::uint64_t tick{0};
    std::vector<std::pair<double, double>> waypoints;
    std::string status;
    bool degraded{false};
};

struct FloatingText {
    std::string text;
    double x{0.0};
    double y{0.0};
    std::chrono::steady_clock::time_point created_at{};
};

struct QuestTrackerEntry {
    std::uint32_t quest_id{0};
    std::int64_t current{0};
    std::int64_t required{0};
};

struct ChatLine {
    std::string channel;
    std::string sender;
    std::string text;
};

// 国战结算面板数据：由服务端 war.result 驱动，不本地推算。
struct WarResultState {
    std::string winner;
    std::uint64_t duration_ms{0};
    std::int64_t personal_contribution{0};
    bool received{false};
    // 收到 war.result 的时刻，渲染器据此驱动「弹出→停留→淡出」动画。
    std::chrono::steady_clock::time_point received_at{};
};

struct UiState {
    std::uint64_t player_id{0};
    std::uint32_t class_id{0};
    std::uint32_t level{1};
    std::int64_t experience{0};
    std::int64_t silver{0};
    std::uint32_t inventory_capacity{0};
    std::uint32_t inventory_count{0};
    std::uint64_t tick_rate{0};
    std::uint64_t last_server_tick{0};
    std::string connection_text;
    std::string error_text;
    std::vector<std::uint64_t> inventory_items;
    std::vector<QuestTrackerEntry> quests;
    std::vector<ChatLine> chat;
    WarResultState war_result;
    std::vector<std::string> event_log;
    bool inventory_open{false};
    bool quest_tracker_open{true};
};

class WorldState {
public:
    WorldState();

    // 服务端消息入口：由渲染帧调用，不在网络线程里执行。
    void apply_message(const fw::SessionMessage& message);

    // 客户端意图：只设置预测目标，真正坐标仍由服务端权威确认。
    void set_move_target(double x, double y);
    void note_move_sent(std::uint64_t seq);

    // dt <= 0 时不推进；超大 dt 被裁剪，避免卡顿后瞬移。
    void update(std::chrono::steady_clock::time_point now, double dt_seconds);

    const EntityState* find_entity(std::uint64_t id) const;
    EntityState* find_entity(std::uint64_t id);
    const std::vector<EntityState>& entities() const { return entities_; }
    const std::vector<WorldEntity>& world_entities() const { return world_entities_; }
    const std::set<std::uint64_t>& visible_ids() const { return visible_ids_; }
    const std::vector<FloatingText>& floating_texts() const { return floating_texts_; }
    const std::vector<PendingMove>& pending_moves() const { return pending_moves_; }
    const UiState& ui() const { return ui_; }
    UiState& ui() { return ui_; }
    const MapView& map() const { return map_; }
    bool has_map() const noexcept { return map_.received; }
    const PathView& path() const { return path_; }
    std::uint64_t local_player_id() const { return local_player_id_; }
    bool has_local_player() const { return local_player_id_ != 0; }

    void set_connection_text(std::string text);
    void set_error_text(std::string text);
    void toggle_inventory();
    void toggle_quest_tracker();

private:
    void apply_login_result(const fw::Json& data);
    void apply_map_snapshot(const fw::Json& data);
    void apply_move_path(const fw::Json& data);
    void apply_move_update(const fw::Json& data);
    void apply_move_snapshot(const fw::Json& data);
    void apply_aoi(const fw::SessionMessage& message);
    void apply_combat_damage(const fw::Json& data);
    void apply_entity_snapshot(const fw::Json& data);
    void apply_kill_reward(const fw::Json& data);
    void apply_player_dead(const fw::Json& data);
    void apply_inventory(const fw::Json& data);
    void apply_quest_progress(const fw::Json& data);
    void apply_quest_complete(const fw::Json& data);
    void apply_chat(const fw::Json& data);
    void apply_war_score(const fw::Json& data);
    void apply_war_objective(const fw::Json& data);
    void apply_war_result(const fw::Json& data);
    void push_log(std::string text);
    void push_chat(std::string channel, std::string sender, std::string text);
    EntityState& ensure_entity(std::uint64_t id);

    std::uint64_t local_player_id_{0};
    std::uint64_t next_local_tick_{0};
    std::uint64_t next_move_seq_{0};
    std::vector<EntityState> entities_;
    std::vector<WorldEntity> world_entities_;
    std::set<std::uint64_t> visible_ids_;
    std::vector<PendingMove> pending_moves_;
    std::vector<FloatingText> floating_texts_;
    MapView map_;
    PathView path_;
    std::size_t waypoint_cursor_{0};
    UiState ui_;
};

} // namespace game::client
