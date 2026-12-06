#pragma once

// SHA-256 摘要（纯逻辑，无 IO、无外部依赖）。
//
// 用途：
//   * 配置导出产物的内容指纹：服务端与客户端各自加载同一份导出结果后，
//     用摘要确认双方使用的是同一版本配置，避免「服务端已更新、客户端还是旧表」
//     这类只在运行期才暴露的错配。
//   * 协议契约黄金文件的校验：契约文件被意外改动时能立即发现。
//
// 用途仅限「一致性指纹」，不用于口令或签名等安全场景。

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace fw {

// 32 字节摘要。
using Sha256Digest = std::array<std::uint8_t, 32>;

// 计算摘要。
Sha256Digest sha256(std::string_view data);

// 摘要的十六进制小写表示（64 字符）。
std::string toHex(const Sha256Digest& digest);

} // namespace fw
