# product-method · C++ 产品实现框架（从 0 到 1）

一套以**零第三方依赖为默认**的 C++20 产品框架（可选 Asio 网络后端，vendor 固定版本）：通用内核在 `framework/`，示例业务在 `examples/task/`。同一套业务代码同时驱动**终端 CLI**、**多传输服务端**和**独立 SDK 客户端**——通信方式可插拔（HTTP / TCP / 命名管道 / 父子进程 stdio / 进程内直连），网络后端也可插拔（Native IOCP/epoll 或 Asio `io_context`），带完整基建和脚手架生成器，**任何产品都能沿用**。

> 想知道怎么把这套框架用到你的新产品？看 **[FRAMEWORK.md](FRAMEWORK.md)**（内核说明 + 三种复用方式）。
> 一键生成新产品：`python tools/scaffold.py <产品名> <输出目录>`。

## 快速开始

```bash
toolchain/scripts/build.sh release          # 一键：配置 + 编译 + 测试（bash）
toolchain/scripts/build.ps1 -Preset release # 一键（Windows PowerShell）
```

> WSL 20.04 自带 CMake 3.16，不支持 `--preset` / `ctest --test-dir`；`build.sh` 会自动降级为 `cmake -S/-B`，产物落在 `build/wsl-<preset>-<backend>/bin/`。用 `FW_NET_BACKEND=asio toolchain/scripts/build.sh release` 可切换编译期后端。

或手动：

```bash
cmake --preset dev          # 配置（Ninja + Debug + Sanitizers）
cmake --build --preset dev  # 编译
ctest --preset dev          # 跑测试：native 与 asio 两套网络后端各一遍
```

切换网络后端（业务代码零改动）：

```bash
cmake --preset release -DFW_NET_BACKEND=asio   # 编译期默认
```

```cpp
fw::set_net_backend(fw::NetBackend::Asio);     // 运行期覆盖（创建传输前调用）
```

终端程序：

```bash
./build/dev/bin/task-cli.exe add "写方案"
./build/dev/bin/task-cli.exe list
./build/dev/bin/task-cli.exe done 1
```

服务端程序（默认 `127.0.0.1:8080`，token 为 `dev-token`）：

```bash
./build/dev/bin/task-server.exe
curl -H "Authorization: Bearer dev-token" http://127.0.0.1:8080/api/tasks
```

C/S 交互——**通信方式可插拔**，服务端同时监听多种传输（配置 `server.endpoints`），客户端用 `--endpoint` 任选：

```bash
./build/dev/bin/task-server.exe                         # 同时挂 HTTP + TCP + 命名管道
./build/dev/bin/task-client.exe ping                    # 默认 HTTP
./build/dev/bin/task-client.exe --endpoint tcp://127.0.0.1:19090 ping
./build/dev/bin/task-client.exe --endpoint pipe://product-method list
./build/dev/bin/task-cli.exe --remote --endpoint tcp://127.0.0.1:19090 done 1
./build/dev/bin/task-cli.exe list                       # 本地模式（文件存储，不加 --remote）
```

统一信封 `{"code","message","data"}`，业务错误码与传输方式无关——换传输不改一行业务代码。**同步与异步双模式**（`call / call_async / call_with`）对所有传输一致，语义完全相同。方法论详见 **[FRAMEWORK.md](FRAMEWORK.md)** 第二章。

### 桌面 GUI（Windows）

`task-gui` 是零第三方依赖的原生 Win32 客户端，同时是**架构功能演示面板**：下拉框里的 25 个功能项直接调用当前框架的真实 API，逐项验证架构能力，不是另写一套模拟逻辑。

```bash
cmake --preset release && cmake --build --preset release
./build/release/bin/task-gui.exe             # stdio 演示会自动拉起同目录的 stdio_rpc_helper.exe
```

演示面板不依赖外部进程：HTTP/TCP/管道/调用语义/鉴权演示会先连配置端点，连不上时自动在同进程起一个与 `task-server` 同构的内置服务端（真实传输 + 同一套 Router/Controller/用例），日志会标明走的是外部还是内置端点。也可以先启动 `task-server.exe`，演示会优先连它。底部任务列表按钮仍操作 `client.endpoint` 指向的服务端。

可运行的演示项：

| 分类 | 功能 |
|------|------|
| 五种传输 | HTTP、TCP、命名管道、进程内 `memory://`、父子进程 `stdio://`（含超时、EOF 优雅退出、启动失败） |
| 双网络后端 | 查询、切 native、切 asio，切换后立刻做 TCP 往返 |
| 调用语义 | 同步 `call`、异步 `Pending`、回调 `call_with`、限时超时、送达前取消、RequestId 唯一注入 |
| 并发 | 16 路 × 50 请求压测、WorkerPool 阻塞唤醒 |
| 协议 | JSON/信封/Result、LengthPrefix 编解码与残帧、端点解析 |
| 业务分层 | 内存仓储 ↔ 文件仓储切换、领域校验（空标题/重复标题）、错误 token 返回 401 |

- 顶部端点/令牌框对应 `Authorization: Bearer`，默认值来自 `config/app.conf` 的 `client.endpoint` / `auth.token`，可被 `APP_CLIENT_ENDPOINT` / `APP_AUTH_TOKEN` 覆盖；「参数」框供仓储演示填标题、鉴权演示填端点。
- 结果区逐行输出 `[RUN] / [OK] / [PASS] / [FAIL]`，网络请求在工作线程执行，UI 线程只处理消息与绘制，不会卡死。
- 底部「刷新任务/添加/完成」直接操作任务列表；GUI 仅在 `WIN32` 下构建，Linux/macOS 的 CI 与双后端验证不受影响。

**超时与取消**：所有客户端入口都接受 `CallContext`——不限时/限时、不可取消/可取消自由组合；取消只在请求送达前生效，排队/连接/发送中的阻塞 I/O 会被 `cancel()` 真正唤醒（Windows 用 `CancelIoEx`，POSIX 用 `shutdown`）：

```cpp
auto client = fw::ApiClient::from_endpoint("tcp://127.0.0.1:19090", "dev-token").value();

// 同步限时：deadline 覆盖连接+发送+等待响应全程，超时返回 ErrorCode::Timeout
auto r = client.call("GET", "/api/tasks", {}, {.timeout = std::chrono::seconds(3)});

// 异步可取消：任意线程触发，future 很快给出 ErrorCode::Cancelled
auto token = std::make_shared<fw::CancellationToken>();
auto future = client.call_async("GET", "/api/tasks", {}, {.cancel = token});
token->cancel();
```

方法论详见 **[FRAMEWORK.md](FRAMEWORK.md)** 4.5 节。

> **语义边界**：取消只在请求送达服务端前生效（排队/连接/发送阶段），请求已送达后取消无效——服务端可能已在处理，只能等响应或超时。超时消息区分"未送达（可安全重试）"与"已送达（结果未知）"。框架为每次调用自动注入 `X-Request-Id` 并在响应中回显，超时后可凭此 ID 到服务端对账；业务级重试/取消/补偿的设计方法见 **[FRAMEWORK.md](FRAMEWORK.md)** 4.5/4.6 节。

**进程间 RPC**：同机独立进程用 `pipe://`；跨机用 `tcp://`；主程序拉起 helper 子进程用 `stdio://`（LSP 模式，零端口零命名，EOF 即优雅退出）：

```cpp
// 父进程：拉起子进程并直接得到可包进 ApiClient 的传输
auto rpc = fw::StdioClientTransport::spawn("helper.exe --worker").value();
fw::ApiClient client(std::move(rpc), "dev-token");
auto tasks = client.get("/api/tasks");     // 信封语义与其他传输完全一致

// 子进程：server.listen("stdio://") 后 wait()，EOF 自然退出
```

设计方法（选型 / 握手 / 单通道串行化契约 / 崩溃检测）详见 **[FRAMEWORK.md](FRAMEWORK.md)** 2.11 节。

## 分层与依赖方向

```
interfaces  (CLI 解析 / HTTP 控制器)   ← 外界请求入口
    ↓
application (用例编排 / DTO)           ← 一个方法 = 一个用户动作
    ↓
domain      (实体 / 值对象 / 领域服务)  ← 纯业务规则，零技术依赖
    ↑
infrastructure (仓储 / HTTP / 鉴权 / 配置) ← 实现 domain 定义的接口

shared      (Result / Error / Log / Config) ← 所有层可用
```

**铁律**：
- 依赖只能自上而下；domain 不 include 任何 infrastructure 的东西。
- 仓储接口定义在 domain，实现放在 infrastructure —— 换数据库不改业务代码。
- 外界只能接触 interfaces，不能绕过用例直接改领域对象。

## 目录结构

```
include/app/          所有头文件，按层分目录
src/                  实现文件，与 include 一一对应
apps/                 组合根：cli_main.cpp / server_main.cpp
game/                 游戏层（domain 纯逻辑 / protocol 协议契约 / infrastructure 配置与存储）
game_client/          SDL2 客户端（net / scene / render / input / audio / ui / apps）
assets/fonts/         客户端 SDL_ttf 字体与许可证
config/game/          游戏配置表（职业、技能、装备、成长、战斗、国战）
config/protocol/      协议契约黄金文件（生成物，勿手工编辑）
docs/                 协议契约文档与架构决策记录（ADR）
tests/                零依赖测试框架 + 按用例组拆分的测试二进制
templates/            新增实体/用例/控制器的填写模板
config/               配置文件（环境变量可覆盖）
docker/               多阶段构建 Dockerfile
.github/workflows/    CI
cmake/                编译警告、Sanitizer 配置、稳健测试运行器
third_party/vendor/   SDL2 / SQLite 锁定版本归档（SHA256 校验，构建时自动解包）
```

## 游戏层（MMORPG）

在通用框架之上，`game/` 承载征途类国战 MMORPG 的领域实现，按技术方案
`GAME_TECH_PLAN.md` 分层：

| 目录 | 职责 | 依赖约束 |
|------|------|----------|
| `game/domain/` | 属性、职业、技能、战斗、装备、成长、任务、国战、AOI、A* | 纯逻辑，零 IO、零网络依赖 |
| `game/protocol/` | 消息 schema、协议版本化、帧编解码、输入校验 | 只依赖 framework 纯数据组件，**不依赖 game/domain** |
| `game/server/` | 逻辑帧循环、会话注册表、消息分发、AOI 广播、审计日志、指标、运维端点 | 依赖 protocol 与 domain，不做 IO |
| `game/infrastructure/` | 配置表加载与导出、SQLite 仓储 | 依赖 domain 与 server 的接口 |
| `game/apps/` | 组合根：唯一同时看见领域、传输与持久化的地方 | 装配全部层次 |
| `game_client/` | SDL2 客户端：会话重连、场景预测/插值、输入、音频、UI | 只依赖 framework + game_protocol，不碰服务端实现 |

依赖方向由 `tools/check_architecture.sh` 强制，游戏数值硬编码由
`tools/check_hardcoded_numbers.sh` 拦截。

**服务端**：`game-server` 可执行文件已完成连接、握手、登录、移动、AOI 广播、
存档与运维端点：

```bash
./build/release/bin/game-server \
    --listen tcp://127.0.0.1:8080 \
    --config config/game \
    --db game.db \
    --ops   tcp://127.0.0.1:9090     # /healthz /readyz /metrics
```

**客户端**：`game-client` 是完整 SDL2 客户端，包含窗口/渲染、点地寻路与
键盘/手柄输入、内存合成音效与 BGM、技能栏/背包/任务追踪 UI、断线重连与登录态恢复：

```bash
./build/release/bin/game-server --listen tcp://127.0.0.1:8080 --config config/game --db game.db
./build/release/bin/game-client --endpoint tcp://127.0.0.1:8080 --account hero --token dev
```

**玩法闭环（第一批）**：新增 `game/application` 用例层，服务端已接通施法/伤害、拾取、装备穿脱与升星、任务接取/提交、聊天广播、国战贡献；登录时下发背包与任务快照，客户端 UI 由服务端消息驱动。用例设计与验收点见 `docs/GAMEPLAY_LOOP_USE_CASES.md`；当前怪物/掉落/国战目标是演示用种子世界，完整地图与怪物 AI 仍需后续实现。

**容量与安全门禁**（第 8 步）：`game-capacity-probe` 用单线程 poll 复用驱动
500 个虚拟玩家，验证 tick P99 < 16.6ms、广播 P99 < 50ms、零崩溃：

```bash
bash tools/capacity_gate.sh                        # 500 人 30 秒冒烟
bash tools/capacity_gate.sh --duration 1800        # 完整 30 分钟验收
```

混沌与安全测试（`ctest` 中的 `unit_game_chaos` / `unit_game_security`）覆盖 30% 丢包、
高延迟、服务端重启存档不丢、客户端强杀无状态泄漏、token 会话接管、心跳超时与越界断线审计。

**运维交付**（第 9 步）：

```bash
bash tools/deployment_gate.sh          # 部署→升级→回滚→失败保护全流程门禁
bash tools/backup_restore_drill.sh     # 真实存档备份/恢复演练
bash tools/schema_migrate.sh --db <存档> --expect 1
docker build -f docker/Dockerfile -t game-server:latest .   # 需 Docker 环境
```

运维手册 `docs/OPERATIONS.md`、故障排查 `docs/TROUBLESHOOTING.md`、容量规划
`docs/CAPACITY.md`（含 500 人实测数据）与 ADR `docs/adr/0005`。

CI/无显示器环境可跑真实客户端进程自测（连接真实服务端完成握手→登录→移动）：

```bash
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
  ./build/release/bin/game-client --headless --self-test --frames 1200 \
  --endpoint tcp://127.0.0.1:8080 --account smoke --token dev
```

操作：WASD / 方向键移动，鼠标左键点地寻路，`1`–`8` 释放技能，`I` 开关背包，
`Q` 开关任务追踪，`Y` 输入聊天，`Esc` 退出。

架构决策见 `docs/adr/`，协议契约见 `docs/PROTOCOL.md`。

**协议契约**：服务端与客户端共用 `game/protocol/` 的同一份定义，
黄金文件 `config/protocol/protocol_contract.txt` 由工具生成，
字段变更未同步更新即测试失败。详见 **[docs/PROTOCOL.md](docs/PROTOCOL.md)**。

**配置导出**：服务端与客户端共用同一份导出产物
`config/game/game_config.export.json`（含 SHA-256 指纹，可即时发现版本错配）：

```bash
cmake --build build/release
./build/release/bin/game-config-tool export  --config config/game --out config/game/game_config.export.json
./build/release/bin/game-config-tool verify  --config config/game --artifact config/game/game_config.export.json
./build/release/bin/game-config-tool protocol --out config/protocol/protocol_contract.txt
```

**游戏依赖（SDL2 / SQLite）**：由 `cmake/Dependencies.cmake` 统一接入。

| 依赖 | Windows | Linux / macOS |
|------|---------|---------------|
| SDL2 | vendor 化官方包（MSVC 用 VC 包，MinGW 用 mingw 包，各用各的） | 系统包（`libsdl2-dev` / `brew install sdl2`） |
| SDL2_ttf | vendor 化官方包 2.24.0（同上，分 MSVC / MinGW） | 系统包（`libsdl2-ttf-dev` / `brew install sdl2_ttf`） |
| SDL2_mixer | vendor 化官方包 2.8.0（同上，分 MSVC / MinGW） | 系统包（`libsdl2-mixer-dev` / `brew install sdl2_mixer`） |
| SQLite | vendor amalgamation（C 编译，静态库） | 同左（三平台行为一致） |

依赖缺失一律**构建失败**并给出安装命令，不静默降级。
Windows 上构建会自动把 `SDL2.dll`、`SDL2_ttf.dll`、`SDL2_mixer.dll`
复制到可执行文件同目录——否则进程会在进入 `main` 之前静默退出，没有任何错误输出。
字体优先使用随仓库分发的 Noto Sans SC 常用汉字子集
（`assets/fonts/NotoSansSC-Subset.otf`，许可证见 `assets/fonts/OFL_NOTO.txt`），
覆盖 GB2312 汉字与 ASCII，保证事件日志、错误提示、聊天中的中文不会变成方块；
DejaVu Sans 仅作缺文件时的兼容回退。字体缺失时客户端明确报错，不使用系统字体兜底。

```bash
bash tools/prepare_vendor.sh   # 从哈希锁定的归档解包依赖（幂等）
```

## 关键设计决策

| 关注点 | 做法 | 为什么 |
|--------|------|--------|
| 错误处理 | `Result<T>` 显式返回，不用异常控制流程 | 调用方必须处理，编译期可追踪 |
| 依赖注入 | 组合根手动装配 | 无框架依赖，依赖关系一目了然 |
| 存储 | 仓储接口 + 内存/文件双实现 | 演示"换实现不改上层" |
| HTTP | 原生 socket 自实现，Pimpl 隐藏平台细节 | 离线可编译，Windows/POSIX 通吃 |
| 配置 | 文件 + 环境变量覆盖 | 容器化部署标配 |
| 测试 | 自研宏 + 全局注册 | 无 gtest 依赖也能跑单测 |

## 如何扩展

见 `templates/README.md`。三步复制模板，补实现，登记 CMake。
