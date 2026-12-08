#!/usr/bin/env bash
# 备份恢复演练（方案 6.3「每日自动备份与恢复演练」）。
#
# 用法：
#   bash tools/backup_restore_drill.sh [构建目录]
#
# 演练流程（全部使用真实二进制与真实文件库）：
#   1. 用容量探针以 --seed-only 生成带 N 个玩家的存档；
#   2. game-ops-tool backup 生成备份并校验；
#   3. 模拟误删：把存档里的 players 表删掉（用 C++ 演练测试覆盖此步，
#      脚本层改用「备份恢复到新路径」验证恢复产物可用）；
#   4. game-ops-tool restore 把备份恢复到新库，inspect 比对玩家数；
#   5. 坏备份必须被拒绝，且不破坏目标库。
#
# 退出码 0 = 演练通过；非 0 = 演练失败（禁止静默跳过）。
set -euo pipefail

script_dir="$(cd "$(dirname "$0")" && pwd)"
repo_root="$(cd "$script_dir/.." && pwd)"
BUILD="${1:-$repo_root/build/release}"
BIN="$BUILD/bin"
WORK="$repo_root/build/restore-drill"
PROBE="$BIN/game-capacity-probe"
TOOL="$BIN/game-ops-tool"
if [[ -f "$PROBE.exe" ]]; then PROBE="$PROBE.exe"; fi
if [[ -f "$TOOL.exe" ]]; then TOOL="$TOOL.exe"; fi

for bin in "$PROBE" "$TOOL"; do
    [[ -f "$bin" ]] || { printf '[FAILED] 缺少二进制: %s\n' "$bin" >&2; exit 2; }
done

rm -rf "$WORK"
mkdir -p "$WORK"
DB="$WORK/game.db"
BACKUP="$WORK/game.db.bak"
RESTORED="$WORK/restored.db"

echo "--- 1. 生成带玩家数据的存档 ---"
"$PROBE" --seed-only 1 --players 12 --duration 2 --db "$DB" > "$WORK/seed.log"
cat "$WORK/seed.log"
ORIGINAL_PLAYERS="$("$TOOL" inspect --db "$DB" | grep -o 'players=[0-9]*' | cut -d= -f2)"
[[ "$ORIGINAL_PLAYERS" -ge 12 ]] || {
    printf '[FAILED] 存档玩家数不足: %s\n' "$ORIGINAL_PLAYERS" >&2
    exit 1
}

echo "--- 2. 在线备份 ---"
"$TOOL" backup --db "$DB" --to "$BACKUP"
[[ -f "$BACKUP" ]]

echo "--- 3. 恢复到新路径并比对 ---"
"$TOOL" restore --db "$RESTORED" --from "$BACKUP"
RESTORED_PLAYERS="$("$TOOL" inspect --db "$RESTORED" | grep -o 'players=[0-9]*' | cut -d= -f2)"
[[ "$RESTORED_PLAYERS" == "$ORIGINAL_PLAYERS" ]] || {
    printf '[FAILED] 恢复后玩家数不一致: %s != %s\n' "$RESTORED_PLAYERS" "$ORIGINAL_PLAYERS" >&2
    exit 1
}

echo "--- 4. 坏备份拒绝恢复 ---"
printf 'not a sqlite database' > "$WORK/corrupt.db"
if "$TOOL" restore --db "$RESTORED" --from "$WORK/corrupt.db" > "$WORK/corrupt.log" 2>&1; then
    printf '[FAILED] 坏备份未被拒绝\n' >&2
    exit 1
fi
# 目标库未被坏备份破坏。
AFTER="$("$TOOL" inspect --db "$RESTORED" | grep -o 'players=[0-9]*' | cut -d= -f2)"
[[ "$AFTER" == "$ORIGINAL_PLAYERS" ]] || {
    printf '[FAILED] 坏备份恢复了目标库\n' >&2
    exit 1
}

printf '[DRILL_OK] players=%s backup=%s restored=%s\n' \
    "$ORIGINAL_PLAYERS" "$BACKUP" "$RESTORED"
