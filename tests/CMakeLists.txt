add_executable(unit_tests
    main.cpp
    test_framework.cpp
    test_domain.cpp
    test_application.cpp
    test_integration.cpp
    test_transport.cpp
    test_net_backend.cpp
)
target_link_libraries(unit_tests PRIVATE app_lib framework)
if(WIN32)
    # native_sync.hpp 的 SRWLOCK/CONDITION_VARIABLE 需要 Vista+ 头文件声明
    target_compile_definitions(unit_tests PRIVATE _WIN32_WINNT=0x0A00)
endif()
apply_project_warnings(unit_tests)
apply_sanitizers(unit_tests)

add_test(NAME unit_tests COMMAND unit_tests)
# 同一套验收在两种网络后端下各跑一遍，保证可插拔不是纸面抽象。
add_test(NAME unit_tests_asio COMMAND unit_tests --net-backend=asio)
set_tests_properties(unit_tests unit_tests_asio PROPERTIES TIMEOUT 300)
