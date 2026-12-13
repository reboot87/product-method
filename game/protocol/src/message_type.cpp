#include "game/protocol/message_type.hpp"

namespace game::protocol {

namespace {

struct MessageDescriptor {
    MessageType type;
    std::string_view name;
    MessageGroup group;
    MessageDirection direction;
};

// 消息描述表：wire name 是协议契约的一部分，改名等同于破坏性变更。
// 表按 MessageType 枚举顺序排列，与 allMessageTypes() 保持一致。
constexpr MessageDescriptor kDescriptors[] = {
    // ---- 会话 ----
    {MessageType::SessionHello, "session.hello", MessageGroup::Session,
     MessageDirection::ClientToServer},
    {MessageType::SessionHelloOk, "session.hello_ok", MessageGroup::Session,
     MessageDirection::ServerToClient},
    {MessageType::SessionError, "session.error", MessageGroup::Session,
     MessageDirection::ServerToClient},
    {MessageType::SessionLogin, "session.login", MessageGroup::Session,
     MessageDirection::ClientToServer},
    {MessageType::SessionLoginResult, "session.login_result", MessageGroup::Session,
     MessageDirection::ServerToClient},
    {MessageType::SessionLogout, "session.logout", MessageGroup::Session,
     MessageDirection::Both},

    // ---- 移动 ----
    {MessageType::MoveRequest, "move.request", MessageGroup::Movement,
     MessageDirection::ClientToServer},
    {MessageType::MoveUpdate, "move.update", MessageGroup::Movement,
     MessageDirection::ServerToClient},
    {MessageType::AoiEnter, "aoi.enter", MessageGroup::Movement,
     MessageDirection::ServerToClient},
    {MessageType::AoiLeave, "aoi.leave", MessageGroup::Movement,
     MessageDirection::ServerToClient},

    // ---- 战斗 ----
    {MessageType::CombatCastRequest, "combat.cast_request", MessageGroup::Combat,
     MessageDirection::ClientToServer},
    {MessageType::CombatCastResult, "combat.cast_result", MessageGroup::Combat,
     MessageDirection::ServerToClient},
    {MessageType::CombatDamage, "combat.damage", MessageGroup::Combat,
     MessageDirection::ServerToClient},

    // ---- 物品 ----
    {MessageType::ItemPickupRequest, "item.pickup_request", MessageGroup::Item,
     MessageDirection::ClientToServer},
    {MessageType::ItemPickupResult, "item.pickup_result", MessageGroup::Item,
     MessageDirection::ServerToClient},
    {MessageType::ItemInventorySnapshot, "item.inventory_snapshot", MessageGroup::Item,
     MessageDirection::ServerToClient},
    {MessageType::ItemEquipRequest, "item.equip_request", MessageGroup::Item,
     MessageDirection::ClientToServer},
    {MessageType::ItemUnequipRequest, "item.unequip_request", MessageGroup::Item,
     MessageDirection::ClientToServer},
    {MessageType::ItemUpgradeRequest, "item.upgrade_request", MessageGroup::Item,
     MessageDirection::ClientToServer},

    // ---- 任务 ----
    {MessageType::QuestAcceptRequest, "quest.accept_request", MessageGroup::Quest,
     MessageDirection::ClientToServer},
    {MessageType::QuestProgress, "quest.progress", MessageGroup::Quest,
     MessageDirection::ServerToClient},
    {MessageType::QuestSubmitRequest, "quest.submit_request", MessageGroup::Quest,
     MessageDirection::ClientToServer},
    {MessageType::QuestComplete, "quest.complete", MessageGroup::Quest,
     MessageDirection::ServerToClient},

    // ---- 聊天社交 ----
    {MessageType::ChatSend, "chat.send", MessageGroup::Social,
     MessageDirection::ClientToServer},
    {MessageType::ChatBroadcast, "chat.broadcast", MessageGroup::Social,
     MessageDirection::ServerToClient},

    // ---- 国战 ----
    {MessageType::WarScoreSnapshot, "war.score_snapshot", MessageGroup::War,
     MessageDirection::ServerToClient},
    {MessageType::WarContribute, "war.contribute", MessageGroup::War,
     MessageDirection::ClientToServer},
    {MessageType::WarObjectiveState, "war.objective_state", MessageGroup::War,
     MessageDirection::ServerToClient},
    {MessageType::WarResult, "war.result", MessageGroup::War,
     MessageDirection::ServerToClient},

    // ---- 批量同步 ----
    {MessageType::MoveSnapshot, "move.snapshot", MessageGroup::Movement,
     MessageDirection::ServerToClient},

    // ---- 怪物与掉落 ----
    {MessageType::EntitySnapshot, "entity.snapshot", MessageGroup::Combat,
     MessageDirection::ServerToClient},
    {MessageType::CombatKillReward, "combat.kill_reward", MessageGroup::Combat,
     MessageDirection::ServerToClient},
    {MessageType::PlayerDead, "player.dead", MessageGroup::Combat,
     MessageDirection::ServerToClient},

    // ---- 完整地图与权威寻路 ----
    {MessageType::MapSnapshot, "map.snapshot", MessageGroup::Movement,
     MessageDirection::ServerToClient},
    {MessageType::MovePath, "move.path", MessageGroup::Movement,
     MessageDirection::ServerToClient},
};

const MessageDescriptor& descriptorOf(MessageType type) {
    const auto index = static_cast<std::size_t>(type);
    return kDescriptors[index];
}

} // namespace

std::string_view messageTypeName(MessageType type) {
    return descriptorOf(type).name;
}

std::optional<MessageType> messageTypeFromName(std::string_view name) {
    for (const auto& descriptor : kDescriptors) {
        if (descriptor.name == name) {
            return descriptor.type;
        }
    }
    return std::nullopt;
}

MessageGroup messageGroupOf(MessageType type) {
    return descriptorOf(type).group;
}

MessageDirection messageDirectionOf(MessageType type) {
    return descriptorOf(type).direction;
}

std::string_view messageGroupName(MessageGroup group) {
    switch (group) {
    case MessageGroup::Session: return "session";
    case MessageGroup::Movement: return "movement";
    case MessageGroup::Combat: return "combat";
    case MessageGroup::Item: return "item";
    case MessageGroup::Quest: return "quest";
    case MessageGroup::Social: return "social";
    case MessageGroup::War: return "war";
    }
    return "unknown";
}

const std::vector<MessageType>& allMessageTypes() {
    static const std::vector<MessageType> types = [] {
        std::vector<MessageType> result;
        result.reserve(sizeof(kDescriptors) / sizeof(kDescriptors[0]));
        for (const auto& descriptor : kDescriptors) {
            result.push_back(descriptor.type);
        }
        return result;
    }();
    return types;
}

} // namespace game::protocol
