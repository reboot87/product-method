# 协议契约（Protocol Contract）

> 协议版本：**1.0**（major=1, minor=0）
> 权威定义：`game/protocol/`（C++ 单一事实来源）
> 黄金文件：`config/protocol/protocol_contract.txt`（由工具生成，勿手工编辑）

## 1. 设计约束

| 约束 | 决策 | 理由 |
|------|------|------|
| 消息标识 | 稳定字符串名（wire name），如 `session.login` | 可读、排障友好；增删消息不改动其它消息编号 |
| 字段定义 | 单一 C++ schema，服务端与客户端共用 | 契约测试可比对「一份定义」而非两份拷贝 |
| 版本协商 | 握手阶段交换 major/minor，不逐帧携带 | 逐帧带版本浪费带宽；握手期协商足以识别不兼容 |
| 传输分层 | TCP（可靠）走登录/交易/任务；UDP（实时）走位置/技能/AOI | 见 GAME_TECH_PLAN.md 第 5 节 |
| 权威性 | 客户端只发意图，伤害/掉落/任务进度全部服务端结算 | GAME_TECH_PLAN.md 2.6 安全条款 |

## 2. 帧格式

TCP 可靠通道：

```json
{"t": "<消息类型>", "seq": 42, "d": { ... }}
```

UDP 实时通道（额外携带逻辑帧号与已确认帧号，用于乱序与丢包检测）：

```json
{"t": "<消息类型>", "seq": 42, "tick": 123456, "ack": 123450, "d": { ... }}
```

约定：

- `seq = 0` 表示服务端主动推送帧；`seq > 0` 表示请求帧，响应回显同一 `seq`。
- `d` 为消息载荷，其字段由 schema 逐项约束。
- 帧解析只校验信封结构（类型名已知、字段类型正确）；业务字段的取值校验由 schema 完成。

## 3. 版本兼容性规则

| 客户端 major | 服务端 major | 客户端 minor | 结果 |
|---|---|---|---|
| 相同 | 相同 | ≤ 服务端 | **兼容** |
| 相同 | 相同 | > 服务端 | 不兼容（客户端可能依赖服务端未实现的能力） |
| 不同 | — | — | 不兼容（协议骨架破坏性变更） |

兼容策略约束了演进方式：**minor 只能追加可选字段与新消息类型**，既有字段的语义与类型不得改变；任何破坏性变更必须提升 major。

不兼容时的处理：服务端在握手响应中明确告知客户端版本不兼容并断开，而不是让客户端在半途因字段缺失而崩溃。

## 4. 消息分组

| 分组 | 覆盖内容 |
|------|----------|
| `session` | 握手、登录、登出、错误通知 |
| `movement` | 寻路意图、位置同步、AOI 进出 |
| `combat` | 施法请求、施法结果、伤害结算 |
| `item` | 拾取、背包快照、穿脱、强化 |
| `quest` | 接取、进度、提交、完成 |
| `social` | 聊天发送与广播 |
| `war` | 积分快照、贡献、目标点状态、结算 |

完整的消息与字段定义见 `config/protocol/protocol_contract.txt`。

## 5. 输入校验

服务端对**所有**客户端消息按 schema 逐字段校验，任一不满足即拒绝并返回明确原因：

- 必填字段缺失 → 拒绝
- 字段类型不符 → 拒绝
- 数值超出 `[min, max]` → 拒绝
- 数值非整数 → 拒绝（防止小数被静默截断）
- 字符串超过字节上限 → 拒绝
- 枚举值不在白名单 → 拒绝
- 数组元素数量或取值越界 → 拒绝
- **出现 schema 未声明的字段 → 拒绝**（防止客户端夹带越权字段）

数值精度边界：JSON 以双精度承载整数，协议层把实体 ID 等上限收紧到 2^40-1（1099511627775），保证编解码往返无损且序列化仍为十进制整数文本。

## 6. 契约测试

```
config/protocol/protocol_contract.txt   # 黄金文件（生成物，提交入库）
game/protocol/                           # 权威定义
tests/test_game_protocol.cpp             # 契约测试
```

字段变更后必须重新生成黄金文件，否则测试失败：

```bash
cmake --build build/release
./build/release/bin/game-config-tool protocol --out config/protocol/protocol_contract.txt
```

CI 通过 `tools/verify_artifacts.sh` 校验黄金文件与源码一致。

## 7. 配置产物

服务端与客户端共用同一份配置导出结果：`config/game/game_config.export.json`。

- `content_hash`：配置表的 SHA-256 指纹。客户端与服务端各自加载后比对指纹，可立即发现版本错配。
- 校验分两重：产物自洽性（`content_hash` 与 `tables` 重算值一致）、产物与源配置一致。

```bash
./build/release/bin/game-config-tool export --config config/game --out config/game/game_config.export.json
./build/release/bin/game-config-tool verify --config config/game --artifact config/game/game_config.export.json
```

## 8. 相关文档

- 需求：`GAME_REQUIREMENTS.md`
- 技术方案：`GAME_TECH_PLAN.md`（第 5 节协议设计、第 6 节服务端核心设计）
- 架构决策：`docs/adr/`
