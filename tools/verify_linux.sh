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

# ctest --test-dir 是 CMake 3.21+ 才有的选项。WSL 20.04 自带 3.16 时
# 该选项被忽略，ctest 会在当前目录运行并输出 "No tests were found"，
# 但退出码仍是 0——必须同时降级调用方式并拦截这个假阳性。
CTEST_MAJOR=3
CTEST_MINOR=0
read -r CTEST_MAJOR CTEST_MINOR <<<"$("$CTEST_BIN" --version | \
    sed -n '1s/.* \([0-9][0-9]*\)\.\([0-9][0-9]*\).*/\1 \2/p')" || true
CTEST_MAJOR=${CTEST_MAJOR:-3}
CTEST_MINOR=${CTEST_MINOR:-0}
CTEST_HAS_TEST_DIR=0
if (( CTEST_MAJOR > 3 || (CTEST_MAJOR == 3 && CTEST_MINOR >= 21) )); then
    CTEST_HAS_TEST_DIR=1
fi

run_ctest() {
    local dir="$1"
    shift
    local out
    out="$(mktemp)"
    local rc=0
    log "ctest ($dir): $*"
    if (( CTEST_HAS_TEST_DIR )); then
        "$CTEST_BIN" --test-dir "$dir" --output-on-failure "$@" >"$out" 2>&1
        rc=$?
    else
        (cd "$dir" && "$CTEST_BIN" --output-on-failure "$@") >"$out" 2>&1
        rc=$?
    fi
    cat "$out"
    if grep -q 'No tests were found' "$out"; then
        printf '[FAILED] ctest 在构建目录中未发现任何测试（拒绝假阳性）\n'
        FAIL=1
        rc=1
    elif [ "$rc" -ne 0 ]; then
        printf '[FAILED] ctest (exit=%d)\n' "$rc"
        FAIL=1
    else
        printf '[OK] ctest\n'
    fi
    rm -f "$out"
    return "$rc"
}

printf 'root=%s\n' "$ROOT"
printf 'compiler=%s\n' "$(g++ --version | head -1)"
printf 'cmake=%s\n' "$("$CMAKE_BIN" --version | head -1)"
printf 'ninja=%s\n' "$(ninja --version)"
printf 'ctest=%s.%s (test-dir=%s)\n' "$CTEST_MAJOR" "$CTEST_MINOR" "$CTEST_HAS_TEST_DIR"

# 1) 编译期默认 native（运行期两条后端都跑）
run "$CMAKE_BIN" -S "$ROOT" -B "$ROOT/build/linux-native" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DFW_NET_BACKEND=native
if [ "$FAIL" -eq 0 ]; then
    run "$CMAKE_BIN" --build "$ROOT/build/linux-native" -j "$(nproc)"
fi
if [ "$FAIL" -eq 0 ]; then
    run_ctest "$ROOT/build/linux-native"
fi

# 2) 编译期默认 asio（运行期两条后端都跑）
run "$CMAKE_BIN" -S "$ROOT" -B "$ROOT/build/linux-asio" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DFW_NET_BACKEND=asio
if [ "$FAIL" -eq 0 ]; then
    run "$CMAKE_BIN" --build "$ROOT/build/linux-asio" -j "$(nproc)"
fi
if [ "$FAIL" -eq 0 ]; then
    run_ctest "$ROOT/build/linux-asio"
fi

log "RESULT"
if [ "$FAIL" -eq 0 ]; then
    printf 'ALL_PASS\n'
    exit 0
fi
printf 'FAILED\n'
exit 1
