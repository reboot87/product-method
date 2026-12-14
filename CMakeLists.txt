# WSL 20.04 自带 CMake 3.16；项目不使用 3.20+ 专有命令，保持 3.16 可配置。
# 新版 CMake 的 --preset 流程仍由 CMakePresets.json 提供。
cmake_minimum_required(VERSION 3.16)
project(product_method VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

include(cmake/Warnings.cmake)
include(cmake/Sanitizers.cmake)
include(cmake/Dependencies.cmake)

# ============ 网络后端选择：native（IOCP/epoll）或 asio（vendor standalone） ============
set(FW_NET_BACKEND "native" CACHE STRING "网络后端：native=IOCP/epoll，asio=standalone Asio")
set_property(CACHE FW_NET_BACKEND PROPERTY STRINGS native asio)
if(NOT FW_NET_BACKEND STREQUAL "native" AND NOT FW_NET_BACKEND STREQUAL "asio")
    message(FATAL_ERROR "FW_NET_BACKEND 只能是 native 或 asio，当前: ${FW_NET_BACKEND}")
endif()

# windows.h 默认定义 min/max 宏，会在 std::min/std::max 处展开成 C2589
# （'(' illegal token on right side of '::'）。asio.hpp/windows.h 常在
# 头文件级 NOMINMAX 生效前就被包含，故在所有 target 之前全局关闭该宏。
if(WIN32)
    add_compile_definitions(NOMINMAX)
endif()

# ============ framework：可复用内核（产品无关） ============
add_library(framework STATIC
    framework/src/framework/core/log.cpp
    framework/src/framework/core/config.cpp
    framework/src/framework/core/platform.cpp
    framework/src/framework/core/process.cpp
    framework/src/framework/core/worker_pool.cpp
    framework/src/framework/serial/json.cpp
    framework/src/framework/serial/sha256.cpp
    framework/src/framework/net/http.cpp
    framework/src/framework/net/codec.cpp
    framework/src/framework/net/router.cpp
    framework/src/framework/net/auth.cpp
    framework/src/framework/net/transport.cpp
    framework/src/framework/net/transport_tcp.cpp
    framework/src/framework/net/reactor.cpp
    framework/src/framework/net/client_reactor.cpp
    framework/src/framework/net/asio_server_reactor.cpp
    framework/src/framework/net/asio_client_reactor.cpp
    framework/src/framework/net/net_backend.cpp
    framework/src/framework/net/transport_pipe.cpp
    framework/src/framework/net/transport_memory.cpp
    framework/src/framework/net/transport_stdio.cpp
    framework/src/framework/net/session.cpp
    framework/src/framework/net/session_server.cpp
    framework/src/framework/sdk/api_client.cpp
    framework/src/framework/app/application.cpp
)
target_include_directories(framework PUBLIC framework/include)
# Asio 只在 net 实现文件内使用，不泄漏到 domain/application/interfaces 的公开头。
target_include_directories(framework SYSTEM PRIVATE third_party/asio/include)
target_compile_definitions(framework PRIVATE ASIO_STANDALONE ASIO_NO_DEPRECATED)
if(FW_NET_BACKEND STREQUAL "asio")
    target_compile_definitions(framework PRIVATE FW_DEFAULT_NET_BACKEND_ASIO=1)
endif()
if(WIN32)
    target_compile_definitions(framework PRIVATE _WIN32_WINNT=0x0A00)
endif()
target_compile_features(framework PUBLIC cxx_std_20)
apply_project_warnings(framework)
apply_sanitizers(framework)

if(WIN32)
    # mswsock：Asio 的 AcceptEx/GetAcceptExSockaddrs 在 MinGW 下需显式链接
    target_link_libraries(framework PUBLIC ws2_32 shell32 mswsock)
else()
    # POSIX：NativeThread=std::thread，Asio io_context 也依赖 pthread。
    # 显式链接，避免 glibc<2.34 上 undefined reference to pthread_*。
    find_package(Threads REQUIRED)
    target_link_libraries(framework PUBLIC Threads::Threads)
endif()

# ============ game_protocol：协议契约层（服务端与客户端共享） ============
# 只依赖 framework 的纯数据组件（Json / Result），不依赖网络层与 IO，
# 因此客户端可以在不引入服务端领域实现的前提下复用协议定义。
add_library(game_protocol STATIC
    game/protocol/src/message_schema.cpp
    game/protocol/src/message_type.cpp
    game/protocol/src/protocol_frame.cpp
    game/protocol/src/protocol_version.cpp
)
target_include_directories(game_protocol PUBLIC game/protocol/include)
target_link_libraries(game_protocol PUBLIC framework)
apply_project_warnings(game_protocol)
apply_sanitizers(game_protocol)

# ============ 游戏依赖：SQLite（vendor amalgamation）+ SDL2 ============
# 依赖缺失一律构建失败并给出安装方式，绝不静默降级
# （技术方案第 1 条决策：三平台都必须能构建客户端）。
add_vendor_sqlite(fw_sqlite)
find_or_vendor_sdl2(fw_sdl2)
find_or_vendor_sdl2_ttf(fw_sdl2_ttf)
find_or_vendor_sdl2_mixer(fw_sdl2_mixer)

# ============ game_client：SDL2 完整客户端 ============
# 只依赖 framework 与 game_protocol，不引入服务端领域实现。
# 渲染/音频/输入均通过接口注入，Null 实现用于无显示器 CI。
add_library(game_client STATIC
    game_client/src/net/game_session.cpp
    game_client/src/scene/world_state.cpp
    game_client/src/input/input_state.cpp
    game_client/src/render/renderer.cpp
    game_client/src/audio/audio_system.cpp
    game_client/src/apps/game_client_app.cpp
)
target_include_directories(game_client PUBLIC game_client/include)
target_link_libraries(game_client PUBLIC framework game_protocol fw_sdl2 fw_sdl2_ttf fw_sdl2_mixer)
target_compile_definitions(game_client PUBLIC SDL_MAIN_HANDLED)
if(WIN32)
    target_compile_definitions(game_client PRIVATE _WIN32_WINNT=0x0A00)
endif()
apply_project_warnings(game_client)
apply_sanitizers(game_client)

add_executable(game-client game_client/src/apps/game_client_main.cpp)
target_link_libraries(game-client PRIVATE game_client)
apply_project_warnings(game-client)
apply_sanitizers(game-client)
deploy_sdl2_runtime(game-client)

# ============ game_domain：游戏领域模型（纯逻辑，禁止任何 IO 依赖） ============
# 依赖方向由 tools/check_architecture.sh 强制：不得包含 framework/net、SDL、IO 头。
add_library(game_domain STATIC
    game/domain/src/aoi.cpp
    game/domain/src/attribute_set.cpp
    game/domain/src/class_table.cpp
    game/domain/src/combat.cpp
    game/domain/src/enum_names.cpp
    game/domain/src/equipment.cpp
    game/domain/src/monster.cpp
    game/domain/src/nation_war.cpp
    game/domain/src/pathfinding.cpp
    game/domain/src/progression.cpp
    game/domain/src/quest.cpp
    game/domain/src/skill.cpp
    game/domain/src/world_map.cpp
)
target_include_directories(game_domain PUBLIC game/domain/include)
apply_project_warnings(game_domain)
apply_sanitizers(game_domain)

# ============ game_server：服务端运行时（逻辑帧 / 会话 / 分发） ============
# 服务端核心：逻辑帧循环、会话注册表、消息分发。
# 依赖 game_protocol（协议契约）与 game_domain（权威结算），
# 但自身不做 IO——传输由组合根注入。
add_library(game_server STATIC
    game/server/src/tick_loop.cpp
    game/server/src/session_registry.cpp
    game/server/src/dispatcher.cpp
    game/server/src/movement_system.cpp
    game/server/src/aoi_broadcaster.cpp
    game/server/src/audit_log.cpp
    game/server/src/metrics.cpp
    game/server/src/ops_endpoints.cpp
)
target_include_directories(game_server PUBLIC game/server/include)
target_link_libraries(game_server PUBLIC game_domain game_protocol framework)
apply_project_warnings(game_server)
apply_sanitizers(game_server)

# ============ game_application：用例编排层（领域规则 + 仓储接口，不碰 IO） ============
# 把客户端意图编排为领域调用、通知消息与持久化标记。
add_library(game_application STATIC
    game/application/src/gameplay_use_cases.cpp
)
target_include_directories(game_application PUBLIC game/application/include)
target_link_libraries(game_application PUBLIC game_server game_domain game_protocol framework)
apply_project_warnings(game_application)
apply_sanitizers(game_application)

# ============ game_apps：组合根（唯一同时看见领域 + 传输 + 持久化的地方） ============
add_library(game_apps STATIC
    game/apps/src/game_server.cpp
)
target_include_directories(game_apps PUBLIC game/apps/include)
target_link_libraries(game_apps PUBLIC game_application game_server game_infrastructure game_domain game_protocol framework)
apply_project_warnings(game_apps)
apply_sanitizers(game_apps)

# 游戏服务端可执行文件：组合根入口。
add_executable(game-server game/apps/src/game_server_main.cpp)
target_link_libraries(game-server PRIVATE game_apps game_server game_infrastructure game_domain game_protocol framework)
apply_project_warnings(game-server)
apply_sanitizers(game-server)

# ============ game_infrastructure：配置表加载与持久化实现（依赖 framework） ============
add_library(game_infrastructure STATIC
    game/infrastructure/src/config_loader.cpp
    game/infrastructure/src/config_exporter.cpp
    game/infrastructure/src/sqlite_player_repository.cpp
)
target_include_directories(game_infrastructure PUBLIC game/infrastructure/include)
target_link_libraries(game_infrastructure PUBLIC game_domain game_protocol game_server fw_sqlite framework)
apply_project_warnings(game_infrastructure)
apply_sanitizers(game_infrastructure)

# ============ game-config-tool：配置导出与协议 schema 导出工具 ============
# 用法见 tools/config_tool_main.cpp 顶部注释。
add_executable(game-config-tool tools/config_tool_main.cpp)
target_link_libraries(game-config-tool PRIVATE game_infrastructure game_protocol framework)
apply_project_warnings(game-config-tool)
apply_sanitizers(game-config-tool)

# ============ game-ops-tool：备份/恢复/schema 运维工具 ============
add_executable(game-ops-tool tools/game_ops_tool_main.cpp)
target_link_libraries(game-ops-tool PRIVATE game_infrastructure game_server game_protocol framework)
apply_project_warnings(game-ops-tool)
apply_sanitizers(game-ops-tool)

# ============ 容量探针：500 人同屏容量门禁 ============
# 单线程 poll 复用驱动大量虚拟玩家，避免压测客户端自身成为瓶颈。
add_executable(game-capacity-probe
    tools/capacity_probe.cpp
    tools/capacity_probe_main.cpp
)
target_include_directories(game-capacity-probe PRIVATE tools)
target_link_libraries(game-capacity-probe PRIVATE game_apps game_server game_infrastructure
                      game_domain game_protocol framework)
if(WIN32)
    target_compile_definitions(game-capacity-probe PRIVATE _WIN32_WINNT=0x0A00)
    # GetProcessMemoryInfo 需要 psapi（容量规划的内存峰值实测）。
    target_link_libraries(game-capacity-probe PRIVATE psapi)
endif()
apply_project_warnings(game-capacity-probe)
apply_sanitizers(game-capacity-probe)

# ============ 国战结算链路演示：打印真实帧流，观察 war.result 效果 ============
add_executable(game-war-result-demo tools/war_result_demo.cpp)
target_link_libraries(game-war-result-demo PRIVATE game_apps game_server game_infrastructure
                      game_domain game_protocol framework)
if(WIN32)
    target_compile_definitions(game-war-result-demo PRIVATE _WIN32_WINNT=0x0A00)
endif()
apply_project_warnings(game-war-result-demo)
apply_sanitizers(game-war-result-demo)

# ============ 国战结算可视化验收：真实帧喂给真实渲染器并导出画面 ============
add_executable(game-war-result-visual tools/war_result_visual.cpp)
target_link_libraries(game-war-result-visual PRIVATE game_client game_apps game_server
                      game_infrastructure game_domain game_protocol framework
                      fw_sdl2 fw_sdl2_ttf fw_sdl2_mixer)
if(WIN32)
    target_compile_definitions(game-war-result-visual PRIVATE _WIN32_WINNT=0x0A00)
endif()
apply_project_warnings(game-war-result-visual)
apply_sanitizers(game-war-result-visual)

# ============ M5 整条链可视化验收：怪物 AI/掉落/升级/任务/重登 ============
add_executable(game-m5-chain-visual tools/m5_chain_visual.cpp)
target_link_libraries(game-m5-chain-visual PRIVATE game_client game_apps game_server
                      game_infrastructure game_domain game_protocol framework
                      fw_sdl2 fw_sdl2_ttf fw_sdl2_mixer)
if(WIN32)
    target_compile_definitions(game-m5-chain-visual PRIVATE _WIN32_WINNT=0x0A00)
endif()
apply_project_warnings(game-m5-chain-visual)
apply_sanitizers(game-m5-chain-visual)

# ============ 完整地图与权威 A* 可视化验收：真实帧 + 真实渲染器导出画面 ============
add_executable(game-map-path-visual tools/map_pathfinding_visual.cpp)
target_link_libraries(game-map-path-visual PRIVATE game_client game_apps game_server
                      game_infrastructure game_domain game_protocol framework
                      fw_sdl2 fw_sdl2_ttf fw_sdl2_mixer)
if(WIN32)
    target_compile_definitions(game-map-path-visual PRIVATE _WIN32_WINNT=0x0A00)
endif()
apply_project_warnings(game-map-path-visual)
apply_sanitizers(game-map-path-visual)

# ============ 怪物 A* 绕墙追击可视化验收：真实怪物 AI + 真实渲染器导出画面 ============
add_executable(game-monster-astar-visual tools/monster_astar_visual.cpp)
target_link_libraries(game-monster-astar-visual PRIVATE game_client game_apps game_server
                      game_infrastructure game_domain game_protocol framework
                      fw_sdl2 fw_sdl2_ttf fw_sdl2_mixer)
if(WIN32)
    target_compile_definitions(game-monster-astar-visual PRIVATE _WIN32_WINNT=0x0A00)
endif()
apply_project_warnings(game-monster-astar-visual)
apply_sanitizers(game-monster-astar-visual)

# ============ app_lib：示例业务（Task），依赖 framework ============
add_library(app_lib STATIC
    src/domain/domain_service.cpp
    src/application/use_case.cpp
    src/infrastructure/memory_repository.cpp
    src/infrastructure/file_repository.cpp
    src/interfaces/cli.cpp
    src/interfaces/http_controller.cpp
)
target_include_directories(app_lib PUBLIC include)
target_link_libraries(app_lib PUBLIC framework)
apply_project_warnings(app_lib)
apply_sanitizers(app_lib)

# ============ 可执行入口 ============
add_executable(task-cli apps/cli_main.cpp)
target_link_libraries(task-cli PRIVATE app_lib)
apply_project_warnings(task-cli)
apply_sanitizers(task-cli)

add_executable(task-server apps/server_main.cpp)
target_link_libraries(task-server PRIVATE app_lib)
apply_project_warnings(task-server)
apply_sanitizers(task-server)

add_executable(task-client examples/task/apps/client_main.cpp)
target_link_libraries(task-client PRIVATE framework)
apply_project_warnings(task-client)
apply_sanitizers(task-client)

# ============ 桌面 GUI（仅 Windows，零第三方依赖的原生 Win32 客户端） ============
# 复用 fw::ApiClient，端点输入框可切换 http/tcp/pipe；Linux/macOS 不构建该目标，
# 因此 CI 三平台无需额外依赖即可保持全绿。
if(WIN32)
    add_executable(task-gui WIN32 apps/gui_main.cpp)
    # 链接 app_lib 而非只有 framework：GUI 的「业务分层」演示直接实例化
    # TaskUseCases + 两种仓储，展示换实现不改上层。
    target_link_libraries(task-gui PRIVATE app_lib)
    apply_project_warnings(task-gui)
    apply_sanitizers(task-gui)
endif()

# ============ 测试 ============
enable_testing()
add_subdirectory(tests)

message(STATUS "[${PROJECT_NAME}] ${CMAKE_PROJECT_VERSION} | ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
