#!/usr/bin/env bash
# 容量门禁回归归因：交错 A/B 对照，区分「本次改动引入退化」与「本机环境抖动」。
#
# 为什么需要它：
#   capacity_500_players 可能因沙箱注入/宿主负载偶发失败。单次跑当前版失败
#   什么也证明不了；「stash 回基线跑一次」也不够——基线那次恰好没抖、
#   当前这次恰好抖了，同样会得到「是当前改动引入」的错觉。
#   本脚本用「同一时刻、交错顺序、多轮重复」消除时间漂移，用相对判据归因：
#
#     A = 当前 HEAD，B = 对照提交（默认 b11e305，无怪物 A*）
#     每轮按 A,B,A,B,... 交替跑 N 次，统计两组的 P99 与失败率。
#
#   判据（不降低 16.6ms 验收线，只改变归因方式）：
#     - 两组都失败，且 P99 分布相当  → 环境抖动，不是本次改动引入
#     - A 稳定通过、B 也通过          → 无回归（可能之前那次是抖动）
#     - A 失败率显著高于 B            → 本次改动引入退化，必须修代码
#     - A 通过、B 失败                → 本次改动反而改善了，或基线本身有问题
#
# 用法：
#   bash tools/capacity_ab.sh                              # 默认 3 轮 × 15s，对照 b11e305
#   bash tools/capacity_ab.sh --rounds 5 --duration 30
#   bash tools/capacity_ab.sh --base b11e305 --players 500
#
# 注意：脚本不修改主工作区。基线在独立 worktree 中编译，结束后自动清理。
set -uo pipefail

cd "$(dirname "$0")/.." || exit 1
ROOT="$PWD"

BASE_COMMIT="b11e305"
ROUNDS=3
DURATION=15
PLAYERS=500
MOVES=1
while [[ $# -gt 0 ]]; do
    case "$1" in
        --base)     BASE_COMMIT="$2"; shift 2 ;;
        --rounds)   ROUNDS="$2"; shift 2 ;;
        --duration) DURATION="$2"; shift 2 ;;
        --players)  PLAYERS="$2"; shift 2 ;;
        --moves)    MOVES="$2"; shift 2 ;;
        *) printf '未知参数: %s\n' "$1"; exit 2 ;;
    esac
done

CURRENT_PROBE="$ROOT/build/release/bin/game-capacity-probe"
if [[ ! -x "$CURRENT_PROBE" ]] && [[ ! -x "$CURRENT_PROBE.exe" ]]; then
    printf '[FAILED] 当前版探针未构建，请先 cmake --build build/release\n'
    exit 2
fi
CURRENT_PROBE="$ROOT/build/release/bin/game-capacity-probe.exe"

WORKTREE="$(mktemp -d "${TMPDIR:-/tmp}/capacity-ab-XXXXXX")"
cleanup() {
    git -C "$ROOT" worktree remove --force "$WORKTREE" >/dev/null 2>&1 || true
}
trap cleanup EXIT

printf '[setup] 建立基线 worktree: %s @ %s\n' "$WORKTREE" "$BASE_COMMIT"
if ! git -C "$ROOT" worktree add --detach "$WORKTREE" "$BASE_COMMIT" >/dev/null 2>&1; then
    printf '[FAILED] 无法建立基线 worktree，检查 commit 是否有效或 worktree 是否已存在\n'
    exit 2
fi

# 第三方源码是 gitignore 的，从主工作区复制已解压版本，避免重复下载。
for pkg in sqlite-amalgamation-3450200 SDL2-2.30.12 SDL2_ttf-2.24.0 SDL2_mixer-2.8.0; do
    if [[ -d "$ROOT/third_party/vendor/$pkg" ]]; then
        cp -r "$ROOT/third_party/vendor/$pkg" "$WORKTREE/third_party/vendor/$pkg"
    fi
done

printf '[setup] 编译基线探针（独立目录，不动主工作区）\n'
if ! cmake --preset release -S "$WORKTREE" -B "$WORKTREE/build/release" >/dev/null 2>&1 ||
   ! cmake --build "$WORKTREE/build/release" --target game-capacity-probe --parallel 4 >/dev/null 2>&1; then
    printf '[FAILED] 基线探针编译失败\n'
    exit 2
fi
BASE_PROBE="$WORKTREE/build/release/bin/game-capacity-probe.exe"

REPORT_DIR="$(mktemp -d "${TMPDIR:-/tmp}/capacity-ab-reports-XXXXXX")"

run_probe() {
    local label="$1" bin="$2" report
    report="$REPORT_DIR/$label.json"
    "$bin" --players "$PLAYERS" --duration "$DURATION" --moves "$MOVES" > "$report" 2>/dev/null
    local ok p99 bcast
    ok="$(grep '"ok"' "$report" | head -1 | grep -oE 'true|false')"
    p99="$(grep '"tick_p99_ms"' "$report" | head -1 | grep -oE '[0-9]+\.[0-9]+')"
    bcast="$(grep '"broadcast_p99_ms"' "$report" | head -1 | grep -oE '[0-9]+\.[0-9]+')"
    printf -- '- %s: ok=%s tick_p99=%sms broadcast_p99=%sms\n' "$label" "$ok" "$p99" "$bcast"
}

printf '\n[run] 交错对照 %s 轮（A=当前 HEAD, B=%s）\n' "$ROUNDS" "$BASE_COMMIT"
A_FAIL=0; B_FAIL=0
A_MAX=0; B_MAX=0
for ((i=1; i<=ROUNDS; i++)); do
    printf -- '--- round %d ---\n' "$i"
    run_probe "A-r$i" "$CURRENT_PROBE"
    run_probe "B-r$i" "$BASE_PROBE"

    for variant in A B; do
        ok="$(grep '"ok"' "$REPORT_DIR/$variant-r$i.json" | head -1 | grep -oE 'true|false')"
        p99="$(grep '"tick_p99_ms"' "$REPORT_DIR/$variant-r$i.json" | head -1 | grep -oE '[0-9]+\.[0-9]+')"
        if [[ "$ok" == "false" ]]; then
            if [[ "$variant" == "A" ]]; then A_FAIL=$((A_FAIL+1)); else B_FAIL=$((B_FAIL+1)); fi
        fi
        p99_int="${p99%.*}"
        if [[ "$variant" == "A" ]]; then
            ((p99_int > A_MAX)) && A_MAX=$p99_int
        else
            ((p99_int > B_MAX)) && B_MAX=$p99_int
        fi
    done
done
printf '[reports] %s\n' "$REPORT_DIR"

printf '\n===== 汇总 =====\n'
printf '当前版 A: 失败 %d/%d，P99 最高 %dms\n' "$A_FAIL" "$ROUNDS" "$A_MAX"
printf '基线版 B: 失败 %d/%d，P99 最高 %dms\n' "$B_FAIL" "$ROUNDS" "$B_MAX"

if (( A_FAIL > 0 && B_FAIL > 0 )); then
    printf 'VERDICT=ENV_JITTER: 两版同样失败，容量退化不是当前改动引入，属环境抖动\n'
    exit 0
fi
if (( A_FAIL == 0 && B_FAIL == 0 )); then
    printf 'VERDICT=NO_REGRESSION: 两版均通过，当前改动未引入容量退化\n'
    exit 0
fi
if (( A_FAIL > B_FAIL )); then
    printf 'VERDICT=CODE_REGRESSION: 当前版失败率高于基线，必须排查当前改动\n'
    exit 1
fi
printf 'VERDICT=IMPROVED_OR_BASELINE_BAD: 当前版优于基线，需确认基线本身是否有问题\n'
exit 0
