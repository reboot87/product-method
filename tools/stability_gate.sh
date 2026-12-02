#!/usr/bin/env bash
# 短时稳定性门禁：native / asio 双后端各跑一轮并发请求，
# 检查零失败 + fd/线程/RSS 无明显增长。末尾打印 ALL_PASS 或 FAILED。
# 用法：bash tools/stability_gate.sh [--duration 30] [--requests 5000] [--probe PATH]
set -uo pipefail

cd "$(dirname "$0")/.." || exit 1
ROOT="$PWD"

PROBE="$ROOT/build/release/bin/stability_probe"
DURATION=30
REQUESTS=5000

while [[ $# -gt 0 ]]; do
    case "$1" in
        --duration) DURATION="$2"; shift 2 ;;
        --requests) REQUESTS="$2"; shift 2 ;;
        --probe)    PROBE="$2"; shift 2 ;;
        *) printf '未知参数: %s\n' "$1"; exit 2 ;;
    esac
done

if [[ ! -x "$PROBE" ]]; then
    printf '[FAILED] 找不到 stability_probe: %s\n' "$PROBE"
    printf '请先 cmake --preset release && cmake --build --preset release\n'
    exit 2
fi

printf 'probe=%s duration=%ss requests=%s\n' "$PROBE" "$DURATION" "$REQUESTS"

FAIL=0
PORT=19100
for BACKEND in native asio; do
    printf '\n===== stability: %s (port=%d) =====\n' "$BACKEND" "$PORT"
    "$PROBE" --backend="$BACKEND" --duration="$DURATION" \
             --requests="$REQUESTS" --port="$PORT"
    RC=$?
    if [[ "$RC" -ne 0 ]]; then
        printf '[FAILED] %s (exit=%d)\n' "$BACKEND" "$RC"
        FAIL=1
    else
        printf '[OK] %s\n' "$BACKEND"
    fi
    PORT=$((PORT + 1))
done

printf '\n===== RESULT =====\n'
if [[ "$FAIL" -eq 0 ]]; then
    printf 'ALL_PASS\n'
    exit 0
fi
printf 'FAILED\n'
exit 1
