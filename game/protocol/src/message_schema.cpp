#include "game/protocol/message_schema.hpp"

#include <algorithm>
#include <string>

#include "game/protocol/constants.hpp"
#include "game/protocol/protocol_version.hpp"

namespace game::protocol {

namespace {

// ---- 枚举白名单 ----
// 枚举用字符串传输，便于排障与向前兼容；服务端解析后仍需映射为领域枚举。
constexpr std::string_view kSlotNames[] = {
    "weapon", "helmet", "armor", "necklace", "ring1",
    "ring2", "shoes", "bracers", "belt", "mount",
};

constexpr std::string_view kChatChannels[] = {
    "world", "current", "party", "guild", "nation", "private",
};

constexpr std::string_view kWarPhases[] = {
    "idle", "signup", "battle", "settled",
};

constexpr std::string_view kWarActions[] = {
    "attack", "capture", "assist",
};

constexpr std::string_view kWarOwners[] = {
    "neutral", "wei", "shu", "wu",
};

constexpr std::string_view kWarWinners[] = {
    "wei", "shu", "wu", "draw",
};

// ---- 字段构造辅助 ----
FieldSpec makeField(std::string_view name, FieldType type, bool required) {
    FieldSpec spec;
    spec.name = name;
    spec.type = type;
    spec.required = required;
    return spec;
}

FieldSpec makeNumber(std::string_view name, FieldType type, bool required,
                     std::int64_t min_value, std::int64_t max_value) {
    FieldSpec spec = makeField(name, type, required);
    spec.min_value = min_value;
    spec.max_value = max_value;
    return spec;
}

FieldSpec makeString(std::string_view name, bool required, std::size_t max_length) {
    FieldSpec spec = makeField(name, FieldType::String, required);
    spec.max_length = max_length;
    return spec;
}

FieldSpec makeEnum(std::string_view name, bool required,
                   std::vector<std::string_view> allowed) {
    FieldSpec spec = makeField(name, FieldType::Enum, required);
    spec.allowed = std::move(allowed);
    return spec;
}

FieldSpec makeEntityArray(std::string_view name, bool required) {
    FieldSpec spec = makeField(name, FieldType::Uint64Array, required);
    spec.min_value = kMinEntityId;
    spec.max_value = kMaxEntityId;
    spec.max_count = kMaxArrayCount;
    return spec;
}

FieldSpec makeInt64Array(std::string_view name, bool required,
                         std::int64_t min_value, std::int64_t max_value,
                         std::size_t max_count = kMaxArrayCount) {
    FieldSpec spec = makeField(name, FieldType::Int64Array, required);
    spec.min_value = min_value;
    spec.max_value = max_value;
    spec.max_count = max_count;
    return spec;
}

// ---- 消息 schema 定义 ----
MessageSchema makeSessionHello() {
    MessageSchema schema;
    schema.type = MessageType::SessionHello;
    schema.name = "session.hello";
    schema.group = MessageGroup::Session;
    schema.direction = MessageDirection::ClientToServer;
    schema.fields = {
        makeNumber("version_major", FieldType::Uint32, true, 0, kMaxUint32Value),
        makeNumber("version_minor", FieldType::Uint32, true, 0, kMaxUint32Value),
        makeString("client_build", false, kMaxBuildLength),
    };
    return schema;
}

MessageSchema makeSessionHelloOk() {
    MessageSchema schema;
    schema.type = MessageType::SessionHelloOk;
    schema.name = "session.hello_ok";
    schema.group = MessageGroup::Session;
    schema.direction = MessageDirection::ServerToClient;
    schema.fields = {
        makeNumber("version_major", FieldType::Uint32, true, 0, kMaxUint32Value),
        makeNumber("version_minor", FieldType::Uint32, true, 0, kMaxUint32Value),
        makeNumber("tick_rate", FieldType::Uint32, true, kMinTickRate, kMaxTickRate),
    };
    return schema;
}

MessageSchema makeSessionError() {
    MessageSchema schema;
    schema.type = MessageType::SessionError;
    schema.name = "session.error";
    schema.group = MessageGroup::Session;
    schema.direction = MessageDirection::ServerToClient;
    schema.fields = {
        makeNumber("code", FieldType::Uint32, true, 0, kMaxUint32Value),
        makeString("message", true, kMaxReasonLength),
    };
    return schema;
}

MessageSchema makeSessionLogin() {
    MessageSchema schema;
    schema.type = MessageType::SessionLogin;
    schema.name = "session.login";
    schema.group = MessageGroup::Session;
    schema.direction = MessageDirection::ClientToServer;
    schema.fields = {
        makeString("account", true, kMaxAccountLength),
        makeString("token", true, kMaxTokenLength),
    };
    return schema;
}

MessageSchema makeSessionLoginResult() {
    MessageSchema schema;
    schema.type = MessageType::SessionLoginResult;
    schema.name = "session.login_result";
    schema.group = MessageGroup::Session;
    schema.direction = MessageDirection::ServerToClient;
    schema.fields = {
        makeNumber("player_id", FieldType::Uint64, true, 0, kMaxEntityId),
        makeString("account", true, kMaxAccountLength),
        makeNumber("class_id", FieldType::Uint32, true, 0, kMaxTemplateId),
        makeNumber("level", FieldType::Uint32, true, kMinLevelValue, kMaxLevelValue),
        makeNumber("experience", FieldType::Int64, true, kMinAmountValue, kMaxAmountValue),
        makeNumber("silver", FieldType::Int64, true, kMinAmountValue, kMaxAmountValue),
        makeNumber("x", FieldType::Int64, true, kMinWorldCoordinate, kMaxWorldCoordinate),
        makeNumber("y", FieldType::Int64, true, kMinWorldCoordinate, kMaxWorldCoordinate),
        makeEntityArray("active_quest_ids", true),
    };
    return schema;
}

MessageSchema makeSessionLogout() {
    MessageSchema schema;
    schema.type = MessageType::SessionLogout;
    schema.name = "session.logout";
    schema.group = MessageGroup::Session;
    schema.direction = MessageDirection::Both;
    schema.fields = {
        makeString("reason", false, kMaxReasonLength),
    };
    return schema;
}

MessageSchema makeMoveRequest() {
    MessageSchema schema;
    schema.type = MessageType::MoveRequest;
    schema.name = "move.request";
    schema.group = MessageGroup::Movement;
    schema.direction = MessageDirection::ClientToServer;
    schema.fields = {
        makeNumber("target_x", FieldType::Int64, true, kMinWorldCoordinate, kMaxWorldCoordinate),
        makeNumber("target_y", FieldType::Int64, true, kMinWorldCoordinate, kMaxWorldCoordinate),
    };
    return schema;
}

MessageSchema makeMoveUpdate() {
    MessageSchema schema;
    schema.type = MessageType::MoveUpdate;
    schema.name = "move.update";
    schema.group = MessageGroup::Movement;
    schema.direction = MessageDirection::ServerToClient;
    schema.fields = {
        makeNumber("entity_id", FieldType::Uint64, true, kMinEntityId, kMaxEntityId),
        makeNumber("x", FieldType::Int64, true, kMinWorldCoordinate, kMaxWorldCoordinate),
        makeNumber("y", FieldType::Int64, true, kMinWorldCoordinate, kMaxWorldCoordinate),
        makeNumber("tick", FieldType::Uint64, true, 0, kMaxTick),
    };
    return schema;
}

MessageSchema makeAoiEnter() {
    MessageSchema schema;
    schema.type = MessageType::AoiEnter;
    schema.name = "aoi.enter";
    schema.group = MessageGroup::Movement;
    schema.direction = MessageDirection::ServerToClient;
    schema.fields = {
        makeEntityArray("entity_ids", true),
    };
    return schema;
}

MessageSchema makeAoiLeave() {
    MessageSchema schema;
    schema.type = MessageType::AoiLeave;
    schema.name = "aoi.leave";
    schema.group = MessageGroup::Movement;
    schema.direction = MessageDirection::ServerToClient;
    schema.fields = {
        makeEntityArray("entity_ids", true),
    };
    return schema;
}

MessageSchema makeCombatCastRequest() {
    MessageSchema schema;
    schema.type = MessageType::CombatCastRequest;
    schema.name = "combat.cast_request";
    schema.group = MessageGroup::Combat;
    schema.direction = MessageDirection::ClientToServer;
    schema.fields = {
        makeNumber("skill_id", FieldType::Uint32, true, 0, kMaxTemplateId),
        makeNumber("target_entity_id", FieldType::Uint64, true, kMinEntityId, kMaxEntityId),
    };
    return schema;
}

MessageSchema makeCombatCastResult() {
    MessageSchema schema;
    schema.type = MessageType::CombatCastResult;
    schema.name = "combat.cast_result";
    schema.group = MessageGroup::Combat;
    schema.direction = MessageDirection::ServerToClient;
    schema.fields = {
        makeNumber("skill_id", FieldType::Uint32, true, 0, kMaxTemplateId),
        makeField("accepted", FieldType::Bool, true),
        makeString("reason", false, kMaxReasonLength),
    };
    return schema;
}

MessageSchema makeCombatDamage() {
    MessageSchema schema;
    schema.type = MessageType::CombatDamage;
    schema.name = "combat.damage";
    schema.group = MessageGroup::Combat;
    schema.direction = MessageDirection::ServerToClient;
    schema.fields = {
        makeNumber("source_id", FieldType::Uint64, true, kMinEntityId, kMaxEntityId),
        makeNumber("target_id", FieldType::Uint64, true, kMinEntityId, kMaxEntityId),
        makeNumber("damage", FieldType::Int64, true, kMinDamageValue, kMaxDamageValue),
        makeField("critical", FieldType::Bool, true),
    };
    return schema;
}

MessageSchema makeItemPickupRequest() {
    MessageSchema schema;
    schema.type = MessageType::ItemPickupRequest;
    schema.name = "item.pickup_request";
    schema.group = MessageGroup::Item;
    schema.direction = MessageDirection::ClientToServer;
    schema.fields = {
        makeNumber("entity_id", FieldType::Uint64, true, kMinEntityId, kMaxEntityId),
    };
    return schema;
}

MessageSchema makeItemPickupResult() {
    MessageSchema schema;
    schema.type = MessageType::ItemPickupResult;
    schema.name = "item.pickup_result";
    schema.group = MessageGroup::Item;
    schema.direction = MessageDirection::ServerToClient;
    schema.fields = {
        makeNumber("entity_id", FieldType::Uint64, true, kMinEntityId, kMaxEntityId),
        makeField("success", FieldType::Bool, true),
    };
    return schema;
}

MessageSchema makeItemInventorySnapshot() {
    MessageSchema schema;
    schema.type = MessageType::ItemInventorySnapshot;
    schema.name = "item.inventory_snapshot";
    schema.group = MessageGroup::Item;
    schema.direction = MessageDirection::ServerToClient;
    schema.fields = {
        makeEntityArray("item_ids", true),
        makeNumber("silver", FieldType::Int64, true, kMinAmountValue, kMaxAmountValue),
        makeNumber("capacity", FieldType::Uint32, true, kMinInventoryCapacity,
                   kMaxInventoryCapacity),
    };
    return schema;
}

MessageSchema makeItemEquipRequest() {
    MessageSchema schema;
    schema.type = MessageType::ItemEquipRequest;
    schema.name = "item.equip_request";
    schema.group = MessageGroup::Item;
    schema.direction = MessageDirection::ClientToServer;
    schema.fields = {
        makeNumber("item_id", FieldType::Uint64, true, kMinEntityId, kMaxEntityId),
        makeEnum("slot", true,
                 std::vector<std::string_view>(std::begin(kSlotNames), std::end(kSlotNames))),
    };
    return schema;
}

MessageSchema makeItemUnequipRequest() {
    MessageSchema schema;
    schema.type = MessageType::ItemUnequipRequest;
    schema.name = "item.unequip_request";
    schema.group = MessageGroup::Item;
    schema.direction = MessageDirection::ClientToServer;
    schema.fields = {
        makeNumber("item_id", FieldType::Uint64, true, kMinEntityId, kMaxEntityId),
    };
    return schema;
}

MessageSchema makeItemUpgradeRequest() {
    MessageSchema schema;
    schema.type = MessageType::ItemUpgradeRequest;
    schema.name = "item.upgrade_request";
    schema.group = MessageGroup::Item;
    schema.direction = MessageDirection::ClientToServer;
    schema.fields = {
        makeNumber("item_id", FieldType::Uint64, true, kMinEntityId, kMaxEntityId),
        makeNumber("target_star", FieldType::Uint32, true, kMinStarValue, kMaxStarValue),
    };
    return schema;
}

MessageSchema makeQuestAcceptRequest() {
    MessageSchema schema;
    schema.type = MessageType::QuestAcceptRequest;
    schema.name = "quest.accept_request";
    schema.group = MessageGroup::Quest;
    schema.direction = MessageDirection::ClientToServer;
    schema.fields = {
        makeNumber("quest_id", FieldType::Uint32, true, 0, kMaxTemplateId),
    };
    return schema;
}

MessageSchema makeQuestProgress() {
    MessageSchema schema;
    schema.type = MessageType::QuestProgress;
    schema.name = "quest.progress";
    schema.group = MessageGroup::Quest;
    schema.direction = MessageDirection::ServerToClient;
    schema.fields = {
        makeNumber("quest_id", FieldType::Uint32, true, 0, kMaxTemplateId),
        makeNumber("objective_index", FieldType::Uint32, true, 0, kMaxUint32Value),
        makeNumber("current", FieldType::Int64, true, kMinQuantityValue, kMaxQuantityValue),
        makeNumber("required", FieldType::Int64, true, kMinQuantityValue, kMaxQuantityValue),
    };
    return schema;
}

MessageSchema makeQuestSubmitRequest() {
    MessageSchema schema;
    schema.type = MessageType::QuestSubmitRequest;
    schema.name = "quest.submit_request";
    schema.group = MessageGroup::Quest;
    schema.direction = MessageDirection::ClientToServer;
    schema.fields = {
        makeNumber("quest_id", FieldType::Uint32, true, 0, kMaxTemplateId),
    };
    return schema;
}

MessageSchema makeQuestComplete() {
    MessageSchema schema;
    schema.type = MessageType::QuestComplete;
    schema.name = "quest.complete";
    schema.group = MessageGroup::Quest;
    schema.direction = MessageDirection::ServerToClient;
    schema.fields = {
        makeNumber("quest_id", FieldType::Uint32, true, 0, kMaxTemplateId),
        makeNumber("experience", FieldType::Int64, true, kMinAmountValue, kMaxAmountValue),
        makeNumber("silver", FieldType::Int64, true, kMinAmountValue, kMaxAmountValue),
        makeNumber("level", FieldType::Uint32, true, kMinLevelValue, kMaxLevelValue),
    };
    return schema;
}

MessageSchema makeChatSend() {
    MessageSchema schema;
    schema.type = MessageType::ChatSend;
    schema.name = "chat.send";
    schema.group = MessageGroup::Social;
    schema.direction = MessageDirection::ClientToServer;
    schema.fields = {
        makeEnum("channel", true,
                 std::vector<std::string_view>(std::begin(kChatChannels),
                                              std::end(kChatChannels))),
        makeString("text", true, kMaxChatTextLength),
    };
    return schema;
}

MessageSchema makeChatBroadcast() {
    MessageSchema schema;
    schema.type = MessageType::ChatBroadcast;
    schema.name = "chat.broadcast";
    schema.group = MessageGroup::Social;
    schema.direction = MessageDirection::ServerToClient;
    schema.fields = {
        makeEnum("channel", true,
                 std::vector<std::string_view>(std::begin(kChatChannels),
                                              std::end(kChatChannels))),
        makeString("sender_name", true, kMaxPlayerNameLength),
        makeString("text", true, kMaxChatTextLength),
    };
    return schema;
}

MessageSchema makeWarScoreSnapshot() {
    MessageSchema schema;
    schema.type = MessageType::WarScoreSnapshot;
    schema.name = "war.score_snapshot";
    schema.group = MessageGroup::War;
    schema.direction = MessageDirection::ServerToClient;
    schema.fields = {
        makeNumber("wei_score", FieldType::Int64, true, kMinAmountValue, kMaxAmountValue),
        makeNumber("shu_score", FieldType::Int64, true, kMinAmountValue, kMaxAmountValue),
        makeNumber("wu_score", FieldType::Int64, true, kMinAmountValue, kMaxAmountValue),
        makeEnum("phase", true,
                 std::vector<std::string_view>(std::begin(kWarPhases),
                                              std::end(kWarPhases))),
        makeNumber("tick", FieldType::Uint64, true, 0, kMaxTick),
    };
    return schema;
}

MessageSchema makeWarContribute() {
    MessageSchema schema;
    schema.type = MessageType::WarContribute;
    schema.name = "war.contribute";
    schema.group = MessageGroup::War;
    schema.direction = MessageDirection::ClientToServer;
    schema.fields = {
        makeNumber("target_id", FieldType::Uint64, true, kMinEntityId, kMaxEntityId),
        makeEnum("action", true,
                 std::vector<std::string_view>(std::begin(kWarActions),
                                              std::end(kWarActions))),
    };
    return schema;
}

MessageSchema makeWarObjectiveState() {
    MessageSchema schema;
    schema.type = MessageType::WarObjectiveState;
    schema.name = "war.objective_state";
    schema.group = MessageGroup::War;
    schema.direction = MessageDirection::ServerToClient;
    schema.fields = {
        makeNumber("objective_id", FieldType::Uint32, true, 0, kMaxTemplateId),
        makeEnum("owner", true,
                 std::vector<std::string_view>(std::begin(kWarOwners), std::end(kWarOwners))),
        makeNumber("progress", FieldType::Int64, true, kMinQuantityValue, kMaxQuantityValue),
    };
    return schema;
}

// 批量位置快照：把同一 tick 内所有可见实体的位置打包成一条消息，
// 解决 500 人同屏时「每个实体单独广播」造成的 O(n²) 消息风暴（方案 6.2 消息合并）。
// 用三个平行数组而非对象数组：现有 FieldType 已支持 uint64[]/int64[]，
// 无需扩展类型系统；客户端按索引一一对应组装。
MessageSchema makeMoveSnapshot() {
    MessageSchema schema;
    schema.type = MessageType::MoveSnapshot;
    schema.name = "move.snapshot";
    schema.group = MessageGroup::Movement;
    schema.direction = MessageDirection::ServerToClient;
    schema.fields = {
        makeNumber("tick", FieldType::Uint64, true, 0, kMaxTick),
        makeEntityArray("entity_ids", true),
        makeInt64Array("xs", true, kMinWorldCoordinate, kMaxWorldCoordinate),
        makeInt64Array("ys", true, kMinWorldCoordinate, kMaxWorldCoordinate),
    };
    return schema;
}

MessageSchema makeWarResult() {
    MessageSchema schema;
    schema.type = MessageType::WarResult;
    schema.name = "war.result";
    schema.group = MessageGroup::War;
    schema.direction = MessageDirection::ServerToClient;
    schema.fields = {
        makeEnum("winner", true,
                 std::vector<std::string_view>(std::begin(kWarWinners), std::end(kWarWinners))),
        makeNumber("duration_ms", FieldType::Uint64, true, 0, kMaxTimestampMs),
        makeNumber("personal_contribution", FieldType::Int64, true, kMinAmountValue,
                   kMaxAmountValue),
    };
    return schema;
}

MessageSchema makeEntitySnapshot() {
    MessageSchema schema;
    schema.type = MessageType::EntitySnapshot;
    schema.name = "entity.snapshot";
    schema.group = MessageGroup::Combat;
    schema.direction = MessageDirection::ServerToClient;
    schema.fields = {
        makeEntityArray("entity_ids", true),
        makeEntityArray("kinds", true),
        makeEntityArray("template_ids", true),
        makeInt64Array("xs", true, kMinWorldCoordinate, kMaxWorldCoordinate),
        makeInt64Array("ys", true, kMinWorldCoordinate, kMaxWorldCoordinate),
        makeInt64Array("hps", true, 0, kMaxDamageValue),
        makeInt64Array("max_hps", true, 0, kMaxDamageValue),
    };
    return schema;
}

MessageSchema makeCombatKillReward() {
    MessageSchema schema;
    schema.type = MessageType::CombatKillReward;
    schema.name = "combat.kill_reward";
    schema.group = MessageGroup::Combat;
    schema.direction = MessageDirection::ServerToClient;
    schema.fields = {
        makeNumber("experience", FieldType::Int64, true, 0, kMaxAmountValue),
        makeNumber("silver", FieldType::Int64, true, 0, kMaxAmountValue),
        makeNumber("level", FieldType::Uint32, true, 0, kMaxUint32Value),
    };
    return schema;
}

MessageSchema makePlayerDead() {
    MessageSchema schema;
    schema.type = MessageType::PlayerDead;
    schema.name = "player.dead";
    schema.group = MessageGroup::Combat;
    schema.direction = MessageDirection::ServerToClient;
    schema.fields = {
        makeNumber("player_id", FieldType::Uint64, true, kMinEntityId, kMaxEntityId),
        makeNumber("respawn_tick", FieldType::Uint64, true, 0, kMaxTick),
    };
    return schema;
}

MessageSchema makeMapSnapshot() {
    MessageSchema schema;
    schema.type = MessageType::MapSnapshot;
    schema.name = "map.snapshot";
    schema.group = MessageGroup::Movement;
    schema.direction = MessageDirection::ServerToClient;
    schema.fields = {
        makeNumber("map_id", FieldType::Uint64, true, 0, kMaxEntityId),
        makeString("name", true, kMaxPlayerNameLength),
        makeNumber("columns", FieldType::Int64, true, 1, kMaxMapDimension),
        makeNumber("rows", FieldType::Int64, true, 1, kMaxMapDimension),
        makeNumber("spawn_x", FieldType::Int64, true, kMinWorldCoordinate, kMaxWorldCoordinate),
        makeNumber("spawn_y", FieldType::Int64, true, kMinWorldCoordinate, kMaxWorldCoordinate),
        makeInt64Array("rect_kinds", true, 0, kMaxTerrainKindValue, kMaxArrayCount),
        makeInt64Array("rect_xs", true, 0, kMaxMapDimension, kMaxArrayCount),
        makeInt64Array("rect_ys", true, 0, kMaxMapDimension, kMaxArrayCount),
        makeInt64Array("rect_ws", true, 1, kMaxMapDimension, kMaxArrayCount),
        makeInt64Array("rect_hs", true, 1, kMaxMapDimension, kMaxArrayCount),
    };
    return schema;
}

MessageSchema makeMovePath() {
    MessageSchema schema;
    schema.type = MessageType::MovePath;
    schema.name = "move.path";
    schema.group = MessageGroup::Movement;
    schema.direction = MessageDirection::ServerToClient;
    schema.fields = {
        makeNumber("entity_id", FieldType::Uint64, true, kMinEntityId, kMaxEntityId),
        makeNumber("tick", FieldType::Uint64, true, 0, kMaxTick),
        makeInt64Array("xs", true, kMinWorldCoordinate, kMaxWorldCoordinate, kMaxArrayCount),
        makeInt64Array("ys", true, kMinWorldCoordinate, kMaxWorldCoordinate, kMaxArrayCount),
        makeField("degraded", FieldType::Bool, true),
        makeEnum("status", true, {"found", "degraded", "unreachable", "invalid_target"}),
    };
    return schema;
}

const std::vector<MessageSchema>& buildSchemas() {
    static const std::vector<MessageSchema> schemas = {
        makeSessionHello(),       makeSessionHelloOk(),    makeSessionError(),
        makeSessionLogin(),       makeSessionLoginResult(), makeSessionLogout(),
        makeMoveRequest(),        makeMoveUpdate(),        makeAoiEnter(),
        makeAoiLeave(),           makeCombatCastRequest(), makeCombatCastResult(),
        makeCombatDamage(),       makeItemPickupRequest(), makeItemPickupResult(),
        makeItemInventorySnapshot(), makeItemEquipRequest(), makeItemUnequipRequest(),
        makeItemUpgradeRequest(), makeQuestAcceptRequest(), makeQuestProgress(),
        makeQuestSubmitRequest(), makeQuestComplete(),     makeChatSend(),
        makeChatBroadcast(),      makeWarScoreSnapshot(),  makeWarContribute(),
        makeWarObjectiveState(),  makeWarResult(),         makeMoveSnapshot(),
        makeEntitySnapshot(),     makeCombatKillReward(),  makePlayerDead(),
        makeMapSnapshot(),        makeMovePath(),
    };
    return schemas;
}

fw::Error validationError(std::string message) {
    return fw::make_error(fw::ErrorCode::ProtocolError, std::move(message));
}

// 数值必须是整数且落在范围内。
fw::Result<void> validateNumber(const FieldSpec& field, const fw::Json& value) {
    if (!value.is_number()) {
        return validationError(std::string(field.name) + " 必须是数值");
    }
    const double raw = value.as_double();
    // JSON 数值以双精度承载，非整数一律拒绝，避免小数被静默截断。
    if (raw != static_cast<double>(static_cast<std::int64_t>(raw))) {
        return validationError(std::string(field.name) + " 必须是整数");
    }
    const auto numeric = static_cast<std::int64_t>(raw);
    if (numeric < field.min_value || numeric > field.max_value) {
        return validationError(std::string(field.name) + " 超出允许范围 [" +
                                std::to_string(field.min_value) + ", " +
                                std::to_string(field.max_value) + "]");
    }
    if (field.type == FieldType::Uint32 && numeric > kMaxUint32Value) {
        return validationError(std::string(field.name) + " 超出 uint32 范围");
    }
    if (field.type == FieldType::Uint64 && (numeric < 0 || numeric > kMaxSafeJsonInteger)) {
        return validationError(std::string(field.name) + " 超出 uint64 安全范围");
    }
    return {};
}

fw::Result<void> validateField(const FieldSpec& field, const fw::Json& value) {
    switch (field.type) {
    case FieldType::Bool:
        if (!value.is_bool()) {
            return validationError(std::string(field.name) + " 必须是布尔值");
        }
        return {};
    case FieldType::Uint32:
    case FieldType::Uint64:
    case FieldType::Int64:
        return validateNumber(field, value);
    case FieldType::String:
        if (!value.is_string()) {
            return validationError(std::string(field.name) + " 必须是字符串");
        }
        if (field.max_length > 0 && value.as_string().size() > field.max_length) {
            return validationError(std::string(field.name) + " 长度超过上限 " +
                                    std::to_string(field.max_length));
        }
        return {};
    case FieldType::Enum: {
        if (!value.is_string()) {
            return validationError(std::string(field.name) + " 必须是字符串枚举");
        }
        const std::string text = value.as_string();
        const bool allowed = std::any_of(field.allowed.begin(), field.allowed.end(),
                                         [&text](std::string_view candidate) {
                                             return candidate == text;
                                         });
        if (!allowed) {
            return validationError(std::string(field.name) + " 取值不在白名单内: " + text);
        }
        return {};
    }
    case FieldType::Uint64Array:
    case FieldType::Int64Array: {
        if (!value.is_array()) {
            return validationError(std::string(field.name) + " 必须是数组");
        }
        const auto& items = value.as_array();
        if (field.max_count > 0 && items.size() > field.max_count) {
            return validationError(std::string(field.name) + " 元素数量超过上限 " +
                                    std::to_string(field.max_count));
        }
        for (const auto& item : items) {
            if (!item.is_number()) {
                return validationError(std::string(field.name) + " 的元素必须是数值");
            }
            const double raw = item.as_double();
            if (raw != static_cast<double>(static_cast<std::int64_t>(raw))) {
                return validationError(std::string(field.name) + " 的元素必须是整数");
            }
            const auto numeric = static_cast<std::int64_t>(raw);
            if (numeric < field.min_value || numeric > field.max_value) {
                return validationError(std::string(field.name) + " 的元素超出允许范围");
            }
        }
        return {};
    }
    }
    return validationError("未知的字段类型");
}

} // namespace

const std::vector<MessageSchema>& messageSchemas() {
    return buildSchemas();
}

const MessageSchema* findMessageSchema(MessageType type) {
    for (const auto& schema : messageSchemas()) {
        if (schema.type == type) {
            return &schema;
        }
    }
    return nullptr;
}

fw::Result<void> validateMessagePayload(MessageType type, const fw::Json& payload) {
    const MessageSchema* schema = findMessageSchema(type);
    if (schema == nullptr) {
        return validationError("未知消息类型，无法校验载荷");
    }
    if (!payload.is_object()) {
        return validationError(std::string(schema->name) + " 的载荷必须是对象");
    }

    // 已声明字段逐一校验。
    for (const auto& field : schema->fields) {
        if (!payload.has(field.name)) {
            if (field.required) {
                return validationError(std::string(schema->name) + " 缺少必填字段: " +
                                        std::string(field.name));
            }
            continue;
        }
        auto result = validateField(field, payload.at(field.name));
        if (!result.ok()) {
            return validationError(std::string(schema->name) + " 字段校验失败: " +
                                    result.error().message);
        }
    }

    // 未声明字段一律拒绝：客户端不得夹带服务端未预期的字段。
    for (const auto& entry : payload.as_object()) {
        const bool declared = std::any_of(
            schema->fields.begin(), schema->fields.end(),
            [&entry](const FieldSpec& field) { return field.name == entry.first; });
        if (!declared) {
            return validationError(std::string(schema->name) + " 出现未声明字段: " +
                                    entry.first);
        }
    }

    return {};
}

fw::Json messageSchemaToJson() {    fw::Json root = fw::Json::Object{};
    root["protocol_major"] = fw::Json(static_cast<double>(kProtocolVersion.major));
    root["protocol_minor"] = fw::Json(static_cast<double>(kProtocolVersion.minor));

    fw::Json messages = fw::Json::Array{};
    for (const auto& schema : messageSchemas()) {
        fw::Json entry = fw::Json::Object{};
        entry["name"] = fw::Json(std::string(schema.name));
        entry["group"] = fw::Json(std::string(messageGroupName(schema.group)));
        entry["direction"] = fw::Json([&schema] {
            switch (schema.direction) {
            case MessageDirection::ClientToServer: return std::string("client_to_server");
            case MessageDirection::ServerToClient: return std::string("server_to_client");
            case MessageDirection::Both: return std::string("both");
            }
            return std::string("unknown");
        }());

        fw::Json fields = fw::Json::Array{};
        for (const auto& field : schema.fields) {
            fw::Json fieldEntry = fw::Json::Object{};
            fieldEntry["name"] = fw::Json(std::string(field.name));
            fieldEntry["type"] = fw::Json([&field] {
                switch (field.type) {
                case FieldType::Bool: return std::string("bool");
                case FieldType::Uint32: return std::string("uint32");
                case FieldType::Uint64: return std::string("uint64");
                case FieldType::Int64: return std::string("int64");
                case FieldType::String: return std::string("string");
                case FieldType::Enum: return std::string("enum");
                case FieldType::Uint64Array: return std::string("uint64[]");
                case FieldType::Int64Array: return std::string("int64[]");
                }
                return std::string("unknown");
            }());
            fieldEntry["required"] = fw::Json(field.required);
            fieldEntry["min_value"] = fw::Json(static_cast<double>(field.min_value));
            fieldEntry["max_value"] = fw::Json(static_cast<double>(field.max_value));
            fieldEntry["max_length"] = fw::Json(static_cast<std::uint64_t>(field.max_length));
            fieldEntry["max_count"] = fw::Json(static_cast<std::uint64_t>(field.max_count));
            if (!field.allowed.empty()) {
                fw::Json allowed = fw::Json::Array{};
                for (const auto& candidate : field.allowed) {
                    allowed.push_back(fw::Json(std::string(candidate)));
                }
                fieldEntry["allowed"] = std::move(allowed);
            }
            fields.push_back(std::move(fieldEntry));
        }
        entry["fields"] = std::move(fields);
        messages.push_back(std::move(entry));
    }
    root["messages"] = std::move(messages);
    return root;
}

namespace {

std::string_view fieldTypeName(FieldType type) {
    switch (type) {
    case FieldType::Bool: return "bool";
    case FieldType::Uint32: return "uint32";
    case FieldType::Uint64: return "uint64";
    case FieldType::Int64: return "int64";
    case FieldType::String: return "string";
    case FieldType::Enum: return "enum";
    case FieldType::Uint64Array: return "uint64[]";
    case FieldType::Int64Array: return "int64[]";
    }
    return "unknown";
}

std::string_view directionName(MessageDirection direction) {
    switch (direction) {
    case MessageDirection::ClientToServer: return "client_to_server";
    case MessageDirection::ServerToClient: return "server_to_client";
    case MessageDirection::Both: return "both";
    }
    return "unknown";
}

// 单个字段的契约片段。
std::string describeField(const FieldSpec& field) {
    std::string text = std::string(field.name) + ":" + std::string(fieldTypeName(field.type));
    text += field.required ? "!" : "?";

    switch (field.type) {
    case FieldType::Bool:
        break;
    case FieldType::Uint32:
    case FieldType::Uint64:
    case FieldType::Int64:
        text += " " + std::to_string(field.min_value) + ".." +
                std::to_string(field.max_value);
        break;
    case FieldType::String:
        text += " <=" + std::to_string(field.max_length);
        break;
    case FieldType::Enum: {
        text += " {";
        for (std::size_t i = 0; i < field.allowed.size(); ++i) {
            if (i > 0) {
                text += "|";
            }
            text += std::string(field.allowed[i]);
        }
        text += "}";
        break;
    }
    case FieldType::Uint64Array:
    case FieldType::Int64Array:
        text += " " + std::to_string(field.min_value) + ".." +
                std::to_string(field.max_value) + " <=" + std::to_string(field.max_count) +
                "[]";
        break;
    }
    return text;
}

} // namespace

std::vector<std::string> messageSchemaContractLines() {
    std::vector<std::string> lines;
    lines.reserve(messageSchemas().size());
    for (const auto& schema : messageSchemas()) {
        std::string line = std::string(schema.name) + " " +
                           std::string(directionName(schema.direction)) + " " +
                           std::string(messageGroupName(schema.group));
        for (const auto& field : schema.fields) {
            line += " " + describeField(field);
        }
        lines.push_back(std::move(line));
    }
    return lines;
}

std::string messageSchemaContract() {
    std::string text;
    text += "# 协议契约（由 game-config-tool protocol 生成，请勿手工编辑）\n";
    text += "# 协议版本: " + describeVersion(kProtocolVersion) + "\n";
    text += "# 字段语法: <名称>:<类型>! 必填 / ? 可选；数值 <min>..<max>；"
            "字符串 <=<长度>；数组 <=<元素数>[]；枚举 {a|b}\n";
    for (const auto& line : messageSchemaContractLines()) {
        text += line;
        text += "\n";
    }
    return text;
}

} // namespace game::protocol
