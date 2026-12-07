#pragma once

// 协议消息 schema：字段类型、必填性、取值范围与枚举白名单。
//
// 作用（方案 2.2 契约测试 + 2.6 输入校验）：
//   * 单一事实来源：服务端与客户端引用同一份定义，字段一改两边同时生效；
//   * 输入校验：所有客户端消息的字段按 schema 逐项校验，
//     越界/类型错/未知字段一律拒绝并给出明确原因，而不是让脏数据进业务层；
//   * 契约测试：schema 可序列化为 JSON 并与仓库内的黄金文件比对，
//     任何字段变更若未同步更新契约文件即测试失败。
//
// 纯逻辑，无 IO。

#include <cstdint>
#include <string_view>
#include <vector>

#include "framework/core/result.hpp"
#include "framework/serial/json.hpp"
#include "game/protocol/message_type.hpp"

namespace game::protocol {

// 字段类型。
enum class FieldType : std::uint8_t {
    Bool = 0,
    Uint32,
    Uint64,
    Int64,
    String,
    Enum,
    Uint64Array,
    Int64Array,
};

// 单个字段的约束。
struct FieldSpec {
    std::string_view name;         // 线上字段名
    FieldType type{FieldType::String};
    bool required{false};          // 是否必填
    std::int64_t min_value{0};     // 数值下界（数值类型生效）
    std::int64_t max_value{0};     // 数值上界（数值类型生效）
    std::size_t max_length{0};     // 字符串字节上限（String 生效）
    std::size_t max_count{0};      // 数组元素上限（Uint64Array 生效）
    std::vector<std::string_view> allowed;  // 枚举白名单（Enum 生效）
};

// 一个消息的完整 schema。
struct MessageSchema {
    MessageType type{MessageType::SessionHello};
    std::string_view name;        // wire name，与 messageTypeName 一致
    MessageGroup group{MessageGroup::Session};
    MessageDirection direction{MessageDirection::ClientToServer};
    std::vector<FieldSpec> fields;
};

// 全部消息 schema，按消息类型枚举顺序。
const std::vector<MessageSchema>& messageSchemas();

// 按消息类型查找 schema。未知类型返回 nullptr。
const MessageSchema* findMessageSchema(MessageType type);

// 校验消息负载：
//   * 必填字段必须存在；
//   * 字段类型必须匹配；
//   * 数值必须落在 [min_value, max_value]；
//   * 字符串长度不超过上限；
//   * 枚举值必须在白名单内；
//   * 数组元素必须是非负整数且数量不超上限；
//   * 出现 schema 未声明的字段一律拒绝（防止客户端塞入越权字段）。
// 失败时 error 输出首个问题的具体位置与原因。
fw::Result<void> validateMessagePayload(MessageType type, const fw::Json& payload);

// 把 schema 序列化为规范化 JSON（用于客户端代码生成与文档）。
fw::Json messageSchemaToJson();

// 生成行式协议契约文本：每条消息一行，字段顺序固定。
//
// 为什么不用 JSON 做契约黄金文件：契约的价值在于「变更一眼可见」。
// 单行 JSON 在 git diff 里是整行替换，字段级差异完全看不出来；
// 行式格式让每次字段增删改都只体现为对应行的局部差异。
//
// 格式：
//   # 协议契约（自动生成，请勿手工编辑）
//   # 协议版本: 1.0
//   <消息名> <方向> <分组> <字段>...
// 字段语法：
//   <字段名>:<类型>!          必填
//   <字段名>:<类型>?          可选
//   约束后缀：数值 <min>..<max>，字符串 <=<长度>，数组 <=<元素数>[]，枚举 {a|b|c}
std::vector<std::string> messageSchemaContractLines();

// 契约文本的完整内容（含文件头注释）。
std::string messageSchemaContract();

} // namespace game::protocol
