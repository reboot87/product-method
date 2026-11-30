#!/usr/bin/env bash
# POSIX/Linux 实机验证：native / asio 双后端 + 两种编译期默认。
# 用法：在 WSL 发行版终端里执行
#   bash tools/verify_linux.sh
# 脚本自带证据输出，最后一行打印 ALL_PASS 或 FAILED。
set -uo pipefail

cd "$(dirname "$0")/.." || exit 1
ROOT="$PWD"
FAIL=0

# CMake 可执行文件：默认取 PATH，也可由 CMAKE_BIN 指定（WSL 自带版本过旧时用）
CMAKE_BIN="${CMAKE_BIN:-cmake}"
CTEST_BIN="${CTEST_BIN:-ctest}"

log() { printf '\n===== %s =====\n' "$*"; }
run() {
    log "$*"
    "$@"
    local rc=$?
    if [ "$rc" -ne 0 ]; then
        printf '[FAILED] %s (exit=%d)\n' "$*" "$rc"
        FAIL=1
    else
        printf '[OK] %s\n' "$*"
    fi
    return "$rc"
}

printf 'root=%s\n' "$ROOT"
printf 'compiler=%s\n' "$(g++ --version | head -1)"
printf 'cmake=%s\n' "$("$CMAKE_BIN" --version | head -1)"
printf 'ninja=%s\n' "$(ninja --version)"

# 1) 编译期默认 native（运行期两条后端都跑）
run "$CMAKE_BIN" -S "$ROOT" -B "$ROOT/build/linux-native" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DFW_NET_BACKEND=native
if [ "$FAIL" -eq 0 ]; then
    run "$CMAKE_BIN" --build "$ROOT/build/linux-native" -j "$(nproc)"
fi
if [ "$FAIL" -eq 0 ]; then
    run "$CTEST_BIN" --test-dir "$ROOT/build/linux-native" --output-on-failure
fi

# 2) 编译期默认 asio（运行期两条后端都跑）
run "$CMAKE_BIN" -S "$ROOT" -B "$ROOT/build/linux-asio" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DFW_NET_BACKEND=asio
if [ "$FAIL" -eq 0 ]; then
    run "$CMAKE_BIN" --build "$ROOT/build/linux-asio" -j "$(nproc)"
fi
if [ "$FAIL" -eq 0 ]; then
    run "$CTEST_BIN" --test-dir "$ROOT/build/linux-asio" --output-on-failure
fi

log "RESULT"
if [ "$FAIL" -eq 0 ]; then
    printf 'ALL_PASS\n'
    exit 0
fi
printf 'FAILED\n'
exit 1
