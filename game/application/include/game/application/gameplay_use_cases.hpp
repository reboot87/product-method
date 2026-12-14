#pragma once

// 游戏应用用例层。
// 职责：把客户端意图编排为领域规则调用、状态变更、通知消息与持久化标记。
// 约束：不依赖网络、不依赖 SDL、不直接访问 SQLite；仓储通过接口注入，
//       领域数值全部来自配置表，随机源通过 Rng 注入。

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "framework/serial/json.hpp"
#include "game/domain/class_table.hpp"
#include "game/domain/combat.hpp"
#include "game/domain/equipment.hpp"
#include "game/domain/monster.hpp"
#include "game/domain/nation_war.hpp"
#include "game/domain/progression.hpp"
#include "game/domain/quest.hpp"
#include "game/domain/rng.hpp"
#include "game/domain/skill.hpp"
#include "game/domain/world_map.hpp"
#include "game/server/player_repository.hpp"

namespace game::application {

// 用例层需要的配置表视图。由组合根从 GameConfig 装配，应用层不碰文件 IO。
struct GameplayTables {
    const game::domain::ClassTable* classes{nullptr};
    const game::domain::SkillTable* skills{nullptr};
    const game::domain::QuestStateMachine* quests{nullptr};
    const game::domain::ProgressionRules* progression{nullptr};
    const game::domain::CombatRules* combat{nullptr};
    const game::domain::EquipmentRules* equipment{nullptr};
    const std::vector<game::domain::EquipmentTemplate>* equipment_templates{nullptr};
    const std::vector<game::domain::SetDefinition>* sets{nullptr};
    const game::domain::WarRules* war{nullptr};
    const std::vector<game::domain::WarObjective>* war_objectives{nullptr};
    const game::domain::MonsterTable* monsters{nullptr};
    // 地图用于把怪物出生点约束到可通行地形（水域/墙体/密林不刷怪）。
    const game::domain::WorldMap* world_map{nullptr};
    // 玩家与怪物共用同一权威寻路器（同一 NavGrid/缓存），保证「看得见的墙」
    // 对两者是同一堵墙。为空时怪物退化为旧的格点贪心追击。
    const game::domain::Pathfinder* pathfinder{nullptr};
};

// 服务端运行时中的怪物（配置驱动 + 确定性 AI）。
struct MonsterState {
    std::uint64_t id{0};
    game::domain::TemplateId template_id{0};
    int level{1};
    int hp{0};
    int max_hp{0};
    // 怪物使用格子坐标（与领域 AI / AOI 一致），统一为 int32 避免隐式收窄。
    std::int32_t x{0};
    std::int32_t y{0};
    int attack{0};
    int defense{0};
    // AI 运行时（领域状态机直接落在这里）。
    std::int32_t home_x{0};
    std::int32_t home_y{0};
    game::domain::MonsterAiState ai_state{game::domain::MonsterAiState::Idle};
    std::uint64_t target_player{0};
    std::uint64_t attack_ready_tick{0};
    std::int32_t patrol_x{0};
    std::int32_t patrol_y{0};
    // 下次允许重选巡逻点的 tick（与领域 AI 的冷却对齐）。
    std::uint64_t patrol_pick_tick{0};
    // A* 追击的路径记忆：跨 tick 存活，否则每次 AI 推进都重新规划，
    // 绕墙路径无法延续。领域层不持有该状态，由应用层显式传入/回写。
    game::domain::MonsterPathMemory path_memory;
    // 击杀奖励（来自配置）。
    int experience_reward{0};
    int silver_reward{0};
    // 死亡后重生时刻（0 表示不重生）。
    std::uint64_t respawn_tick{0};
};

// 掉落实体：拾取后转成 EquipmentRecord 进入玩家背包。
struct DropState {
    std::uint64_t id{0};
    game::domain::TemplateId template_id{0};
    std::int64_t x{0};
    std::int64_t y{0};
};

// 玩家运行时状态：不落库的短周期数据。
struct PlayerRuntime {
    int mp{0};
    int max_mp{0};
    int hp{0};
    int max_hp{0};
    // 玩家死亡后的复活时刻（tick）；0 表示存活。
    std::uint64_t respawn_tick{0};
    std::unordered_map<game::domain::TemplateId, std::uint64_t> cooldown_until_tick;
    std::uint64_t last_chat_ms{0};
    game::domain::Nation nation{game::domain::Nation::Neutral};
};

// 一条需要下发给客户端的消息。
struct Notification {
    std::string type;
    fw::Json payload;
    std::uint64_t target_player{0};
    bool aoi_broadcast{false};
    // 显式收件人列表：非空时只发给这些玩家（按实体可见范围投递）。
    // 500 人同屏时，怪物攻击伤害若走全体广播，每次攻击都会产生 500 条
    // 消息 + 500 次 JSON 解析，直接把 tick P99 推入 50ms；按可见范围投递
    // 后收件人降到个位数。target_player 语义不变（单点直达）。
    std::vector<std::uint64_t> recipients;
};

// 权威实体快照：只包含【某一只怪物】及其视野内的玩家收件人。
// 按怪物分组投递的意义：500 人同屏时，全体广播一条包含全部怪物的快照会
// 让每个人都收到与自己无关的实体信息，流量与广播耗时随人数线性上升。
// 改为「谁看得见这只怪物，谁才收到这条快照」后，收件人规模由视野半径
// 决定而与总人数无关。
struct EntitySnapshotNotification {
    // 快照 payload：只含该怪物（以及同一可见范围内的掉落）。
    fw::Json payload;
    // 能看见该怪物的玩家。
    std::vector<std::uint64_t> recipients;
};

// 国战结算快照：领域层只算胜方与贡献，奖励发放由组合根落库。
struct WarSettlement {
    game::domain::Nation winner{game::domain::Nation::Neutral};
    std::uint64_t duration_ms{0};
    // 每个参战者的贡献与奖励银两，供服务端逐人落库与推送个人结果。
    struct Reward {
        std::uint64_t player_id{0};
        int contribution{0};
        std::int64_t silver{0};
    };
    std::vector<Reward> rewards;
};

// 用例执行结果。
struct UseCaseOutcome {
    bool ok{false};
    std::string reason;
    bool persist{false};
    std::vector<Notification> notifications;
    // 仅国战贡献在触发结算时填充；组合根据此逐人发奖并广播 war.result。
    std::optional<WarSettlement> settlement;
};

// 全部运行时状态。由 GameServer 持有，用例层只修改它。
struct GameplayState {
    std::unordered_map<std::uint64_t, MonsterState> monsters;
    std::unordered_map<std::uint64_t, DropState> drops;
    std::unordered_map<std::uint64_t, PlayerRuntime> runtimes;
    std::unordered_map<std::uint64_t,
                       std::unordered_map<game::domain::TemplateId, game::domain::QuestProgress>>
        quest_progress;
    game::domain::WarState war;
    // 国战开始时刻与结算快照：结算只做一次，后续贡献直接拒绝。
    std::uint64_t war_started_ms{0};
    std::optional<WarSettlement> settled;
    std::uint64_t next_entity_id{1};
    // 权威实体快照的轮转投递游标：观察者按 ID 排序后分批投递，
    // 保证每个观察者在 kEntityRefreshWindowTicks 内至少收到一次刷新，
    // 同时把单 tick 的出站消息数与总在线人数解耦。
    std::size_t entity_cursor{0};
    // 上一次实体快照投递的 tick，用于按批次间隔节流。
    std::uint64_t last_snapshot_tick{0};
    // 实体集合脏标记：怪物死亡、掉落生成、掉落被拾取都会改变
    // entity.snapshot 的内容集合。这类变化不体现在 AI 的「移动」标志里，
    // 但客户端必须尽快收到新快照——否则死掉的怪会残留在屏幕上最多一个
    // 刷新窗口（2 秒）。
    bool entity_dirty{false};
};

class GameplayUseCases {
public:
    GameplayUseCases(GameplayTables tables, game::domain::Rng& rng);

    // 初始化演示世界：怪物、掉落与国战目标。只在启动时调用一次。
    void seed_world();

    // 逐帧推进全部怪物 AI。返回本帧产生的通知（移动/攻击/死亡/重生）。
    // players 为当前在线玩家的位置/等级快照；由组合根从仓储装配。
    UseCaseOutcome tick_monsters(
        std::uint64_t tick,
        const std::vector<game::domain::PlayerObservation>& players,
        std::uint64_t player_hp_base);

    GameplayState& state() { return state_; }
    const GameplayState& state() const { return state_; }

    // 构造一条发给指定玩家的权威怪物/掉落实体快照（登录/重登恢复用）。
    Notification entity_snapshot_for(std::uint64_t player_id) const {
        return make_entity_snapshot(player_id);
    }

    UseCaseOutcome cast_skill(game::server::PlayerRecord& player,
                              PlayerRuntime& runtime,
                              game::domain::TemplateId skill_id,
                              std::uint64_t target_entity_id,
                              std::uint64_t tick);

    UseCaseOutcome pickup_item(game::server::PlayerRecord& player,
                               std::uint64_t entity_id);

    UseCaseOutcome equip_item(game::server::PlayerRecord& player,
                              std::uint64_t item_id,
                              const std::string& slot_name);

    UseCaseOutcome unequip_item(game::server::PlayerRecord& player,
                                std::uint64_t item_id);

    UseCaseOutcome upgrade_item(game::server::PlayerRecord& player,
                                std::uint64_t item_id,
                                std::uint32_t target_star);

    UseCaseOutcome accept_quest(game::server::PlayerRecord& player,
                                game::domain::TemplateId quest_id);

    UseCaseOutcome submit_quest(game::server::PlayerRecord& player,
                                game::domain::TemplateId quest_id);

    UseCaseOutcome send_chat(const game::server::PlayerRecord& player,
                             const std::string& channel,
                             const std::string& text,
                             std::uint64_t now_ms);

    UseCaseOutcome war_contribute(game::server::PlayerRecord& player,
                                  PlayerRuntime& runtime,
                                  std::uint64_t target_id,
                                  const std::string& action,
                                  std::uint64_t now_ms = 0);

private:
    struct CombatantBundle {
        game::domain::Combatant combatant;
        bool valid{false};
    };

    static UseCaseOutcome fail(std::string reason);
    CombatantBundle build_combatant(const game::server::PlayerRecord& player) const;
    const game::domain::EquipmentTemplate* find_equipment_template(
        game::domain::TemplateId template_id) const;
    const game::domain::MonsterTemplate* find_monster_template(
        game::domain::MonsterId id) const;
    // 怪物实体快照：客户端据此绘制权威怪物/掉落实体。
    Notification make_entity_snapshot(std::uint64_t player_id) const;
    Notification make_notification(std::string type, fw::Json payload) const;
    Notification make_inventory_snapshot(const game::server::PlayerRecord& player,
                                         std::uint64_t target_player) const;
    Notification make_quest_progress(const game::server::PlayerRecord& player,
                                     game::domain::TemplateId quest_id,
                                     std::uint64_t target_player) const;
    std::vector<Notification> make_war_notifications(std::uint64_t target_player) const;
    // 满足结算条件时原子结算一次；返回空表示尚未满足或已结算过。
    std::optional<WarSettlement> settle_war_if_ready(std::uint64_t now_ms);
    void advance_kill_quests(game::server::PlayerRecord& player,
                             game::domain::TemplateId monster_template,
                             std::uint64_t target_player,
                             std::vector<Notification>* out);

    GameplayTables tables_;
    game::domain::Rng& rng_;
    GameplayState state_;
};

} // namespace game::application
