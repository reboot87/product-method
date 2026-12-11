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
#include "game/domain/nation_war.hpp"
#include "game/domain/progression.hpp"
#include "game/domain/quest.hpp"
#include "game/domain/rng.hpp"
#include "game/domain/skill.hpp"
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
};

// 服务端运行时中的怪物（用于打通战斗与任务闭环的最小实体）。
struct MonsterState {
    std::uint64_t id{0};
    game::domain::TemplateId template_id{0};
    int level{1};
    int hp{0};
    int max_hp{0};
    std::int64_t x{0};
    std::int64_t y{0};
    int attack{0};
    int defense{0};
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
};

class GameplayUseCases {
public:
    GameplayUseCases(GameplayTables tables, game::domain::Rng& rng);

    // 初始化演示世界：怪物、掉落与国战目标。只在启动时调用一次。
    void seed_world();

    GameplayState& state() { return state_; }
    const GameplayState& state() const { return state_; }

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
