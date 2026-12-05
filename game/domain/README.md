# 游戏领域模型（game/domain）

> 对应需求：`GAME_REQUIREMENTS.md`；技术方案：`GAME_TECH_PLAN.md` 第 4、6 节。
> 本层是游戏服务端与客户端共享的**纯逻辑**内核：不碰 IO、不碰时间、不碰随机源全局状态。

## 1. 分层与依赖方向

```
game/domain/          纯逻辑，禁止任何 IO 依赖（CI 强制）
game/infrastructure/  配置表加载、仓储实现（可依赖 framework）
game/application/     用例编排（下一步）
game/interfaces/      协议编解码与消息分发（下一步）
```

硬性约束（`tools/check_architecture.sh` 在 CI 强制）：

- `game/domain` 不得包含 `framework/net/`、`framework/sdk/`、`SDL.h`、`sqlite3.h`、
  `<fstream>`、`<windows.h>`、`<filesystem>`。
- 实际实现比门禁更严：`game/domain` **零 framework 依赖**，只依赖标准库与自身头文件。
  错误码用 `int` 枚举而非 `fw::ErrorCode`，让领域层完全自洽。

## 2. 模块清单

| 头文件 | 职责 | 对应需求 |
|--------|------|---------|
| `value_types.hpp` | 职业/国家/部位/品质/属性/技能/任务枚举与 ID | 3.1、3.4、3.5、3.6 |
| `constants.hpp` | 算法常量与配置缺省兜底（门禁豁免文件） | — |
| `enum_names.hpp` | 枚举 ↔ 字符串双向转换（配置表用字符串） | 4 |
| `rng.hpp` | 可注入随机源 + SplitMix64 确定性实现 | 2.5 |
| `attribute_set.hpp` | 十项属性容器、加减、比例缩放、战力评分 | 3.1 |
| `class_table.hpp` | 5 职业定义与按等级算属性 | 3.1 |
| `skill.hpp` | 技能定义、技能树、前置校验、被动加成 | 3.1、3.2 |
| `equipment.hpp` | 装备部位/品质/词条/升星/精炼/宝石槽/套装 | 3.4 |
| `combat.hpp` | 伤害公式、命中闪避、暴击、范围伤害、治疗 | 3.2 |
| `progression.hpp` | 经验曲线、连升升级、属性点分配与自动加点 | 3.1 |
| `quest.hpp` | 任务目标追踪与接取/推进/提交状态机 | 3.5 |
| `nation_war.hpp` | 国战积分、占领归属、官职、结算、阶段推进 | 3.6 |
| `aoi.hpp` | AOI 格子索引、范围/圆形查询 | 3.3 |
| `pathfinding.hpp` | 服务端权威 A*、路径缓存、预算降级 | 3.3、方案决策 5 |

## 3. 关键设计决策

### 3.1 随机必须注入

所有随机（伤害浮动、暴击、命中、升星、词条 roll）都通过 `Rng&` 参数传入，
领域层不持有全局随机源。原因：

- 单测必须**确定性**：同一 seed 必得同一序列，断言才能写死期望值。
- 线上必须**可复盘**：掉落与战斗可按种子回放，定位「这一刀为什么暴击」。

`DeterministicRng`（SplitMix64）放在领域层，因为它无 IO 且是纯函数式的状态推进。

### 3.2 整数运算，千分比表达比例

攻击、防御、伤害、暴击率全部用整数，比例统一用**千分比**（`kPerMille = 1000` 表示 100%）。
好处：服务端与客户端逐位一致、无浮点累积误差、跨平台无差异。

### 3.3 伤害公式严格对齐需求

```
基础伤害 = (攻击力 - 防御力) × 技能系数 × 等级修正
最终伤害 = 基础伤害 × 随机浮动[minVariance, maxVariance]
暴击     = 独立判定，命中则 × 暴击倍率
```

- **防御有上限**：最多抵消攻击力的 `maxDefenseReduction`（默认 80%）。
  堆防不会造成零伤害的负反馈，但防御仍有明确价值。
- **浮动区间收窄**：默认 [900, 1100] 即 ±10%，保证「爽感」同时保留随机性。
- **暴击独立判定**：不与浮动耦合，便于单独调参与测试。

### 3.4 升星失败不掉星

需求 3.4 明确要求。`upgradeStar` 在失败时返回 `false` 但**不修改星级**，
材料与银两照常消耗（`silverCost`/`materialCost` 出参告知调用方实际扣多少）。

高星差距明显靠**乘算**实现：星级倍率表（1 星 100% → 15 星 480%）作用于基础属性，
而非加算，因此 15 星装备属性是 1 星的 4.8 倍。

### 3.5 数值全部配置化

- **平衡性数值**（伤害系数、升星消耗、经验曲线、官职门槛）→ `config/game/*.json`，
  服务端与客户端读同一份导出结果，可热更。
- **算法常量**（千分比基准、哈希乘数、随机算法魔数）→ `game/domain/include/game/domain/constants.hpp`，
  它们不是可调参数，改动会改变算法语义而非平衡性。

`tools/check_hardcoded_numbers.sh` 在 CI 强制：除 `constants.hpp` 外，
`game/` 下的代码里不得出现两位以上的裸数字字面量。

### 3.6 配置加载失败即启动失败

`game/infrastructure/config_loader.cpp` 对每个必需字段做存在性与类型校验，
缺字段、类型错误、引用悬空（前置技能不存在、套装不存在、rankCosts 数量不匹配）一律返回
`fw::ErrorCode::ProtocolError`，**不降级、不兜底**。生产级契约：不带病运行。

### 3.7 AOI 查询复杂度与总实体数无关

`AoiGrid` 用「格子索引 → 实体列表」+「实体 ID → 位置」双向索引：

- 插入/移动/移除：O(1)。
- 范围查询：O(范围内格子数)，与地图总实体数无关。
- 圆形查询：先用格子外接方框粗筛，再按距离精筛（两级过滤，避免误广播）。

500 人同屏（方案硬指标）依赖这个结构：广播成本只与视野内实体数量相关。

### 3.8 A* 有预算与降级，不是「算到算出为止」

`Pathfinder::findPath` 受 `maxExpandedNodes` 限制。超出预算时返回
`PathStatus::BudgetExceeded` 且 `degraded = true`，若起终点之间有直线通路则返回直线两点。
调用方据此记录指标并降级，**不阻塞逻辑帧**（逻辑帧 60 tick/s 不能被寻路拖住）。

路径缓存以 `(起点, 终点, 地图版本)` 为键。地图阻挡变化时 `NavGrid::bumpVersion()`
递增版本号，旧缓存自动失效——运行时开门、攻城破坏地形都靠这个保证正确性。

`NavGrid` 以 `shared_ptr` 共享：阻挡在运行时会变，拷贝副本会导致寻路用到过期地图。

## 4. 测试

`tests/test_game_*.cpp`，共 106 项领域测试：

| 文件 | 覆盖 |
|------|------|
| `test_game_domain.cpp` | 随机源确定性、属性运算、职业成长、伤害公式、命中/暴击统计、升级加点、技能树、装备升星与套装 |
| `test_game_war_quest.cpp` | 任务状态机全路径、国战积分/占领转移/官职/结算/阶段推进 |
| `test_game_config.cpp` | 真实配置文件加载、缺字段拒绝、悬空引用拒绝、引用完整性校验 |
| `test_game_aoi_path.cpp` | AOI 格子映射/跨格移动/范围与圆形查询、A* 绕障/切角禁止/缓存失效/预算降级 |

运行：

```bash
cmake --build build/gui-check --target unit_tests
./build/gui-check/bin/unit_tests.exe --stdio-helper=./build/gui-check/bin/stdio_rpc_helper.exe
```

## 5. 尚未实现（下一步）

- `game/application`：登录、移动、施法、拾取、任务提交等用例编排。
- `game/interfaces`：协议编解码、消息分发、输入校验、速率限制。
- SQLite 仓储（`PlayerRepository` + `SqlitePlayerRepository`）。
- AOI 广播管线与消息合并、逻辑帧循环。
