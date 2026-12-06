#pragma once

// 协议层统一入口。
//
// 客户端与服务端都只 include 这一个头，即可获得：
//   * 协议版本与兼容性判定；
//   * 消息类型、方向与分组；
//   * 消息 schema 与输入校验；
//   * TCP / UDP 帧编解码。
//
// 依赖方向：protocol → framework 的纯数据组件（Json / Result）。
// 不依赖网络层、不依赖 IO、不依赖 game/domain，
// 以保证客户端可以在不引入服务端领域实现的前提下复用协议定义。

#include "game/protocol/constants.hpp"
#include "game/protocol/message_schema.hpp"
#include "game/protocol/message_type.hpp"
#include "game/protocol/protocol_frame.hpp"
#include "game/protocol/protocol_version.hpp"
