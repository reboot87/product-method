#include "game/protocol/protocol_version.hpp"

#include <string>

namespace game::protocol {

bool isCompatible(ProtocolVersion client, ProtocolVersion server) {
    // major 不同：协议骨架破坏性变更，直接不兼容。
    if (client.major != server.major) {
        return false;
    }
    // 客户端 minor 高于服务端：客户端可能依赖服务端尚未实现的新能力。
    if (client.minor > server.minor) {
        return false;
    }
    return true;
}

std::string describeVersion(ProtocolVersion version) {
    return std::to_string(version.major) + "." + std::to_string(version.minor);
}

} // namespace game::protocol
