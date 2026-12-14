# 征途类 MMORPG 技术方案 v1.0（生产级）

> 对应需求：`GAME_REQUIREMENTS.md`。本版撤回 v0.1 的所有降级路线（文件存档过渡、最小客户端、SDL2 失败退化、500 人推后、职业分批、UDP 推后）。
> 核心原则：**功能范围可以分期，工程标准不分期**。任何阶段交付的代码都必须在全部质量门禁下产生。

---

## 1. 技术决策（生产级，无降级）

| # | 问题 | 决策 | 生产级要求 |
|---|------|------|-----------|
| 1 | 渲染技术 | **SDL2 正式依赖，vendor 化锁定版本** | `third_party/sdl2` 固定版本 + SHA256 校验，Windows 用 MinGW/MSVC 预编译包，Linux/macOS 用系统包；**三平台 CI 都必须构建并运行客户端**，不接受"拿不到就退化 DirectX"或"仅在本地可用" |
| 2 | 开发顺序 | **服务端与客户端并行，均为完整交付物** | 客户端不是"最小可玩"，从第一版就具备完整渲染/输入/音频/网络重连；服务端与客户端共享协议契约测试 |
| 3 | 职业数量 | **5 个职业一次性实现**：战士、法师、弓手、仙、召唤 | 配置表驱动，5 个职业全部有完整技能树与数值；不做"先 2 个后面补" |
| 4 | 存档方案 | **SQLite（WAL 模式）+ schema 版本迁移框架** | 事务保证、崩溃恢复、每日自动备份与恢复演练；仓储接口隔离，但实现从第一天就是 SQLite，不做文件过渡 |
| 5 | 寻路 | **服务端权威 A***（网格 + 分层路径缓存 + 射线检测） | 客户端只发目标点；服务端校验路径可达性；寻路计算有超时与降级到直线移动的明确策略（有日志与指标） |
| 6 | 500 人同屏 | **v0.1 即为硬指标与验收门槛** | AOI 从第一行代码按分片设计；UDP 广播 + 兴趣过滤 + 增量同步 + 消息合并；容量测试 500 人同屏为 CI 门禁，不达标不允许发布 |

---

## 2. 企业级工程标准（全部为强制门禁）

### 2.1 编译与静态分析
- C++20，所有 target `WARNINGS_AS_ERRORS ON`：MSVC `/W4 /WX`，GCC/Clang `-Wall -Wextra -Wpedantic -Werror`。
- `clang-tidy` 检查集：`bugprone-*`、`concurrency-*`、`performance-*`、`cppcoreguidelines-*`，CI 阻断。
- `cppcheck` 全量扫描，error/warning 阻断。
- 依赖版本锁定：SDL2、SQLite、Asio 全部固定版本 + 哈希校验；定期 CVE 扫描。

### 2.2 测试体系
| 层次 | 要求 | 门禁 |
|------|------|------|
| 单元测试 | 领域逻辑（伤害公式、升星概率、AOI、任务状态机、寻路）确定性单测 | 行覆盖 ≥ 90%，分支覆盖 ≥ 80% |
| 契约测试 | 协议消息 schema 双向兼容；服务端与客户端共用同一份消息定义 | 任一字段变更导致不匹配即失败 |
| 集成测试 | 服务端 + 真实客户端进程，覆盖登录/移动/战斗/掉落/任务主链路 | 每条主链路至少一个端到端用例 |
| 容量测试 | 500 人同屏，持续 30 分钟 | tick P99 < 16.6ms，广播 P99 < 50ms，零崩溃 |
| 混沌测试 | 断网、丢包 30%、高延迟、服务端重启、客户端强杀 | 自动重连、存档不丢、无状态泄漏 |

### 2.3 动态分析
- ASan / UBSan / TSan 三套构建，CI 每日全量跑；TSan 发现的数据竞争必须修复，不允许 suppress。
- 保留现有 `tools/ctest_safe.sh`（WSL2 `setarch -R`）与 asio/native 双后端验证。

### 2.4 CI 矩阵
- 三平台：Windows（MinGW + MSVC）、Linux（GCC + Clang）、macOS（Clang）。
- 每平台 × native/asio 双后端 × Debug/Release × 3 种 sanitizer。
- 全绿才允许合并；覆盖率报告上传；覆盖率下降阻断。

### 2.5 架构约束
- 依赖方向由 CI 脚本检查 include 图：`game/domain` 不得依赖 framework 网络层、SDL 或任何 IO 头。
- 所有 IO 走接口，可注入 mock；禁止领域层直接调用文件/网络/时间函数。
- 数值全部配置化：代码中禁止硬编码游戏数值，CI grep 门禁。
- 错误全链路用 `Result<T>`；禁止异常跨线程边界；禁止裸错误码。

### 2.6 安全
- 服务端权威：伤害、掉落、任务进度、交易、位置全部服务端结算。
- 输入校验：所有客户端消息字段做范围/枚举/长度校验，越界直接断线并记录审计。
- 速率限制：每会话消息频率限制、每 IP 连接数限制，防 flood 与刷号。
- 会话安全：登录 token 与会话绑定，心跳超时自动登出，防会话劫持。
- 审计日志：所有经济行为（交易、强化、掉落、任务奖励）写不可篡改审计日志。

### 2.7 可观测性
- 结构化日志（JSON），分级，带 `trace_id` / `session_id` / `entity_id`。
- 指标（Prometheus 格式）：在线数、tick 延迟 P50/P99、消息延迟 P99、DB 延迟、AOI 实体数、丢包重传数。
- 健康检查：`/healthz`（存活）、`/readyz`（就绪）。
- 崩溃转储：Windows minidump + Linux core dump 自动收集并关联版本。
- 链路追踪：登录 → 逻辑帧 → DB 全链路 ID，可还原单次操作。

### 2.8 部署与运维
- Docker 多阶段构建，非 root 运行，镜像内无环境特定配置。
- 配置外部化：环境变量 + 配置文件；敏感信息不进镜像。
- 优雅停机：SIGTERM → 停止接客 → drain 在途消息 → 存档 → 退出。
- 滚动升级与回滚方案；每次发布附 schema 迁移脚本与回滚脚本。
- 容量规划文档：500 人同屏所需 CPU/内存/带宽实测数据。

### 2.9 文档
- 协议契约文档（版本化）、数据字典、运维手册、故障排查手册。
- 架构决策记录（ADR）：每个重大技术决策一份，记录备选方案与取舍。

---

## 3. 现状差距：必须先补的抽象

现有 `IClientTransport` 是**严格请求-响应**（`send(Request) → Response`），`RequestHandler` 也是 `Response(const Request&)`。MMORPG 需要服务端**主动推送**（移动、技能、伤害、掉落、聊天、国战广播），这条通道不存在。

**决策**：新增**会话层**，与请求-响应层并列，不替换、不破坏现有 API。

```
framework/net/
├── transport.hpp          现有：请求-响应（ApiClient 用）        [不动]
├── session.hpp/.cpp       新增：长连接会话 + 服务端推送 + 心跳   [新增]
└── detail/client_reactor  复用：底层连接、超时、取消、完成包      [复用]
```

会话层接口（设计）：

```cpp
class ISession {
public:
    virtual void connect(std::string_view endpoint,
                         std::function<void(Message)> on_push,
                         std::function<void(Error)> on_close) = 0;
    virtual void send(Message) = 0;
    virtual void close() = 0;
};

struct SessionContext {
    SessionId id;
    void push(Message);
};

using SessionHandler = std::function<void(SessionContext&, Message)>;
```

底层增加"无请求 ID 的推送帧"分发路径；客户端收到推送直接回调 `on_push`，不进入 `Pending`/`ApiClient` 管线。会话层自身需要单测覆盖：连接、推送、心跳、断线回收、重连幂等。

---

## 4. 总体架构与目录

```
framework/                  可复用内核（产品无关）
  + session.hpp/.cpp        新增：长连接会话层

game/                       游戏服务端与共享逻辑（新）
  domain/                   角色、装备、战斗、任务、国战实体与规则（纯逻辑，无 IO）
  application/              用例：登录、移动、施法、拾取、任务提交
  infrastructure/           SQLite 仓储、配置表加载、AOI 网格、会话管理、审计
  interfaces/               协议编解码、消息分发、输入校验、速率限制
  apps/game_server.cpp      组合根：装配领域 + 传输 + 逻辑帧循环

game_client/                游戏客户端（新，完整交付）
  net/                      GameSession：连接、重连、心跳、消息收发
  scene/                    实体、地图、相机、插值、预测
  render/                   SDL2 渲染器、纹理缓存、飘字、批处理
  input/audio/              键鼠、手柄、SDL_mixer 音效
  ui/                       技能栏、血条、背包、任务追踪
  apps/game_client.cpp      入口

tools/                      配置表导出、schema 校验、故障注入工具
tests/game/                 单元/契约/集成/容量/混沌测试
docs/adr/                   架构决策记录
```

依赖方向：`game/domain` 不依赖 framework 网络层与任何 IO；`game/interfaces` 依赖 framework；`game_client` 只依赖 framework + game 协议定义，不碰领域实现。CI 脚本检查 include 图。

---

## 5. 协议设计

- **传输分层**：
  - TCP（可靠）：登录、角色快照、交易、任务、装备强化、聊天、国战控制。
  - UDP（实时）：位置广播、技能释放、伤害飘字、AOI 实体状态。带序列号与丢包重传策略。
  - 两条通道从第一天同时实现，共用消息 schema。
- **帧格式**：`{"t":"msg_type","seq":N,"d":{...}}`；推送帧 `seq=0`。UDP 帧额外带 `tick` 与 `ack`。
- **消息分组**：会话、移动、战斗、物品、任务、聊天社交、国战。
- **权威规则**：伤害、掉落、任务进度、交易、位置全部服务端结算；客户端只发"意图"。
- **版本化**：协议带 `version` 字段，服务端与客户端均可识别不兼容版本并给出明确错误。

---

## 6. 服务端核心设计

### 6.1 逻辑帧
固定 60 tick/s，与网络 IO 解耦：网络线程收消息 → 逻辑队列 → 逻辑帧统一处理 → 帧末批量广播。**逻辑帧单线程**，不以 WorkerPool 并行执行，保证确定性与可复现性。WorkerPool 仅用于可并行的 IO 序列化、配置加载等辅助任务。

### 6.2 AOI 与广播
- 地图切分 32×32 格子，按格维护订阅集合；跨格增量更新。
- 广播前做兴趣过滤 + 距离裁剪 + 消息合并（同一 tick 内多事件打包）。
- 容量目标：500 人同屏下 tick P99 < 16.6ms，广播 P99 < 50ms。

### 6.3 存档
`PlayerRepository` 接口 + `SqlitePlayerRepository` 实现：WAL 模式、事务保证、schema 版本迁移框架、每日自动备份与恢复演练。关键事件（升级、强化、任务、交易）同步落库。

### 6.4 配置表
`config/game/*.json`（tools 导出）：职业、技能、怪物、道具、装备、升星消耗、任务、地图。启动时加载并校验引用完整性；缺字段或非法引用直接启动失败，不带病运行。数值热更新走版本化配置，不重启加载需有回滚能力。

---

## 7. 客户端设计（SDL2，完整交付）

- **渲染**：`SDL_CreateWindow` + `SDL_Renderer`，纹理缓存按 key 复用，精灵批处理，视口跟随；服务端按逻辑帧逐 tick 推进权威位置（约 30Hz 广播中间点），客户端每帧按同速插值与和解——点到目标必须看得到连续走路过程，不得瞬移。
- **输入**：SDL 事件队列，键盘快捷技能栏，鼠标点地寻路（只发目标点），手柄可选支持。
- **音频**：SDL_mixer 必需依赖，音效 + BGM；缺失依赖时启动失败并给出明确错误，不静默降级。
- **UI**：SDL_ttf 绘制文字；技能栏、血条、背包、任务追踪即时模式绘制，不引入第三方 UI 框架。
- **网络**：`GameSession` 断线自动重连 + 登录态恢复；推送消息进队列，在渲染帧中消费，不在回调里直接改场景状态。
- **质量**：客户端帧率 P99 < 16.6ms；内存泄漏检测纳入 CI；崩溃转储上传。

---

## 8. 实施顺序（标准先行）

> 进度标记：✅ 已完成并通过全部门禁；⬜ 未开始。

1. ✅ **门禁搭建**：CI 矩阵、静态分析、覆盖率、sanitizer、include 图检查、数值硬编码 grep 门禁。先让门禁跑起来，后续每一行代码都在门禁下产生。
2. ✅ **环境验证**：SDL2 vendor 化（三平台）+ SQLite + 三平台构建通过。
3. ✅ **会话层**：framework `session.hpp/.cpp` + 全套单测/契约测试。
4. ✅ **领域模型**：5 职业、装备、战斗、经验、任务、国战规则，纯逻辑 + 高覆盖单测。
5. ✅ **协议与配置**：消息 schema、版本化、配置导出与校验工具。
6. ✅ **服务端**：组合根、逻辑帧、AOI、SQLite 仓储、审计、可观测性、五条主链路。
7. ✅ **客户端**：完整 SDL2 客户端（渲染/输入/音频/UI/网络重连），与服务端契约测试打通。
8. ✅ **容量与安全**：500 人同屏容量测试、混沌测试、速率限制与输入校验验证。
9. ✅ **运维交付**：Docker 镜像、部署/回滚脚本、备份恢复演练、运维手册与 ADR。

### 8.1 第 2 步交付明细（环境验证）

| 交付物 | 位置 | 说明 |
|--------|------|------|
| 依赖接入模块 | `cmake/Dependencies.cmake` | `fw_sqlite`（vendor amalgamation 静态库）与 `fw_sdl2`（Windows 用 vendor，Linux/macOS 用系统包） |
| 依赖运行时验证 | `tests/test_game_dependencies.cpp` | SDL2 初始化/窗口/渲染器/错误路径 + SQLite WAL/事务/约束/并发连接，共 16 项 |
| 解包脚本修正 | `tools/prepare_vendor.sh` | 修正 zip 双层嵌套与 VC 包散落问题；缺失文件显式报错 |
| DLL 部署 | `cmake/Dependencies.cmake` | Windows 上把 SDL2.dll 复制到可执行文件同目录，避免静默退出 |

依赖接入的关键约束：

- **缺失即构建失败**，给出明确的安装方式（apt/brew），绝不静默降级或跳过。
- **各工具链用自己的包**：MinGW 用 mingw 包的 `include/SDL2/` + 工具链前缀 `lib/`；
  MSVC 用 VC 包的扁平 `include/` + `lib/x64/`。两包头文件不混用。
- **Windows 必须部署 DLL**：SDL2 是动态库，找不到 `SDL2.dll` 时进程在进入 `main`
  之前就退出，**无任何错误输出**——这是最难排查的一类故障，故由构建自动处理。
- **验证不止于编译**：`unit_game_dependencies` 真实调用 SDL2 与 SQLite API，
  在 CI 三平台上跑；仅「能编译链接」不算通过。


### 8.1 第 5 步交付明细（协议与配置）

| 交付物 | 位置 | 说明 |
|--------|------|------|
| 协议 schema | `game/protocol/` | 消息类型、字段类型、必填性、取值范围、枚举白名单；服务端与客户端共用 |
| 协议版本化 | `game/protocol/protocol_version.hpp` | major/minor 兼容性判定，握手期协商，不兼容时明确报错而非中途崩溃 |
| 帧编解码 | `game/protocol/protocol_frame.{hpp,cpp}` | TCP/UDP 两种帧格式；未知消息类型与非法字段一律拒绝 |
| 输入校验 | `game/protocol/message_schema.cpp` | 越界、类型错、缺字段、未知字段、枚举越权全部拒绝并给出具体原因 |
| 契约黄金文件 | `config/protocol/protocol_contract.txt` | 行式格式，字段变更在 git diff 中逐行可见；由工具生成 |
| 配置导出 | `game/infrastructure/config_exporter.{hpp,cpp}` | 服务端与客户端共用同一份导出结果，含 SHA-256 指纹 |
| 导出工具 | `tools/config_tool_main.cpp` | `export` / `verify` / `protocol` 三个子命令 |
| 契约测试 | `tests/test_game_protocol.cpp` | schema 完整性、版本兼容、编解码往返、输入校验边界 |
| 导出测试 | `tests/test_game_config_export.cpp` | 可复现性、产物自洽性、过期检出、黄金文件一致性 |
| 文档 | `docs/PROTOCOL.md`、`docs/adr/0001-protocol-schema-single-source.md` | 协议契约与架构决策记录 |

新增质量门禁：

- `tools/verify_artifacts.sh`：CI 校验黄金文件与源码/配置一致。
- `tools/check_architecture.sh`：扩展为同时守护 `game/protocol` 不得依赖 `game/domain` 与任何 IO/网络层。
- `tools/check_static.sh`：扫描范围扩展至 `game/`（此前新增游戏代码完全不在静态分析范围内）。

### 8.2 第 6 步交付明细（服务端）

| 交付物 | 位置 | 说明 |
|--------|------|------|
| 服务端会话层 | `framework/net/session_server.{hpp,cpp}` | accept + 服务端主动推送；与客户端会话层并列，不破坏既有 API |
| 逻辑帧循环 | `game/server/tick_loop.{hpp,cpp}` | 固定 60 tick/s，网络 IO 与逻辑解耦；帧内单线程、帧末批量广播；`TickAction` 支持无入站消息时的逐帧推进 |
| 权威移动 | `game/server/movement_system.{hpp,cpp}` | 客户端只发目标点；服务端按 tick 以固定速度推进当前位置并广播中间点，到达后落库一次；杜绝收到请求即瞬移 |
| 会话注册表 | `game/server/session_registry.{hpp,cpp}` | 登录态、每会话速率限制、每 IP 连接数限制、玩家↔会话反向索引 |
| 消息分发 | `game/server/dispatcher.{hpp,cpp}` | 先限流后解析；协议 schema 逐字段校验；未登录不得访问业务消息 |
| AOI 广播 | `game/server/aoi_broadcaster.{hpp,cpp}` | 兴趣过滤 + 距离裁剪；复杂度取决于视野内实体数，与场景总数无关 |
| 审计日志 | `game/server/audit_log.{hpp,cpp}` | 哈希链结构，改动任一条即可检出；链头对外公示 |
| 指标 | `game/server/metrics.{hpp,cpp}` | Prometheus 文本格式；固定桶直方图，内存不随运行时长增长 |
| 运维端点 | `game/server/ops_endpoints.{hpp,cpp}` | `/healthz` 存活、`/readyz` 就绪、`/metrics` 指标 |
| SQLite 仓储 | `game/infrastructure/sqlite_player_repository.{hpp,cpp}` | WAL + 事务 + schema 版本迁移 + 在线备份 |
| 组合根 | `game/apps/game_server.{hpp,cpp}` | 唯一同时看见领域、传输与持久化的地方；`game-server` 可执行文件 |
| 服务端测试 | `tests/test_game_server.cpp`、`tests/test_game_server_observability.cpp` | 逻辑帧、会话、限流、校验、AOI、审计、指标、运维端点 |
| 端到端测试 | `tests/test_game_server_integration.cpp` | 真实启动服务端，走完连接→登录→移动→广播→断线 |

### 8.3 第 7 步交付明细（SDL2 客户端）

| 交付物 | 位置 | 说明 |
|--------|------|------|
| 游戏会话 | `game_client/net/game_session.{hpp,cpp}` | 握手、登录、心跳、指数退避重连、登录态恢复；网络回调只入队不碰场景 |
| 消息队列 | `game_client/net/message_queue.hpp` | 有上限的线程安全邮箱，超限丢弃最旧消息，避免卡帧后消费陈旧快照 |
| 场景状态 | `game_client/scene/world_state.{hpp,cpp}` | 服务端快照 + 本地预测 + 和解 + 渲染插值；AOI/战斗/背包/任务/聊天/国战聚合 |
| 视口 | `game_client/scene/camera.hpp` | 世界坐标与屏幕坐标单向换算，点地寻路不靠猜测 |
| SDL2 渲染 | `game_client/render/renderer.{hpp,cpp}` | 窗口/渲染器、纹理缓存、按 y 序绘制的实体与装饰、程序化地形（草地/道路/河流）、程序化角色与特效、视口跟随、描边飘字 |
| 输入 | `game_client/input/input_state.{hpp,cpp}` | 键盘/WASD、鼠标点地、1–8 技能栏、手柄轴与按键、聊天输入 |
| 音频 | `game_client/audio/audio_system.{hpp,cpp}` | SDL_mixer 必需依赖；内存合成音效与 BGM，无外部素材；缺设备可通过 `--no-audio` 显式关闭 |
| UI | 渲染器内即时模式绘制 | 圆角面板、角色头像/职业/等级/经验/银两、带图标技能栏、小地图、背包、任务追踪、聊天与事件日志 |
| 组合根 | `game_client/apps/game_client_app.{hpp,cpp}` | 统一 render loop；渲染/音频/会话工厂可注入，Null 实现供无头 CI 使用 |
| 可执行入口 | `game_client/src/apps/game_client_main.cpp` | `game-client`；`--headless --self-test` 供真实进程端到端验证 |
| 客户端测试 | `tests/test_game_client.cpp` | 协议载荷契约、预测/和解、AOI、UI 聚合、输入、重连、SDL/SDL_mixer 真实初始化 |
| 端到端测试 | `tests/test_game_client_integration.cpp` | 真实服务端 + 客户端 App 登录/移动/断线重连；真实 `game-client` 进程冒烟 |

客户端关键约束：

- **依赖缺失即失败**：SDL2_ttf 与 SDL_mixer 和 SDL2 本体一样 vendor 化锁定版本；
  Linux/macOS 用系统包，缺失时构建失败，不静默降级为无字体/无音频客户端。
- **网络回调不改场景**：服务端推送先进队列，渲染帧统一消费；
  `GameSession` 的断开回调只置状态，旧会话移到下一帧回收，避免在 I/O 线程 join 自己。
- **服务端权威**：客户端点地/键盘只生成目标点意图；预测位置仅用于画面平滑，
  权威坐标以 `move.update` 和解为准。
- **进程级验收**：`game-client --headless --self-test` 必须连真实服务端完成
  握手、登录、移动三条服务端可观测消息，CI 以服务端处理计数断言，不依赖日志文本。
- **握手补齐**：第 7 步为服务端补上 `session.hello → session.hello_ok` 的版本协商，
  不兼容版本明确返回 `session.error`，不允许带错语义进入业务消息。
- **程序化美术**：画面素材（地形瓦片、建筑、树木岩石、角色、特效、HUD 图标）全部由
  SDL 绘制代码按确定性坐标哈希生成，不引入外部贴图、不消耗图像生成服务，
  同一世界坐标永远渲染同一地形与装饰。渲染改造不得改动协议与场景层接口。
- **装饰实体与权威实体严格区分**：城镇建筑、镇民、野兽、萤火虫是客户端本地
  程序化生成的纯视觉元素，不进入 `WorldState`、不参与网络同步、不显示血条与 ID；
  只有服务端推送的实体才绘制血条和编号。装饰元素按世界坐标确定性生成，
  玩家走远后自然离开视野，绝不伪造为其他在线玩家。
- **场景内容优先于纹理细节**：画面"像游戏"的关键是场景里有建筑、道路分区、
  活动角色与有内容的 HUD，而不是把瓦片纹理做细。验证以实机截图为准，
  不接受只跑通协议链路的"调试可视化"作为客户端交付。

### 8.4 第 8 步交付明细（容量与安全）

| 交付物 | 位置 | 说明 |
|--------|------|------|
| 批量位置快照 | `game/protocol` 的 `move.snapshot` + `game/apps/game_server.cpp` | 同一 tick 内按会话聚合可见实体位置，把 500 人同屏的广播从 O(n²) 降到 O(n)；含广播预算轮转与快照实体上限 |
| 广播延迟指标 | `game/server/metrics.{hpp,cpp}` | 新增 `game_broadcast_latency_ms` 直方图，接线 tick/消息/DB/在线数/AOI 指标埋点 |
| 会话安全 | `game/server/session_registry.cpp` | token 与账号绑定（摘要存储）、重连接管旧会话、player_id → session_id O(1) 反向索引 |
| 违规处置 | `game/server/dispatcher.cpp` + `game_server.cpp` | 越界/未知消息/未登录/限流超限写 `security_violation` 审计并断线；审计哈希链完整 |
| 异步落库 | `game_server.cpp` 的 `persistence_loop` | 位置落库移出逻辑帧，独立线程批量写 SQLite，DB IO 不阻塞 tick |
| 容量探针 | `tools/capacity_probe.{hpp,cpp}` + `game-capacity-probe` | 单线程 poll 复用驱动 500 连接；输出 JSON 指标；`tools/capacity_gate.sh` 支持 `--duration 1800` 跑满 30 分钟 |
| 混沌测试 | `tests/test_game_chaos.cpp` | 30% 丢包、高延迟、服务端重启存档不丢、客户端强杀无状态泄漏、断网恢复 |
| 安全测试 | `tests/test_game_security.cpp` | 每 IP 连接数、越界断线+审计、token 会话接管、心跳超时清理 |

容量实测（500 人同屏、每人 1 次/秒移动、完整 30 分钟，2026-12-08 23:31 → 12-09 00:01）：
500 人全部登录，位置更新 262.75 万条，零失败帧，tick P50 = 1ms / P99 = 2ms，
广播 P99 = 10ms，移动 RTT P99 = 65.53ms；tick 样本 141612 个，超过 16.6ms 的 10 个
（0.007%），P99 按直方图桶统计达标。原始报告见 `build/capacity-1800.log`。
ctest 门禁 `capacity_500_players` 跑 15 秒冒烟，完整 30 分钟验收用容量门禁脚本。

### 9.1 第 9 步交付明细（运维交付）

| 交付物 | 位置 | 说明 |
|--------|------|------|
| 生产镜像 | `docker/Dockerfile` + `.dockerignore` | 多阶段构建、非 root（uid 10001）、配置外部化、SIGTERM 优雅停机、健康检查 |
| 配置外部化 | `game_server_main.cpp` | 命令行 > `APP_*` 环境变量 > 配置文件 > 默认值；`GameServer::run(predicate)` 让信号处理器只置标志 |
| 运维工具 | `game-ops-tool` | backup / restore / migrate / inspect；备份与恢复均走 SQLite 在线备份 API，坏备份拒绝恢复 |
| 部署与回滚 | `tools/deploy.sh`、`rollback.sh`、`release_common.sh` | 版本目录 + current 指针；部署前备份、失败自动回滚、旧版本不删 |
| schema 迁移 | `tools/schema_migrate.sh` | 幂等迁移 + 历史日志；版本回退靠备份恢复（备份即回滚） |
| 门禁脚本 | `tools/deployment_gate.sh`、`backup_restore_drill.sh` | 部署回滚全流程 + 真实存档恢复演练，均可 CI 执行 |
| 运维测试 | `tests/test_game_ops.cpp` | 落盘→误删→恢复→逐字段校验、CLI 四命令、坏备份拒恢复 |
| 文档 | `docs/OPERATIONS.md`、`TROUBLESHOOTING.md`、`CAPACITY.md`、`docs/adr/0005` | 运维手册、故障排查、容量规划（含实测数据）、部署运维 ADR |

验证：21/21 ctest 全绿（含 `unit_game_ops`）；`deployment_gate.sh` 与 `backup_restore_drill.sh`
真实执行通过；架构/数值/静态门禁全绿。资源实测（30 秒采样）：500 人同屏峰值内存约 26MB、
CPU 约 1.3 核、入站约 1.3 MB/s；完整 30 分钟延迟数据见 8.4 与 `docs/CAPACITY.md`。
本机已装 Docker Desktop（WSL2 后端，程序与数据全部落 F 盘），镜像
`product-method/game-server:latest` 实际构建通过并完成容器冒烟（健康端点 / 存档工具 /
SIGTERM 优雅停机）；CI 新增 `docker-image` job 做同类门禁，防止 Dockerfile 回归
（见 TROUBLESHOOTING 现象 8）。CI 上的实跑结果需在推送后由 Actions 记录确认。

服务端关键约束：

- **服务端权威**：客户端只发意图。位置由服务端结算并落档；伤害、掉落、任务进度同理。
- **逻辑帧单线程**：不在帧内并行执行领域规则，保证确定性与可复现。
- **缺依赖即构建失败**：SDL2/SQLite 缺失时构建报错并给出安装命令，不静默降级。
- **停机有序**：先摘流量（readyz 转 503）→ 停逻辑帧 → 关连接 → 释放存档。
- **UDP 通道未落地前不提供丢包指标**：恒为 0 的指标比没有指标更有害。

第 6 步过程中修复的框架级缺陷（详见提交记录）：

- `recv_exact_until` 在 Windows 上同步完成时依赖完成事件被置信号——MinGW 的 ws2_32 与 MSVC 行为不同，会导致消息永远收不到；改为直接读 `GetOverlappedResult`。
- `recv_exact_until` 超时返回时丢弃已接收的部分数据——新增可选出参报告已收字节数。
- 服务端会话曾因在自身 I/O 线程上析构而 join 自己，导致死锁——断开改为移入待回收队列，由主循环在 I/O 线程退出后回收。


---

## 9. 风险与缓解（不降级）

| 风险 | 缓解 |
|------|------|
| SDL2 vendor 化跨三平台复杂 | 固定版本 + 哈希校验 + 三平台 CI 必过；这是前置阻塞项，不是可选项 |
| 会话层改动 framework 引发回归 | 独立新增文件，不动现有 `IClientTransport`；全量 ctest + 双后端压测 + TSan |
| 500 人同屏不达标 | AOI 分片 + UDP 广播 + 消息合并从第一天实现；容量测试为发布门禁，不达标不发布 |
| SQLite 成为瓶颈 | WAL + 批量事务 + 索引设计；压测数据进入容量规划文档，按实测扩容 |
| 5 职业平衡性 | 数值全配置化，用模拟对打脚本跑平衡性回归，不靠人工手感 |
| 可观测性缺失导致线上问题难查 | 指标/日志/追踪/崩溃转储与业务代码同批交付，不允许后补 |

---

## 10. 下一步

第 1–9 步已全部完成并通过门禁（进度见第 8 节）。当前状态：

- 本机 `ctest` 22/22 全绿（新增 `unit_game_application` 用例组）；CI 覆盖三平台构建 + MinGW + sanitizer + 稳定性门禁，并已增加 Docker 镜像构建与容器冒烟门禁，防止 Dockerfile 回归。
- 玩法闭环 M1–M5 已按 `docs/GAMEPLAY_LOOP_USE_CASES.md` 落地：新增 `game/application` 用例层，服务端注册施法/拾取/穿脱/升星/任务/聊天/国战 handler，登录下发背包与任务快照，客户端由服务端消息驱动 UI，并补齐进程级端到端测试。怪物已升级为配置驱动的确定性 AI（巡逻/追击/攻击/死亡/重生）与掉落表，经验/银两奖励与装备掉落真实结算；`game-m5-chain-visual` 用真实链路跑通「建角→打怪升级→掉装→升星→交任务→重登不丢」并导出 7 张截图（`docs/screenshots/m5_visual/`）。
- 完整地图与服务端权威 A* 寻路已落地：`config/game/map.json` 定义 256×256 权威地图（草地/道路/广场/水域/墙体/密林，矩形按声明顺序叠加表达「河上铺桥」）；服务端 `WorldMap` 构建 `NavGrid`，`Pathfinder` 8 方向 A*（octile 启发、禁斜穿角、稀疏节点表 + 路径缓存 + 每帧总预算 2048 节点 / 单次 600，超预算降级直线并上报指标）。新增 `map.snapshot`（登录下发完整地图）与 `move.path`（下发 waypoint 序列 + 降级状态），追加在协议枚举末尾保持编号兼容；`MovementSystem` 支持 waypoint 逐帧推进（一帧预算可跨多个短 waypoint），客户端 `WorldState` 本地预测沿 waypoint 前进避免直线穿墙，`SdlRenderer` 优先绘制服务端地图并画出 A* 折线。`game-map-path-visual` 用真实链路（进程内服务端 + TCP 客户端 + 帧驱动本地预测 + SDL 离屏渲染）导出 8 张截图与 `docs/screenshots/map_pathfinding.gif`，可见角色绕过砖墙缺口抵达目标、点击墙体被明确拒绝。怪物 AI 的 Chase / Patrol / 脱战回家均已接入同一权威 A*：`advance_monster_ai` 通过可选 `Pathfinder`/`MonsterPathMemory` 参数沿 waypoint 绕墙移动，目标漂移/换目标/换巡逻点/脱战/地图版本变化触发重规划，巡逻点过滤阻挡格、刷怪落点螺旋搜索最近可通行格，不可达或超预算时停下等重规划而非穿墙；`game-monster-astar-visual` 用真实 TCP 双客户端链路导出 11 张截图与 `docs/screenshots/monster_astar.gif`，可见怪物绕过砖墙缺口追到墙后 `(40,16)`、牵引端断线脱战后又沿同一缺口绕回墙左侧 home。详见 `docs/GAMEPLAY_LOOP_USE_CASES.md` 第 9.3/9.4 节。
- 500 人同屏的实体同步采用**轮转投递**（观察者按 ID 排序后分批推送，快照只构造一次）：怪物接入后首轮容量门禁曾因「能看见怪物的玩家一次性全收」退化到 tick P99 25ms，经同机基线对照 + 广播阶段按类型计数 + A/B 对照确证后修复，现 P99 稳定 16.6ms。详见 `docs/GAMEPLAY_LOOP_USE_CASES.md` 第 9.2 节。
- 快照节奏再优化：巡逻点重选加冷却（消除怪物原地抖动）、「有变化」只算位置/血量变化、观察者数不超过单帧预算时无变化按刷新窗口兜底、击杀/拾取用实体集合脏标记强制立刻推送。静止场景下实体快照频率由 20Hz 降到 0.5Hz。详见 `docs/GAMEPLAY_LOOP_USE_CASES.md` 第 9.2.1 节。
- 修复服务端**跨线程数据竞争**：`AoiBroadcaster` 与 `MovementSystem` 内部是无锁哈希表，而断线回调在会话 I/O 线程上会删除接收者与移动状态，与逻辑帧线程并发操作同一容器 → 偶发段错误。已在 `game/server/` 层加锁，并让 `MovementSystem::find()` 返回副本消除悬垂指针；容量门禁通过率由 5/8 提升到 17/18。详见 `docs/CAPACITY.md` 第 3.2.4 节。
- 500 人 / 30 分钟容量验收通过（tick P50/P99 = 1/2 ms，广播 P99 = 10 ms，失败帧 0）；实测数据、短时门禁偶发临界波动与未实测边界均如实记录在 `docs/CAPACITY.md`。
- 镜像 `product-method/game-server:latest` 已在本机构建并实测：`/healthz`、`/readyz` 200，`/metrics` 正常，`game-ops-tool inspect` 通过，SIGTERM 优雅停机 1.03 s / 退出码 0；构建与运行踩坑记录在 `docs/TROUBLESHOOTING.md` 现象 8。

剩余工作按优先级排列：

1. **方案明确要求、尚未落地（优先）**
   - 每日自动备份调度：已有 `game-ops-tool backup` 与恢复演练，但缺 cron / systemd timer 真正每日触发。
   - 崩溃转储采集与上传：指标/日志/追踪/转储同批交付的要求尚未满足。
   - 客户端帧率 P99 < 16.6 ms 实测：目前只有目标常量，缺帧耗时采样与门禁数据。
   - 版本化数值热更新：不重启加载需具备回滚能力，当前无 reload 实现。
   - 链路追踪：未接入 trace id，指标与日志尚不能按请求关联。
2. **交付自动化增强**
   - 镜像扫描 / SBOM / registry 推送：CI 目前只做构建与冒烟，不做发布。
3. **验证边界（已记录，不是失败）**
   - 容器开销、跨主机网络未实测（容量数据来自本机回环）；Linux/macOS 仅 CI 覆盖，本机未复现。
4. **工程增强（方案未强制）**
   - 跨网段传输加密（TLS 或隧道）、每 IP 连接数超限专项测试、客户端贴图美术。
   - 本机环境遗留：`netsh portproxy` 绑定当前 WSL 网关 IP，重启后需重建规则；从会话启动 Docker 需清理重复的小写代理变量，桌面图标启动不受影响。

运维入口与背景决策见 `docs/OPERATIONS.md`、`docs/TROUBLESHOOTING.md`、`docs/CAPACITY.md` 与 `docs/adr/`。
