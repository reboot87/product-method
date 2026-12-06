# ADR-0002：SDL2 与 SQLite 的接入方式

- 状态：已采纳
- 日期：2026-12-06
- 关联：`GAME_TECH_PLAN.md` 第 1 条决策、第 2 步「环境验证」；`cmake/Dependencies.cmake`

## 背景

技术方案第 1 条决策要求：

- SDL2 正式依赖，vendor 化锁定版本。Windows 用 MinGW/MSVC 预编译包，
  Linux/macOS 用系统包；**三平台 CI 都必须构建并运行客户端**，
  不接受「拿不到就退化 DirectX」或「仅在本地可用」。
- SQLite 用 amalgamation 源码构建，WAL 模式 + schema 版本迁移框架。

第 2 步「环境验证」的目标是确认依赖在三个平台都真正可用。

## 决策

### SDL2：按平台分流，但都用系统包优先的回退链

| 平台 | 来源 | 原因 |
|------|------|------|
| Windows (MSVC) | vendor 的 VC 官方包（`lib/x64` + 扁平 `include/`） | 版本锁定，哈希校验 |
| Windows (MinGW) | vendor 的 mingw 官方包（`x86_64-w64-mingw32/lib` + `include/SDL2/`） | 同上 |
| Linux | 系统包 `libsdl2-dev` | 发行版统一维护，版本跟随系统 |
| macOS | 系统包 `brew install sdl2` | 同上 |

Linux/macOS 的查找顺序为：CMake `FindSDL2` → `pkg-config` → 手工查找。
**pkg-config 是关键的一环**：brew 的安装前缀不是 `/usr`，`find_library` 找不到；
而 `sdl2.pc` 正确编码了各自的前缀差异。

### SQLite：统一用 vendor 的 amalgamation

三平台行为完全一致，不受系统包版本差异影响；WAL、外键、FTS5 等
编译选项在项目内固定，不受发行版配置影响。

### 依赖缺失一律构建失败

`FATAL_ERROR` 并给出具体安装命令。**不接受静默降级或跳过**——
「缺依赖的绿色构建」比「红色构建」危险得多，因为它会让问题推迟到
部署时才暴露。

## 关键实现细节

### 各工具链必须用自己的包

vendor 归档有两个：mingw 官方包与 VC 官方包。二者头文件布局不同：

- mingw 包：`x86_64-w64-mingw32/include/SDL2/SDL.h`（子目录布局）
- VC 包：`include/SDL.h`（扁平布局）

且 `SDL_config.h` 与平台宏可能不一致，**混用会在运行时出问题**。
因此 CMake 按 `MSVC` 分支选择各自的 include 与 lib 目录。

### Windows 必须部署 SDL2.dll

SDL2 官方包提供的是动态库。Windows 加载器在找不到 `SDL2.dll` 时，
会在进入 `main` **之前**终止进程，**不输出任何错误信息**。
开发机上往往因为 PATH 里恰好有它而「正常」，部署到别的机器就崩溃。

因此构建时通过 `POST_BUILD` 把 `SDL2.dll` 复制到可执行文件同目录。
`unit_game_dependencies` 因此可以在不干预 PATH 的情况下直接运行。

### SQLite amalgamation 必须以 C 编译

SQLite 内部使用名为 `new` 的宏（C++ 的 new 运算符），以 C++ 编译会与宏
冲突导致大量编译错误。因此项目启用 `LANGUAGES C CXX`，并把 `sqlite3.c`
作为 C 源文件编译。

## 验证方式

`tests/test_game_dependencies.cpp`（16 项）**真实调用两个库的 API**：

- SDL2：版本查询、`SDL_Init(VIDEO|AUDIO)`、窗口与渲染器创建、
  渲染一帧、错误路径。
- SQLite：打开数据库、WAL 模式、建表读写、事务回滚、
  外键约束、并发连接。

在 CI 三平台上运行。**仅「能编译链接」不算通过**——
SDL_Init 失败或 SQLite 打不开库只有真正跑一次才会暴露。

无头环境（CI 容器无显示器）由测试自动设置 `SDL_VIDEODRIVER=dummy`。

## 代价

- Windows 仓库体积增加：两个 SDL2 官方包归档约 20MB（已入库，哈希锁定）。
- 每个平台都要在 CI 里安装对应依赖，CI 配置需要维护三套安装命令。
- `unit_game_dependencies` 依赖图形栈，在极简容器中可能需要额外系统库
  （如 Linux 需要 `libgl1`、`libasound2`）。

## 后果

- 第 2 步「环境验证」的完成标准变为：三平台 CI 全绿，且依赖验证组通过。
- 第 7 步客户端可直接复用 `fw_sdl2` 目标，不需要重新处理依赖接入。
- `game/infrastructure` 的 SQLite 仓储可直接复用 `fw_sqlite`。
