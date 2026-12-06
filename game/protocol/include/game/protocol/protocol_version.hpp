#pragma once

// 协议版本与兼容性判定。
//
// 方案 5「版本化」：协议带 version 字段，服务端与客户端均可识别不兼容版本
// 并给出明确错误，而不是在解析半途因字段缺失而崩溃。
//
// 兼容规则（major/minor 语义）：
//   * major 不同 → 不兼容。协议骨架发生破坏性变化，必须拒绝连接。
//   * major 相同 → 兼容。minor 只能追加可选字段与新消息类型，
//     既有字段的语义与类型不得改变。
//   * 客户端 minor 高于服务端 → 不兼容。客户端可能依赖服务端尚未实现的新能力。
//
// 纯逻辑，无 IO。

#include <cstdint>
#include <string>

namespace game::protocol {

struct ProtocolVersion {
    std::uint16_t major{0};
    std::uint16_t minor{0};

    bool operator==(const ProtocolVersion& other) const {
        return major == other.major && minor == other.minor;
    }
    bool operator!=(const ProtocolVersion& other) const { return !(*this == other); }
};

// 当前实现支持的协议版本。
inline constexpr ProtocolVersion kProtocolVersion{1, 0};

// 服务端可接受的最低客户端版本。灰度期用于拒绝过旧客户端，避免语义误解。
inline constexpr ProtocolVersion kMinimumClientVersion{1, 0};

// 兼容性判定。client 为客户端声明的版本，server 为服务端实现的版本。
bool isCompatible(ProtocolVersion client, ProtocolVersion server);

// 生成人类可读的版本描述，用于日志与错误信息。
std::string describeVersion(ProtocolVersion version);

} // namespace game::protocol
