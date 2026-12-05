add_executable(unit_tests
    main.cpp
    test_framework.cpp
    test_domain.cpp
    test_application.cpp
    test_integration.cpp
    test_transport.cpp
    test_net_backend.cpp
    test_session.cpp
    test_concurrency_l1.cpp
)
target_link_libraries(unit_tests PRIVATE app_lib framework)
# L1 并发回归需要直连 reactor 构造空回调请求（公共 API 做不到）。
target_include_directories(unit_tests PRIVATE ../framework/src)
if(WIN32)
    # native_sync.hpp 的 SRWLOCK/CONDITION_VARIABLE 需要 Vista+ 头文件声明
    target_compile_definitions(unit_tests PRIVATE _WIN32_WINNT=0x0A00)
    # L1-4 用 GetProcessMemoryInfo / GetProcessHandleCount 采样资源增长。
    target_link_libraries(unit_tests PRIVATE psapi)
endif()
apply_project_warnings(unit_tests)
apply_sanitizers(unit_tests)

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

add_test(NAME unit_tests COMMAND unit_tests --stdio-helper=$<TARGET_FILE:stdio_rpc_helper>)
# 同一套验收在两种网络后端下各跑一遍，保证可插拔不是纸面抽象。
add_test(NAME unit_tests_asio COMMAND unit_tests --net-backend=asio --stdio-helper=$<TARGET_FILE:stdio_rpc_helper>)
set_tests_properties(unit_tests unit_tests_asio PROPERTIES TIMEOUT 300)

# 短时稳定性探针：仅 Linux 编译（依赖 /proc 采样），CI stability job 在 Ubuntu 跑。
# 不注册为 add_test，避免常规 ctest 被压测拖慢；由 tools/stability_gate.sh 驱动。
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(stability_probe stability_probe.cpp)
    target_link_libraries(stability_probe PRIVATE framework)
    apply_project_warnings(stability_probe)
    apply_sanitizers(stability_probe)
endif()
