#pragma once

// 游戏配置导出（infrastructure 层）。
//
// 职责：
//   1. 加载并校验全部配置表（缺字段、非法引用一律失败，不带病导出）；
//   2. 把各表合并为一份规范化产物，作为服务端与客户端共用的唯一配置来源；
//   3. 计算产物内容指纹（SHA-256），用于检测产物与源配置是否已脱节。
//
// 依赖方向：本层可依赖 framework 的 Json / SHA-256 与 game/protocol；
// game/domain 不依赖本层。

#include <string>
#include <vector>

#include "framework/core/result.hpp"

namespace game::infrastructure {

// 参与导出与校验的配置表文件（顺序即合并产物中的键序）。
const std::vector<std::string>& configTableFiles();

// 导出结果。
struct ConfigExport {
    // tables 部分的规范化 JSON 文本（哈希对象）。
    std::string payload;
    // payload 的 SHA-256 十六进制指纹。
    std::string content_hash;
    // 完整导出文件内容（供落盘）。
    std::string document;
};

// 导出配置。
// 失败原因包括：文件缺失、JSON 非法、schema 校验失败、引用完整性校验失败。
fw::Result<ConfigExport> exportGameConfig(const std::string& configDirectory);

// 校验既有导出产物是否与源配置一致。
// 用于 CI：源配置改动后未重新导出即报错，避免客户端与服务端配置版本错配。
// 一致返回空 Error；不一致时 error 说明差异所在。
fw::Result<void> verifyGameConfigExport(const std::string& configDirectory,
                                        const std::string& artifactPath);

} // namespace game::infrastructure
