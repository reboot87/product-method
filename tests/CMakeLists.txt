# 测试目标按「用例组」拆分。
#
# 拆分理由（生产级）：
# 1. 故障隔离：任一组崩溃不影响其他组的结论，ctest 能精确定位失败组。
# 2. 并行执行：各组是独立进程，CI 可并行，缩短总时长。
# 3. 进程状态隔离：长驻 socket/线程资源不跨组累积，
#    避免「第 N 组因前 N-1 组的资源残留而失败」的串扰。
#
# 全部组共享同一套 test_framework.hpp 与 main.cpp（注册机制为静态注册，
# 按源文件组合决定实际纳入的用例）。
set(TEST_COMMON_SOURCES
    main.cpp
    test_framework_core.cpp
    env_diagnostic.cpp
)

# 核心逻辑组：框架内核（JSON/信封/Result/WorkerPool）与业务分层。
add_executable(unit_core
    ${TEST_COMMON_SOURCES}
    test_domain.cpp
    test_application.cpp
)
target_link_libraries(unit_core PRIVATE app_lib framework)

# 传输组：五种传输后端与协议编解码。
add_executable(unit_transport
    ${TEST_COMMON_SOURCES}
    test_transport.cpp
    test_net_backend.cpp
)
target_link_libraries(unit_transport PRIVATE app_lib framework)

# 会话组：长连接会话层。
add_executable(unit_session
    ${TEST_COMMON_SOURCES}
    test_session.cpp
)
target_link_libraries(unit_session PRIVATE app_lib framework)

# 服务端会话组：accept、主动推送、断开检测、连接上限。
# 与客户端会话分开：服务端推送通道缺失则整个游戏服务端无法工作，
# 故障必须能独立定位。
add_executable(unit_session_server
    ${TEST_COMMON_SOURCES}
    test_session_server.cpp
)
target_link_libraries(unit_session_server PRIVATE app_lib framework)

# 并发组：L1 并发回归（16×50 压测、资源采样）。
add_executable(unit_concurrency
    ${TEST_COMMON_SOURCES}
    test_worker_pool.cpp
    test_concurrency_l1.cpp
)
target_link_libraries(unit_concurrency PRIVATE app_lib framework)

# 游戏领域组：领域模型（战斗/装备/成长/技能/任务/国战/AOI/寻路）。
add_executable(unit_game_domain
    ${TEST_COMMON_SOURCES}
    test_game_domain.cpp
    test_game_war_quest.cpp
    test_game_aoi_path.cpp
)
target_link_libraries(unit_game_domain PRIVATE app_lib framework game_domain)

# 游戏用例组：应用编排层（意图 → 领域规则 → 通知/持久化标记）。
add_executable(unit_game_application
    ${TEST_COMMON_SOURCES}
    test_game_application.cpp
)
target_link_libraries(unit_game_application PRIVATE app_lib framework game_application game_domain game_server game_protocol)

# 游戏配置组：配置表加载、引用完整性校验与导出产物一致性。
add_executable(unit_game_config
    ${TEST_COMMON_SOURCES}
    test_game_config.cpp
    test_game_config_export.cpp
    test_sqlite_repository.cpp
)
target_link_libraries(unit_game_config PRIVATE app_lib framework game_domain game_infrastructure game_protocol fw_sqlite)

# 服务端组：逻辑帧循环、会话注册表、消息分发。
# 独立成组：服务端逻辑缺陷与协议层缺陷分开定位。
add_executable(unit_game_server
    ${TEST_COMMON_SOURCES}
    test_game_server.cpp
    test_game_server_observability.cpp
    test_movement_system.cpp
)
target_link_libraries(unit_game_server PRIVATE app_lib framework game_server game_domain game_protocol)

# 协议契约组：消息 schema、版本兼容性、帧编解码与输入校验。
# 独立成组：协议是服务端与客户端共享的契约，回归时需要单独定位。
add_executable(unit_game_protocol
    ${TEST_COMMON_SOURCES}
    test_game_protocol.cpp
)
target_link_libraries(unit_game_protocol PRIVATE app_lib framework game_protocol)

# 依赖接入组：SDL2 与 SQLite 的真实运行时验证。
# 技术方案第 2 步「环境验证」的门禁——依赖必须在三平台真正跑起来，
# 而不只是能编译链接。独立成组：依赖问题与业务逻辑问题分开定位。
add_executable(unit_game_dependencies
    ${TEST_COMMON_SOURCES}
    test_game_dependencies.cpp
)
target_link_libraries(unit_game_dependencies PRIVATE app_lib framework fw_sdl2 fw_sqlite)
target_compile_definitions(unit_game_dependencies PRIVATE SDL_MAIN_HANDLED)
# Windows 上 SDL2 是动态库：必须把 DLL 放到可执行文件同目录，
# 否则程序在进入 main 之前就静默退出（无任何错误输出，极难排查）。
deploy_sdl2_runtime(unit_game_dependencies)

# SDL2 客户端组：协议契约、移动预测、输入、会话重连、SDL 渲染与 SDL_mixer。
add_executable(unit_game_client
    ${TEST_COMMON_SOURCES}
    test_game_client.cpp
)
target_link_libraries(unit_game_client PRIVATE game_client game_protocol framework
                      fw_sdl2 fw_sdl2_ttf fw_sdl2_mixer)
deploy_sdl2_runtime(unit_game_client)

# 客户端端到端组：真实服务端 + 真实客户端 App，以及真实 game-client 进程。
add_executable(unit_game_client_process
    ${TEST_COMMON_SOURCES}
    test_game_client_integration.cpp
)
target_link_libraries(unit_game_client_process PRIVATE game_client game_apps game_server
                      game_infrastructure game_domain game_protocol framework)
target_compile_definitions(unit_game_client_process PRIVATE
                          GAME_CLIENT_EXECUTABLE="$<TARGET_FILE:game-client>")
deploy_sdl2_runtime(unit_game_client_process)

# 第 8 步安全验证组：速率限制、IP 连接数、输入校验、token 绑定、心跳超时。
add_executable(unit_game_security
    ${TEST_COMMON_SOURCES}
    test_game_security.cpp
)
target_link_libraries(unit_game_security PRIVATE app_lib framework game_apps game_server
                      game_infrastructure game_domain game_protocol)

# 第 8 步混沌测试组：丢包/延迟/断网/服务端重启/客户端强杀。
add_executable(unit_game_chaos
    ${TEST_COMMON_SOURCES}
    test_game_chaos.cpp
)
target_link_libraries(unit_game_chaos PRIVATE game_client game_apps game_server
                      game_infrastructure game_domain game_protocol framework)
target_compile_definitions(unit_game_chaos PRIVATE
                          GAME_CLIENT_EXECUTABLE="$<TARGET_FILE:game-client>")
deploy_sdl2_runtime(unit_game_chaos)

# 第 9 步运维组：备份恢复演练、schema 迁移、运维 CLI 真实二进制验证。
add_executable(unit_game_ops
    ${TEST_COMMON_SOURCES}
    test_game_ops.cpp
)
target_link_libraries(unit_game_ops PRIVATE game_apps game_server game_infrastructure
                      game_domain game_protocol framework)
target_compile_definitions(unit_game_ops PRIVATE
                          GAME_OPS_TOOL_EXECUTABLE="$<TARGET_FILE:game-ops-tool>")
target_link_libraries(unit_game_ops PRIVATE fw_sqlite)

# 集成组：端到端集成用例。
add_executable(unit_integration
    ${TEST_COMMON_SOURCES}
    test_integration.cpp
)
target_link_libraries(unit_integration PRIVATE app_lib framework)

# 服务端集成组：真实启动服务端，走完连接 -> 握手 -> 登录 -> 移动 -> 断线。
# 独立成组：端到端装配缺陷与单元缺陷分开定位。
add_executable(unit_game_server_integration
    ${TEST_COMMON_SOURCES}
    test_game_server_integration.cpp
)
target_link_libraries(unit_game_server_integration PRIVATE app_lib framework game_apps game_server game_infrastructure game_domain game_protocol)

# 所有组共用同一套编译选项与链接依赖。
foreach(test_target
        unit_core
        unit_transport
        unit_session
        unit_session_server
        unit_concurrency
        unit_game_domain
        unit_game_application
        unit_game_config
        unit_game_protocol
        unit_game_server
        unit_game_security
        unit_game_ops
        unit_game_server_integration
        unit_game_dependencies
        unit_game_client
        unit_game_client
        unit_game_client_process
        unit_game_chaos
        unit_integration)
    # L1 并发回归需要直连 reactor 构造空回调请求（公共 API 做不到）。
    target_include_directories(${test_target} PRIVATE ../framework/src)
    if(WIN32)
        # native_sync.hpp 的 SRWLOCK/CONDITION_VARIABLE 需要 Vista+ 头文件声明
        target_compile_definitions(${test_target} PRIVATE _WIN32_WINNT=0x0A00)
        # L1-4 用 GetProcessMemoryInfo / GetProcessHandleCount 采样资源增长。
        target_link_libraries(${test_target} PRIVATE psapi)
    endif()
    apply_project_warnings(${test_target})
    apply_sanitizers(${test_target})
endforeach()

# stdio RPC 的 helper 子进程：独立目标，不 self-exec 测试二进制。
# ASan/UBSan runtime 下 fork+exec 自身会产生假阳性 SIGSEGV，
# 拆开后 sanitizer job 仍能完整覆盖 stdio:// 协议。
add_executable(stdio_rpc_helper stdio_rpc_helper.cpp)
target_link_libraries(stdio_rpc_helper PRIVATE framework)
if(WIN32)
    target_compile_definitions(stdio_rpc_helper PRIVATE _WIN32_WINNT=0x0A00)
endif()
apply_project_warnings(stdio_rpc_helper)
apply_sanitizers(stdio_rpc_helper)

# ---- ctest 注册 ----
# 双后端验证：传输与会话组在 native/asio 两种网络后端下各跑一遍，
# 保证「可插拔后端」不是纸面抽象。
#
# 所有测试通过 cmake/run_tests.cmake 包装执行：它能区分「真实断言失败」
# 与「进程被环境因素终止（第三方 DLL 注入导致）」，前者立即失败、后者重试。
# CI（干净环境）不会触发重试路径，信号与直接执行完全一致。
set(RUN_TESTS_SCRIPT ${CMAKE_SOURCE_DIR}/cmake/run_tests.cmake)

# 注册一个带重试保护的测试。
# 用法：add_robust_test(<ctest 名> <target 名> <传给测试二进制的参数...>)
function(add_robust_test test_name binary)
    add_test(NAME ${test_name}
             COMMAND ${CMAKE_COMMAND}
                     -DTEST_BINARY=$<TARGET_FILE:${binary}>
                     "-DTEST_ARGS=${ARGN}"
                     -DTEST_NAME_HASH=${test_name}
                     -P ${RUN_TESTS_SCRIPT})
endfunction()

# generator expression（$<TARGET_FILE:...>）不能通过函数实参展开，
# 因此各测试显式注册，避免 TARGET_FILE 在参数求值时为空。
macro(register_robust_test test_name binary)
    add_test(NAME ${test_name}
             COMMAND ${CMAKE_COMMAND}
                     -DTEST_BINARY=$<TARGET_FILE:${binary}>
                     "-DTEST_ARGS=${ARGN}"
                     -DTEST_NAME_HASH=${test_name}
                     -P ${RUN_TESTS_SCRIPT})
endmacro()

foreach(backend native asio)
    if(backend STREQUAL "asio")
        set(backend_arg --net-backend=asio)
    else()
        set(backend_arg --net-backend=native)
    endif()
    register_robust_test(unit_transport_${backend} unit_transport
                         ${backend_arg} --stdio-helper=$<TARGET_FILE:stdio_rpc_helper>)
    register_robust_test(unit_session_server_${backend} unit_session_server
                         ${backend_arg} --stdio-helper=$<TARGET_FILE:stdio_rpc_helper>)
    register_robust_test(unit_session_${backend} unit_session
                         ${backend_arg} --stdio-helper=$<TARGET_FILE:stdio_rpc_helper>)
endforeach()

register_robust_test(unit_core unit_core --stdio-helper=$<TARGET_FILE:stdio_rpc_helper>)
register_robust_test(unit_concurrency unit_concurrency --stdio-helper=$<TARGET_FILE:stdio_rpc_helper>)
register_robust_test(unit_game_domain unit_game_domain --stdio-helper=$<TARGET_FILE:stdio_rpc_helper>)
register_robust_test(unit_game_application unit_game_application --stdio-helper=$<TARGET_FILE:stdio_rpc_helper>)
register_robust_test(unit_game_config unit_game_config --stdio-helper=$<TARGET_FILE:stdio_rpc_helper>)
register_robust_test(unit_game_protocol unit_game_protocol --stdio-helper=$<TARGET_FILE:stdio_rpc_helper>)
register_robust_test(unit_game_server unit_game_server --stdio-helper=$<TARGET_FILE:stdio_rpc_helper>)
register_robust_test(unit_game_server_integration unit_game_server_integration --stdio-helper=$<TARGET_FILE:stdio_rpc_helper>)
register_robust_test(unit_game_security unit_game_security --stdio-helper=$<TARGET_FILE:stdio_rpc_helper>)
register_robust_test(unit_game_ops unit_game_ops --stdio-helper=$<TARGET_FILE:stdio_rpc_helper>)
register_robust_test(unit_game_dependencies unit_game_dependencies --stdio-helper=$<TARGET_FILE:stdio_rpc_helper>)
register_robust_test(unit_game_client unit_game_client --stdio-helper=$<TARGET_FILE:stdio_rpc_helper>)
register_robust_test(unit_game_client_process unit_game_client_process --stdio-helper=$<TARGET_FILE:stdio_rpc_helper>)
register_robust_test(unit_game_chaos unit_game_chaos --stdio-helper=$<TARGET_FILE:stdio_rpc_helper>)

# 第 8 步容量门禁：500 人同屏 15 秒冒烟（完整 30 分钟用 tools/capacity_gate.sh）。
# 探针用单线程 poll 复用驱动 500 连接，验证 tick P99 < 16.6ms、广播 P99 < 50ms。
add_test(NAME capacity_500_players
         COMMAND $<TARGET_FILE:game-capacity-probe> --players 500 --duration 15 --moves 1)
set_tests_properties(capacity_500_players PROPERTIES TIMEOUT 180)
register_robust_test(unit_integration unit_integration --stdio-helper=$<TARGET_FILE:stdio_rpc_helper>)

# 传输与并发组涉及真实 socket 与 16×50 压测，给足超时（含重试余量）。
set_tests_properties(unit_transport_native unit_transport_asio PROPERTIES TIMEOUT 600)
set_tests_properties(unit_concurrency PROPERTIES TIMEOUT 600)
set_tests_properties(unit_game_client_process PROPERTIES TIMEOUT 180)
set_tests_properties(unit_game_chaos PROPERTIES TIMEOUT 300)
set_tests_properties(unit_game_ops PROPERTIES TIMEOUT 180)

# 短时稳定性探针：仅 Linux 编译（依赖 /proc 采样），CI stability job 在 Ubuntu 跑。
# 不注册为 add_test，避免常规 ctest 被压测拖慢；由 tools/stability_gate.sh 驱动。
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(stability_probe stability_probe.cpp)
    target_link_libraries(stability_probe PRIVATE framework)
    apply_project_warnings(stability_probe)
    apply_sanitizers(stability_probe)
endif()
