#pragma once

// 协议消息类型与分组。
//
// 方案 5「消息分组」：会话、移动、战斗、物品、任务、聊天社交、国战。
// 消息类型用稳定字符串名（wire name）在网络上传输：
//   * 名字可读，排障时直接看日志；
//   * 增删消息类型不改变其它消息的编号，契约测试只比对名字与字段；
//   * 名字是契约的一部分，改名等同于破坏性变更，必须提升协议 major 版本。
//
// 纯逻辑，无 IO。

#include <cstdint>
#include <optional>
#include <ostream>
#include <string_view>
#include <vector>

namespace game::protocol {

// 消息分组。
enum class MessageGroup : std::uint8_t {
    Session = 0,   // 会话：握手、登录、登出、心跳
    Movement,      // 移动：寻路意图、位置同步、AOI 进出
    Combat,        // 战斗：施法、结算、伤害
    Item,          // 物品：拾取、背包快照、穿脱、强化
    Quest,         // 任务：接取、进度、提交、完成
    Social,        // 聊天社交
    War,           // 国战：积分、贡献、目标点状态、结算
};

// 消息方向。
enum class MessageDirection : std::uint8_t {
    ClientToServer = 0,
    ServerToClient,
    Both,
};

// 枚举的流式输出：便于日志、测试断言与协议调试。
inline std::ostream& operator<<(std::ostream& out, MessageGroup group) {
    return out << static_cast<int>(group);
}
inline std::ostream& operator<<(std::ostream& out, MessageDirection direction) {
    return out << static_cast<int>(direction);
}

// 全部消息类型。
enum class MessageType : std::uint16_t {
    // ---- 会话 ----
    SessionHello = 0,
    SessionHelloOk,
    SessionError,
    SessionLogin,
    SessionLoginResult,
    SessionLogout,

    // ---- 移动 ----
    MoveRequest,
    MoveUpdate,
    AoiEnter,
    AoiLeave,

    // ---- 战斗 ----
    CombatCastRequest,
    CombatCastResult,
    CombatDamage,

    // ---- 物品 ----
    ItemPickupRequest,
    ItemPickupResult,
    ItemInventorySnapshot,
    ItemEquipRequest,
    ItemUnequipRequest,
    ItemUpgradeRequest,

    // ---- 任务 ----
    QuestAcceptRequest,
    QuestProgress,
    QuestSubmitRequest,
    QuestComplete,

    // ---- 聊天社交 ----
    ChatSend,
    ChatBroadcast,

    // ---- 国战 ----
    WarScoreSnapshot,
    WarContribute,
    WarObjectiveState,
    WarResult,

    // ---- 批量同步（500 人同屏的消息合并，方案 6.2）----
    // 追加在枚举末尾，避免改变已有消息类型的数值编号（协议兼容性）。
    MoveSnapshot,

    // ---- 怪物与掉落（M5 玩法闭环）----
    // 追加在 MoveSnapshot 之后，保持既有编号不变。
    EntitySnapshot,       // 权威怪物/掉落实体快照
    CombatKillReward,     // 击杀奖励（经验/银两/等级）
    PlayerDead,           // 玩家死亡/复活计时

    // ---- 完整地图与权威寻路 ----
    // 追加在末尾以保持既有编号不变。
    MapSnapshot,          // 完整地图快照（地形矩形，登录后下发一次）
    MovePath,             // 服务端权威 A* 路径（waypoint 序列）
};

// 枚举的流式输出：便于日志、测试断言与协议调试。
inline std::ostream& operator<<(std::ostream& out, MessageType type) {
    return out << static_cast<int>(type);
}

// 消息类型的稳定字符串名（wire name）。
std::string_view messageTypeName(MessageType type);

// 由 wire name 反查消息类型。未知名字返回空 optional（不得静默接受）。
std::optional<MessageType> messageTypeFromName(std::string_view name);

// 消息所属分组。
MessageGroup messageGroupOf(MessageType type);

// 消息方向。
MessageDirection messageDirectionOf(MessageType type);

// 分组的稳定字符串名。
std::string_view messageGroupName(MessageGroup group);

// 全部消息类型，按枚举声明顺序。
const std::vector<MessageType>& allMessageTypes();

} // namespace game::protocol
