#!/usr/bin/env bash
# 500 人同屏容量门禁（方案 2.2 / 6.1）。
#
# 验收口径：
#   * tick P99 < 16.6ms（超预算帧 ≤ 1%）
#   * 广播 P99 < 50ms（超预算帧 ≤ 1%）
#   * 零崩溃、零失败帧、500 人全部登录
#
# 用法：
#   bash tools/capacity_gate.sh                       # 默认 500 人 30 秒（CI 冒烟）
#   bash tools/capacity_gate.sh --duration 1800       # 完整 30 分钟验收
#   bash tools/capacity_gate.sh --players 500 --duration 60 --moves 1
set -uo pipefail

cd "$(dirname "$0")/.." || exit 1
ROOT="$PWD"

PROBE="$ROOT/build/release/bin/game-capacity-probe"
if [[ ! -x "$PROBE" ]] && [[ ! -x "$PROBE.exe" ]]; then
    printf '[FAILED] 找不到 game-capacity-probe，请先构建 release\n'
    exit 2
fi

PLAYERS=500
DURATION=30
MOVES=1
while [[ $# -gt 0 ]]; do
    case "$1" in
        --players)  PLAYERS="$2"; shift 2 ;;
        --duration) DURATION="$2"; shift 2 ;;
        --moves)    MOVES="$2"; shift 2 ;;
        *) printf '未知参数: %s\n' "$1"; exit 2 ;;
    esac
done

printf '容量门禁: players=%s duration=%ss moves=%s/s\n' "$PLAYERS" "$DURATION" "$MOVES"
REPORT="$ROOT/build/capacity-report.json"
"$PROBE" --players "$PLAYERS" --duration "$DURATION" --moves "$MOVES" > "$REPORT"
RC=$?
cat "$REPORT"

if [[ "$RC" -ne 0 ]]; then
    printf '\n[FAILED] 容量门禁未达标（exit=%d）\n' "$RC"
    exit 1
fi
printf '\nALL_PASS: 500 人同屏容量达标\n'
exit 0
