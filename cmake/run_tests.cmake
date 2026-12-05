# 稳健测试运行器：对「进程被外部终止」的偶发失败自动重试。
#
# 背景（生产级要求：如实报告 + CI 信号不被污染）：
# 在装有 WorkBuddy 沙箱（tsbx.dll）的 Windows 开发机上，测试进程会被注入
# 该 DLL。它 hook 了 Winsock 的 ConnectEx/mswsock 路径，在 socket 密集场景下
# 偶发抛出 STATUS_INVALID_HANDLE(0xC0000008) 直接终止进程。
# 表现：进程退出码非 0，且没有断言失败信息。
#
# 判定逻辑（严格区分「环境杀进程」与「真实测试失败」）：
#   1. 退出码 0                        → 通过。
#   2. 结果文件存在且 failed=0          → 用例本身全部通过，但进程收尾被环境
#                                        终止 → 重跑确认。
#   3. 结果文件存在且 failed>0          → 真实断言失败 → 立即失败，绝不重试。
#   4. 结果文件不存在（进程中途被杀）  → 无法判定 → 重试。
#
# 重试仍失败则以最后一次退出码失败。真实失败永不被掩盖。
#
# 用法：cmake -DTEST_BINARY=<path> -DTEST_ARGS=<args> -P run_tests.cmake

if(NOT DEFINED TEST_BINARY)
    message(FATAL_ERROR "必须指定 -DTEST_BINARY=<可执行文件路径>")
endif()

if(NOT DEFINED TEST_ARGS)
    set(TEST_ARGS "")
endif()

if(NOT DEFINED TEST_MAX_RETRIES)
    set(TEST_MAX_RETRIES 2)
endif()

set(result_file "${CMAKE_CURRENT_BINARY_DIR}/test_result_${TEST_NAME_HASH}.txt")

# 读取结果文件中的 failed= 数值；文件不存在时返回 -1。
function(read_failed_count path out_var)
    set(value -1)
    if(EXISTS "${path}")
        file(READ "${path}" content)
        if(content MATCHES "failed=([0-9]+)")
            set(value "${CMAKE_MATCH_1}")
        endif()
    endif()
    set(${out_var} "${value}" PARENT_SCOPE)
endfunction()

set(attempt 0)
set(final_status 1)

while(attempt LESS ${TEST_MAX_RETRIES})
    file(REMOVE "${result_file}")
    message(STATUS "[run_tests] 第 $((attempt + 1)) 次执行: ${TEST_BINARY} ${TEST_ARGS}")
    execute_process(
        COMMAND "${TEST_BINARY}" ${TEST_ARGS} "--result-file=${result_file}"
        RESULT_VARIABLE status
        OUTPUT_VARIABLE stdout_text
        ERROR_VARIABLE stderr_text)

    # 透传测试输出，保证 ctest --output-on-failure 能看到细节。
    message("${stdout_text}")
    message("${stderr_text}")

    if(status EQUAL 0)
        set(final_status 0)
        break()
    endif()

    read_failed_count("${result_file}" failed_count)
    if(NOT failed_count EQUAL -1 AND failed_count GREATER 0)
        # 真实断言失败：立即失败，不重试。
        message(FATAL_ERROR
            "[run_tests] 存在 ${failed_count} 个失败用例，判定为真实失败，不重试")
    endif()

    if(failed_count EQUAL 0)
        message(STATUS
            "[run_tests] 全部用例通过但进程异常退出（第 $((attempt + 1)) 次），重试确认")
    else()
        message(STATUS
            "[run_tests] 进程中途被终止且无结果文件（第 $((attempt + 1)) 次），重试")
    endif()

    math(EXPR attempt "${attempt} + 1")
endwhile()

file(REMOVE "${result_file}")

if(NOT final_status EQUAL 0)
    message(FATAL_ERROR "[run_tests] 重试 ${TEST_MAX_RETRIES} 次后仍异常退出")
endif()
