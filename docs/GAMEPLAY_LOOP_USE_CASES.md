# 玩法闭环用例设计文档

> 状态：M1–M4 已实施并通过本机门禁；UC-09 国战结算已接上（占满目标触发、胜方按贡献发奖、幂等、全在线广播）。怪物/掉落/国战目标为演示用种子世界，完整地图与 AI 仍属后续内容。  
> 范围：关闭「玩法闭环缺口」中的五条工作项：应用用例编排、服务端 handler、登录快照与持久化、客户端 UI 数据驱动、端到端测试门禁。  
> 关联文档：`GAME_REQUIREMENTS.md`、`GAME_TECH_PLAN.md`、`docs/PROTOCOL.md`、`docs/OPERATIONS.md`。

## 1. 背景与目标

当前服务端只注册了 `session.hello`、`session.login`、`move.request` 三个 handler，端到端闭环只有移动链路。战斗、物品、任务、聊天、国战的领域逻辑、协议消息和客户端 UI 均已存在，但缺少服务端生产者，玩家意图无法形成完整闭环。

本文档定义的「玩法闭环」统一为：

```text
玩家输入 → 客户端发意图 → 服务端权威校验与结算 → 关键事件落库
       → 结果/广播/快照回传 → 客户端 UI 更新 → 重登后状态恢复
```

目标：

1. 打通战斗、拾取、装备强化、任务、聊天、国战六类核心用例。
2. 登录快照覆盖角色、装备、任务、国战数据，重登不丢玩法状态。
3. 客户端 UI 由服务端消息驱动，去掉装饰性/静态占位。
4. 每类闭环都有真实客户端 + 真实服务端的端到端测试，断言的是**中间过程**而非最终快照。
5. 保持既有分层、协议契约、容量与运维门禁不被破坏。

## 2. 设计原则

| 原则 | 要求 |
|---|---|
| 服务端权威 | 伤害、掉落、任务进度、国战积分、货币扣除全部在服务端结算；客户端只发意图 |
| 分层不变 | 领域规则放 `game/domain`，用例编排放新增的 `game/application`，协议编解码放 `game/protocol` |
| 单一事实来源 | 消息字段只在 `game/protocol/message_schema.hpp` 定义，改字段必须同步黄金文件并重跑契约测试 |
| 关键事件立即落库 | 升级、强化、任务提交、国战结算同步写；位置等高频数据继续异步批量写 |
| 全链路可观测 | 新增消息计数、拒绝原因、结算耗时指标；违规写审计哈希链 |
| 可验证 | 每条闭环都要有单位测试、handler 集成测试、进程级端到端测试三层证据 |

## 3. 用例总览

| ID | 用例 | 触发消息 | 主要输出 | 落库 | 闭环判据 |
|---|---|---|---|---|---|
| UC-01 | 施法战斗 | `combat.cast_request` | `combat.cast_result`、`combat.damage` | 升级/击杀事件 | 看到中间伤害帧与目标血量变化 |
| UC-02 | 拾取物品 | `item.pickup_request` | `item.pickup_result`、`item.inventory_snapshot` | 背包 | 掉落实体消失 + 背包 item_ids 增长 |
| UC-03 | 穿戴/卸下装备 | `item.equip_request` / `item.unequip_request` | `item.inventory_snapshot` | 装备表 | 槽位占用变化 + 属性重算 |
| UC-04 | 装备升星/强化 | `item.upgrade_request` | `item.inventory_snapshot` | 星级/精炼 + 银两 | 失败不掉星，银两与材料按出参扣除 |
| UC-05 | 接取任务 | `quest.accept_request` | `quest.progress` | `active_quests` | 重登后任务仍在追踪列表 |
| UC-06 | 提交任务 | `quest.submit_request` | `quest.complete`、奖励快照 | 经验/银两/等级 | 奖励到账 + 任务从活跃列表移除 |
| UC-07 | 发送聊天 | `chat.send` | `chat.broadcast` | 否 | 同频道其他玩家收到 sender_name 与 text |
| UC-08 | 国战贡献 | `war.contribute` | `war.score_snapshot`、`war.objective_state` | 贡献值 | 积分与目标进度按动作变化 |
| UC-09 | 国战结算 | 时间窗/积分达标 | `war.result` | 贡献与奖励 | 胜方判定与个人贡献一致 |
| UC-10 | 登录快照恢复 | `session.login` | 扩展后的 `session.login_result` + 快照推送 | 读 | 重登后装备/任务/国战状态一致 |

## 4. 应用用例层设计（`game/application`）

新增目录 `game/application/include/game/application/`，依赖 `game/domain` 与仓储接口，**不依赖网络与 SDL**。

建议类：

| 类 | 职责 | 依赖领域模块 |
|---|---|---|
| `CombatUseCases` | 施法校验、伤害结算、击杀事件、掉落触发 | `Combat`、`Skill`、`Rng` |
| `InventoryUseCases` | 拾取、穿脱、升星/精炼、容量与绑定校验 | `Equipment` |
| `QuestUseCases` | 接取、推进、提交、奖励发放 | `Quest`、`Progression` |
| `ChatUseCases` | 频道校验、敏感词、速率限制、广播构造 | 无领域依赖 |
| `WarUseCases` | 贡献、目标占领、积分、阶段推进与结算 | `NationWar` |
| `PlayerSnapshotUseCases` | 组装登录快照与增量快照 | 仓储接口 |

每个用例统一返回 `fw::Result<UseCaseOutcome>`，`UseCaseOutcome` 至少包含：

```text
changed         : 是否产生状态变化
events          : 领域事件列表（Damage/LevelUp/QuestCompleted/WarScored…）
notifications   : 需要下发的消息列表（type + payload）
persist_immediately : 是否触发同步落库
violation       : 可选安全违规原因
```

这样做的目的：handler 只做协议转换与会话操作，业务规则全部可脱离网络单测。

## 5. 服务端 handler 与权威校验

在 `game/apps/src/game_server.cpp` 注册下列 handler，统一经过现有分发器链路：**限流 → 类型解析 → schema 校验 → 登录态检查 → handler**。

### 5.1 通用校验

- 会话必须 `Authenticated`，由分发器保证。
- 所有客户端消息字段必须完全匹配 schema，未知字段拒绝。
- 每条业务消息记 `game_messages_total{type,result}`；拒绝记 `security_violation` 审计。
- 目标实体必须存在于当前 AOI 视野内，禁止跨地图、跨视野操作。

### 5.2 各用例校验要点

| 用例 | 服务端校验 | 拒绝原因 |
|---|---|---|
| UC-01 | `skill_id` 属于该职业技能树；目标存在且存活；距离 <= 技能射程；冷却结束；MP 足够 | `skill_not_found` / `target_out_of_range` / `cooldown_active` / `insufficient_mp` |
| UC-02 | `entity_id` 是掉落实体；距离 <= 拾取半径；背包未满；绑定规则允许 | `not_a_drop` / `target_out_of_range` / `inventory_full` / `bound_item` |
| UC-03 | 玩家拥有该 item_id；模板槽位与请求 slot 一致；原槽位先卸下；绑定状态允许 | `item_not_owned` / `slot_mismatch` / `bound_item` |
| UC-04 | 玩家拥有该道具；`target_star` 不超过上限；银两/材料足够；调用领域 `upgradeStar` | `item_not_owned` / `invalid_target_star` / `insufficient_funds` |
| UC-05 | quest_id 存在；等级满足前置；未接取且未完成 | `quest_not_found` / `level_too_low` / `already_active` |
| UC-06 | 任务处于活跃态；所有 objective `current >= required` | `quest_not_active` / `objective_incomplete` |
| UC-07 | 频道在白名单；文本长度合规；敏感词过滤；发送频率限制 | `invalid_channel` / `text_too_long` / `sensitive_word` / `rate_limited` |
| UC-08 | 当前阶段为 `battle`；玩家属于魏/蜀/吴；目标存在；距离合规；动作冷却结束 | `war_not_in_battle` / `invalid_target` / `target_out_of_range` / `cooldown_active` |

### 5.3 随机与结算

- 伤害浮动、暴击、命中、掉落 roll、升星概率统一通过 `Rng&` 注入，不使用全局随机。
- 建议随机种子按 `(player_id, tick, action_seq)` 派生，保证同一输入可复盘。
- 伤害公式与升星规则直接调用 `game/domain`，不在 handler 内重写数值逻辑。

## 6. 登录快照与持久化设计

### 6.1 协议契约修正（前置）

当前 `session.login_result` 的 schema 只声明了 `player_id` 与 `account`，但服务端实际多发了 `class_id`、`level`、`experience`、`silver`、`x`、`y`。接通快照前必须：

1. 在 `game/protocol/src/message_schema.cpp` 把这些字段正式加入 schema 并给出范围约束。
2. 新增 `active_quest_ids:uint64[]` 字段。
3. 运行 `game-config-tool protocol` 更新 `config/protocol/protocol_contract.txt`。
4. 重跑 `unit_game_protocol`，禁止手工编辑黄金文件。

### 6.2 登录推送顺序

```text
session.login_result  角色基础 + 坐标 + active_quest_ids
item.inventory_snapshot  背包 item_ids + silver + capacity
quest.progress × N   每个活跃任务一条初始进度
war.score_snapshot   国战阶段与三国积分
```

推送全部在登录 handler 内构造，由帧末统一发出，避免在 I/O 线程直接写场景。

### 6.3 落库策略

| 事件 | 落库方式 |
|---|---|
| 升级 | 同步 |
| 任务接取/提交 | 同步 |
| 装备穿脱/升星/拾取 | 同步 |
| 国战贡献/结算 | 同步 |
| 位置 | 现有异步批量写 |
| 聊天 | 不落库，写审计即可 |

`PlayerRecord` 已含 `equipment` 与 `active_quests`，SQLite 已有对应表，无需新增 schema 版本；若新增国战贡献字段，则按 `docs/OPERATIONS.md` 的迁移流程执行。

## 7. 客户端 UI 数据驱动设计

客户端现有 `WorldState::apply_message` 已能解析战斗、物品、任务、聊天、国战消息，但服务端没有生产者。接通后按以下映射驱动 UI：

| 消息 | UI 行为 |
|---|---|
| `session.login_result` | 初始化角色头像/职业/等级/经验/银两/坐标 |
| `item.inventory_snapshot` | 重建背包格与装备槽，显示图标与星级 |
| `quest.progress` | 更新任务追踪条目 `current/required` |
| `quest.complete` | 任务条目移除，弹出奖励飘字与音效 |
| `combat.damage` | 目标飘字、血条变化、受击特效 |
| `chat.broadcast` | 追加聊天行，按频道着色 |
| `war.score_snapshot` | 更新三国积分与阶段 |
| `war.objective_state` | 更新目标点归属与占领进度 |
| `war.result` | 结算面板与个人贡献 |

要求：UI 不再依赖本地装饰实体伪造战斗/掉落/任务状态；装饰建筑、镇民、萤火虫仍保持纯视觉，不进入 `WorldState`。

### 7.1 私聊的协议限制

`chat.send` 当前没有 `target_account` 字段，`private` 频道无法定向。v1 先支持 `world/current`；若要做私聊，需扩展 schema 并同步黄金文件，列入后续变更，不在本批用例内偷渡字段。

## 8. 测试设计

### 8.1 三层测试

| 层级 | 位置 | 验证内容 |
|---|---|---|
| 单元 | `tests/test_game_domain.cpp` 等 | 纯规则：伤害公式、升星失败不掉星、任务状态机、国战积分 |
| 用例单测 | 新增 `tests/test_game_application.cpp` | 用假仓储 + 确定性 Rng 验证用例编排、事件与持久化标记 |
| handler 集成 | `tests/test_game_server.cpp` | 真实分发器 + 内存仓储，验证校验顺序、拒绝原因、回包消息 |
| 进程 E2E | `tests/test_game_*_integration.cpp` | 真实服务端 + 真实客户端进程，验证中间帧与重登恢复 |

### 8.2 每条闭环的中间过程断言

| 用例 | 必须观察到的中间帧 | 禁止只断言 |
|---|---|---|
| UC-01 | `cast_result(accepted=true)` → `damage(damage>0)` → 目标血量下降 → 击杀触发 `quest.progress` | 最终等级/坐标 |
| UC-02 | 掉落实体在 AOI 中 → `pickup_result(success=true)` → `aoi.leave` → `inventory_snapshot` 增加 | 背包最终长度 |
| UC-03 | 旧槽位清空 → 新槽位出现 item_id → 属性重算事件 | 装备表最终行 |
| UC-04 | 银两/材料先扣 → `inventory_snapshot` 星级变化；失败时星级不变但材料扣 | 只测成功路径 |
| UC-05 | `accept_request` 后立刻收到 `quest.progress(0/required)` | 只查数据库 |
| UC-06 | `current==required` 时提交 → `quest.complete` 带经验/银两/等级 → 任务从追踪消失 | 只查奖励数值 |
| UC-07 | 第二个在线会话收到 `chat.broadcast`，`sender_name` 与 `text` 一致 | 只测本机回显 |
| UC-08 | `war.contribute` 后 `score_snapshot` 积分变化 + `objective_state` 进度变化 | 只查数据库 |
| UC-09 | `war.result` 的 winner 与积分/占领规则一致，`personal_contribution` 与事件累加一致 | 只查结算表 |
| UC-10 | 重登后依次收到 login_result + inventory + quest.progress + war.score，且值与下线前一致 | 只查登录成功 |

### 8.3 负向与安全测试

- 未登录发送业务消息 → `not_authenticated` 审计 + 拒绝。
- 字段越界、未知字段、错误枚举 → `ProtocolError` 拒绝，不进业务层。
- 距离过远施法/拾取、跨地图目标 → 拒绝并写 `security_violation`。
- 冷却中重复施法、重复提交任务 → 幂等拒绝，不重复发奖。
- 升星失败 → 星级不变，材料按出参扣除。
- 私聊频道在当前 schema 下发送 → 明确拒绝，提示不支持。
- 500 人容量冒烟重跑：新消息不得让 tick P99 超过 16.6ms、广播 P99 超过 50ms。

### 8.4 测试证据

每批用例至少留存：

- ctest 输出与用例名；
- 协议帧 trace（type、seq、关键字段，不记 token）；
- 服务端指标快照（`game_messages_total`、拒绝计数、审计链）；
- 对 UC-10 额外留存下线前/重登后快照对比。

## 9. 实施顺序与验收门槛

| 阶段 | 内容 | 完成判据 |
|---|---|---|
| M1 | 新增 `game/application` 用例 + schema 修正 + 黄金文件更新 | 用例单测全绿，协议契约测试全绿 |
| M2 | 服务端注册 8 类 handler + 同步落库 + 快照推送 | handler 集成测试全绿，审计/指标可观测 |
| M3 | 客户端 UI 改为服务端消息驱动 | 截图/E2E 显示真实战斗、背包、任务、聊天、国战数据 |
| M4 | 端到端测试与负向测试入库 CI | 新增测试全绿，容量门禁不回归 |
| M5 | 跑通 v0.1 验收链：建角 → 打怪升级 → 掉装 → 升星 → 交任务 → 重登不丢 | 与 `GAME_REQUIREMENTS.md` 第 8 节一致 |

## 10. 风险与开放问题

1. **背包详情表达**：`item.inventory_snapshot` 只有 `item_ids`，没有 template_id/star/refine。需要约定 `item_ids` 是实例 ID，并由客户端查询本地配置缓存，或扩展数组字段；本批先按「实例 ID + 本地配置表」实现。
2. **怪物与掉落未落地**：UC-01/UC-02 的击杀与掉落来源需要新增怪物 AI 与掉落表，属于 M2 前置依赖。
3. **国战战场未落地**：UC-08/UC-09 需要战场地图、时间窗与目标点实体，属于 M2 前置依赖。
4. **私聊字段缺口**：见 7.1，本批不支持。
5. **性能影响**：新广播消息会叠加到 500 人同屏链路，必须在 M4 重跑容量门禁，不凭直觉扩容。
6. **随机可复盘**：需要确定种子派生规则的日志格式，否则线上仍难定位「这一刀为什么暴击」。

## 11. 与其他文档的关系

- 协议字段以 `docs/PROTOCOL.md` 与 `config/protocol/protocol_contract.txt` 为准，本文档不复制完整 schema。
- 落库/迁移/备份策略以 `docs/OPERATIONS.md` 为准。
- 性能预算以 `docs/CAPACITY.md` 为准。
- 架构决策新增时写入 `docs/adr/`，不要只写本文档。
