# 玩法闭环用例设计文档

> 状态：M1–M5 已实施并通过本机门禁；UC-09 国战结算已接上（占满目标触发、胜方按贡献发奖、幂等、全在线广播）。怪物已升级为配置驱动的确定性 AI（巡逻/追击/攻击/死亡/重生）+ 掉落表，M5 整条链（建角→打怪升级→掉装→升星→交任务→重登不丢）由 `game-m5-chain-visual` 真实链路跑通并导出截图。完整地图与寻路网格仍需后续内容。  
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
| M5 | 跑通 v0.1 验收链：建角 → 打怪升级 → 掉装 → 升星 → 交任务 → 重登不丢 | ✅ 已跑通，`game-m5-chain-visual` 导出 7 张真实截图 |

## 9.1 M5 实施明细（怪物 AI 与掉落表）

| 交付物 | 位置 | 说明 |
|---|---|---|
| 怪物领域模型 | `game/domain/monster.{hpp,cpp}` | 模板/运行时实体、确定性 AI 状态机（idle/patrol/chase/attack/dead）、按权重+概率的掉落表 roll；纯逻辑、Rng 注入 |
| 怪物与道具配置 | `config/game/monsters.json`、`items.json` | 4 种怪物（灰狼/山贼/猛虎/山寨头目）含 AI 参数、经验/银两奖励与掉落表；3 件装备模板。此前 `equipmentTemplates` 从未加载，掉落拾取链路因此断开，本批补齐 |
| 配置加载与校验 | `config_loader.{hpp,cpp}` | 加载怪物/道具表，`validateConfig` 校验掉落引用的装备模板必须存在；导出黄金文件本批纳入 9 张表（后续接入 `map.json` 后为 10 张，见 9.3） |
| 服务端世界与 AI | `gameplay_use_cases.{hpp,cpp}` + `game_server.cpp` | `seed_world` 配置驱动生成怪物；逻辑帧 `tick_monsters` 推进 AI、怪物攻击玩家扣 HP、死亡延迟重生；击杀经掉落表产出装备、结算经验/银两（可升级） |
| 权威实体消息 | `entity.snapshot` / `combat.kill_reward` / `player.dead` | 新增 3 条 ServerToClient 消息及 schema；登录后与击杀后下发怪物/掉落实体快照，客户端由消息驱动绘制 |
| 客户端渲染 | `world_state.{hpp,cpp}` + `renderer.cpp` | `WorldEntity` 区分怪物(kind=1)/掉落(kind=2)，程序化红色兽体与金色掉落光效；怪物血条按 hp/max_hp 绘制，权威实体与纯视觉装饰严格区分 |
| 验收证据 | `tools/m5_chain_visual.cpp`、`docs/screenshots/m5_visual/`、`docs/screenshots/m5_chain.gif` | 真实 GameServer + TCP 客户端 + 真实帧 + SdlRenderer 离屏渲染，跑通全链并导出 7 张截图与流程动图 |

M5 实测（`game-m5-chain-visual`，120 tick/s）：登录后视野内 8 只权威怪物 AI 巡逻/追击；接任务→连杀 5 只灰狼（经验 +30/只、银两 +6/只，Lv1→Lv2）→任务进度 5/5；拾取掉落获得 item_id=14→升星成功（银两 30→20）→提交任务（Lv3、银两 120）；断线重登后等级 3/银两 120/背包 1 件全部恢复。截图见 `docs/screenshots/m5_visual/`。

## 9.2 500 人同屏下的实体同步（轮转投递）

怪物接入后必须重跑 500 人容量门禁——**首轮确实失败**：tick P99 从 16.6ms 退化到 25ms，`tick_within_budget=false`。

定位过程（对照实验，非猜测）：

1. 用 HEAD 基线 worktree 做同机对照：基线 P99 稳定 16.6ms、零超标，说明是本次改动引入的真实回归，不是本机负载波动（本机当时有 chrome/微信/Steam++ 等重负载进程）。
2. 在服务端广播阶段加按消息类型的临时计数，量出多出的流量来自 `entity.snapshot`（14652 条 / 3.4MB）：「能看见任一怪物」的玩家多达 152 人，每 6 tick 一次性全发，叠加在既有 `move.snapshot` 广播上把广播阶段顶到 25ms。
3. 关掉实体快照广播做 A/B 对照，`tick_p99` 立刻回到 16.6ms——确认唯一压力源。

最终修复采用**轮转投递 + 单帧广播预算**（与既有 `move.snapshot` 的 `broadcast_cursor_` 同一思路）：

- 快照仍然只构造一条、只序列化一次；收件人是「能看见任一怪物」的玩家，按玩家 ID 排序后用游标轮转。
- 单帧投递量受硬上限 `kEntitySnapshotBudgetPerTick`（48 条）约束，超出部分顺延到后续 tick——宁可让个别玩家晚一点收到位置，也不能让单帧广播耗时越过 16.6ms 帧预算（那会拖累所有玩家的移动同步）。
- 投递条件是「有变化立即发（批次用满预算）；无变化也按批次间隔兜底发（批次按窗口算）」。兜底这一条是必须的：若只在怪物有变化时才发，怪物静止的窗口里观察者收不到任何刷新，游标空转前进导致有人被整个窗口跳过。
- 怪物攻击伤害同样按「本轮批次 ∩ 能看见这只怪物」投递（被打者本人必达），不再全体广播。

效果（15 秒 / 500 人）：`entity.snapshot` 14652 → 1657 条，`combat.damage` 9451 → 979 条，tick P99 回到 16.6ms，容量门禁恢复通过。

轮转投递的边界（如实记录）：观察者多于预算时，单个玩家最长要等 `kEntityRefreshWindowTicks`（120 tick / 2 秒）才轮到一次位置刷新。客户端靠位置插值（`render_x` 向 `target_x` 渐进逼近）补足中间过程，观感可接受；但若后续要把怪物位移做得更平滑（多段插值），需要把刷新窗口与预算一起重新标定。

### 9.2.1 快照节奏再优化（2026-12-12）

轮转投递解决了「单帧消息数」的问题，但**消息总量**仍然偏高：实体快照此前
无论有没有变化都按 6 tick（20Hz）推一次。这带来两个后果——

1. 怪物静止时推的是完全相同的内容，纯属浪费带宽；
2. 在本机沙箱注入 Winsock hook 的环境下，出站流量越大，连接被重置的概率越高
   （详见 `docs/CAPACITY.md` 第 3.2 节）。

四个针对性改动：

| 改动 | 说明 |
|---|---|
| 巡逻抖动修复 | 巡逻点重选从 `tick % 3` 改为 `patrol_pick_tick` 冷却（60 tick）。原写法在「AI 每 6 tick 推进一次」下**永远成立**，怪物走不到巡逻点而原地抖动，并让「实体有变化」恒为真 |
| 「变化」判定收窄 | `has_change` 只算 `any_moved`。怪物发动攻击并不改变它自己的位置与血量（变的是玩家血量，走 `combat.damage` 通道），原先把攻击算进「变化」会让战斗期间持续满速推快照 |
| 无变化时降频 | 观察者数 ≤ 单帧预算时，一次快照即可覆盖所有人，无变化就按刷新窗口（2 秒）兜底发一次——客户端手上的内容本来就是对的。观察者超过预算时仍按 6 tick 轮转，保证窗口内不饿死任何人 |
| 实体集合脏标记 | 击杀怪物 / 拾取掉落会改变快照的**内容集合**，但不体现在 AI 的移动标志里。新增 `entity_dirty` 标志：置位后强制立刻推一次快照，否则死掉的怪会在屏幕上残留最多 2 秒 |

效果：静止场景下实体快照频率由 20Hz 降至 0.5Hz；集成测试的出站消息数由
66 条降到与基线同量级，连接重置导致的偶发失败率回落到基线水平（1.7%）。

**遗留限制（如实记录）**：AI 状态机按 6 tick 推进一次（10Hz），而追击分支每次
推进移动 1 格，因此追击中的怪物位移速度约 10 格/秒，观感偏快。要修需要把 AI
推进与快照节奏解耦（AI 每帧推进、观察者列表按窗口缓存），属于后续优化项。

## 9.3 完整地图与服务端权威 A* 寻路

在 M5 玩法闭环之上补齐「地图 → 服务端寻路 → 协议 → 客户端绘制 → 可视化验收」整条链。

**地图模型**：`config/game/map.json` 定义 256×256 的权威地图，包含出生点 `(16,16)` 与一组有序矩形。地形编号 0=草地、1=道路、2=广场、3=水域、4=墙体、5=密林；矩形按声明顺序覆盖，后画的覆盖先画的，因此「河道上铺桥」只需在河矩形后再声明一段道路。水域/墙体/密林为阻挡地形。

**服务端寻路**：`WorldMap` 把矩形展开成一维地形单元并同步到共享 `NavGrid`（带版本号）；`Pathfinder` 用 8 方向 A*（octile 启发、禁止斜穿阻挡角），节点表改为稀疏 `unordered_map`——此前 dense 数组每次寻路分配约 850KB，500 人请求会造成严重分配抖动。`move.request` 先做越界/阻挡校验，再试直线快路径（`hasClearLine`），最后才调用 A*；超预算时降级为直线并通过指标记录。为避免单帧被寻路拖垮，设每帧总预算 2048 节点、单次上限 600，降级日志按 1/100 采样而指标完整计数。

**协议追加**：`map.snapshot`（登录后下发完整矩形表）与 `move.path`（entity_id/tick/xs/ys/degraded/status）均追加在 `MessageType` 枚举**末尾**，保持既有编号不变；黄金文件 `config/protocol/protocol_contract.txt` 与配置导出 `game_config.export.json`（表数 9→10）已同步重生成。

**移动推进**：`MovementSystem` 新增 `set_path(waypoints)`，单帧步预算可跨多个短 waypoint，避免密集路径一顿一顿；修复了「用到达容差当帧预算下限」导致 120tick/s 下角色完全不动的问题。客户端 `WorldState` 接收 `move.path` 后本地预测沿 waypoint 逐个推进（不是直线插值），服务端 `move.update` 只做偏差纠正、不覆盖本地最终目标，避免每帧把目标拉回当前位置造成原地踏步。

**可视化验收**：`game-map-path-visual` 用进程内 `GameServer` + 真实 TCP 客户端 + 帧驱动的本地预测 + SDL 离屏渲染，导出 8 张截图（`docs/screenshots/map_visual/`）与 `docs/screenshots/map_pathfinding.gif`。可见角色从出生点 `(16,16)` 出发，沿 31 个 waypoint 绕过砖墙缺口抵达墙后 `(40,16)`；点击墙体得到明确拒绝「目标不可达：越界或阻挡地形」。工具早期版本漏调 `WorldState::update()`，导致渲染坐标停在原地而权威坐标已到位——已修正为按墙钟时间 60Hz 分帧推进，与游戏主循环一致。

**出生点回归修复**：出生点从 `(0,0)` 移到地图内部 `(16,16)` 后，怪物生成锚点仍硬编码在 `(1,1)` 附近，导致玩家视野内看不到怪物、施法超范围（`test_game_server_integration` 失败）。已改为有地图时以权威出生点为基准生成（保持「首只怪在出生点对角 1 格」的相对布局），无地图时回退原逻辑，兼容领域夹具。

### 9.4 怪物 AI 追击与巡逻均接入权威 A*

**问题**：上一批落地玩家寻路后，怪物 Chase 与 Patrol 都是格点贪心（`step_toward`），遇到薄墙会直接穿过去——玩家绕墙时能甩掉本该被墙挡住的追击，巡逻目标落在墙后时也会直线穿墙，与权威地图矛盾。

**实现**：`advance_monster_ai` 末尾新增两个可选参数 `const Pathfinder*` 与 `MonsterPathMemory*`，Chase / Patrol / 脱战回家共用同一个 `follow_astar` 推进：
- 两者同时非空时沿 A* waypoint 逐格推进；目标漂移 ≥2 格、地图版本变化或路径耗尽才重规划。切换锁定目标、脱战、换巡逻点时清空路径记忆，避免复用过期路径。
- **巡逻选点过滤阻挡格**：有权威地图时巡逻点从 `home ± patrolRadius` 中只挑可通行格（最多 8 次尝试），全落在墙/水里则回退出生点——否则 A* 判 `InvalidTarget`，怪物会原地抖动。
- **脱战回家与巡逻合并为单一目标**：旧的 Idle/Patrol 分支会在同一 tick 先走巡逻再走回家（两步 + 两次 `moved`），两条路径互相踩踏；现按 `returning_home` 二选一，A* 路径全程一致。
- **刷怪落点螺旋搜索**：`seed_world` 生成点若落在阻挡地形，按曼哈顿半径 1..32 螺旋遍历最近可通行格（旧实现只沿对角线找，出生点被墙挡住在对角方向时永远找不到），确保 home 一定可通行。
- 不可达或超预算时本 tick 停下等待重规划，绝不沿直线穿墙。任一为空时退化为旧格点贪心，无地图的领域测试与夹具保持兼容。

应用层 `MonsterState` 持有 `path_memory` 并跨 tick 映射进/出；`GameplayTables` 增加 `pathfinder` 指针，由组合根注入与玩家共用的同一权威寻路器，保证「客户端画出来的墙」与「怪物绕行依据的墙」是同一份 NavGrid。重生时清空路径记忆。

**可视化验收**：`game-monster-astar-visual` 用进程内服务端 + 真实 TCP 双客户端 + SDL 离屏渲染导出 11 张截图与 `docs/screenshots/monster_astar.gif`。第一阶段牵引客户端分段牵引玩家（每段等怪物追到 1.5 格内避免脱战），怪物绕过砖墙缺口追到墙右侧 `(40,16)`；第二阶段牵引客户端**断线**（确定性触发脱战，不依赖速度差），观察者客户端登录待在出生点收快照，被追踪怪物转入 Idle/Patrol 后沿同一条 A* 路径绕过缺口回到墙左侧 home。全程逐帧判定怪物不进入阻挡格。领域测试另加 3 个巡逻用例：墙后巡逻点绕行、阻挡格选点过滤（24 个种子）、脱战回家绕墙。

## 10. 风险与开放问题

1. **背包详情表达**：`item.inventory_snapshot` 只有 `item_ids`，没有 template_id/star/refine。需要约定 `item_ids` 是实例 ID，并由客户端查询本地配置缓存，或扩展数组字段；本批先按「实例 ID + 本地配置表」实现。
2. **完整地图与寻路**：已落地 256×256 权威地图与服务端 A*（见 9.3），玩家点地寻路与怪物 AI 的追击、巡逻、脱战回家（见 9.4）均走权威路径，不再直线穿墙；刷怪落点经螺旋搜索保证可通行。战场地图与时间窗仍属后续内容。
3. **国战战场未落地**：UC-08/UC-09 需要战场地图、时间窗与目标点实体，属于 M2 前置依赖。
4. **私聊字段缺口**：见 7.1，本批不支持。
5. **性能影响**：新广播消息会叠加到 500 人同屏链路，必须在 M4 重跑容量门禁，不凭直觉扩容。M5 已按此要求实测并修复（见 9.2 的轮转投递与 9.2.1 的快照节奏优化）。
6. **本机环境注入缺陷**：WorkBuddy 沙箱注入的 `tsbx.dll` 会 hook Winsock，socket 密集时重置连接或终止进程，导致 chaos / 集成用例偶发失败。判定必须用基线 worktree 同机对照，详见 `docs/CAPACITY.md` 第 3.2.3 节。
6. **随机可复盘**：需要确定种子派生规则的日志格式，否则线上仍难定位「这一刀为什么暴击」。

## 11. 与其他文档的关系

- 协议字段以 `docs/PROTOCOL.md` 与 `config/protocol/protocol_contract.txt` 为准，本文档不复制完整 schema。
- 落库/迁移/备份策略以 `docs/OPERATIONS.md` 为准。
- 性能预算以 `docs/CAPACITY.md` 为准。
- 架构决策新增时写入 `docs/adr/`，不要只写本文档。
