#!/usr/bin/env bash
# Schema 迁移与回滚：每次发布附带的版本化迁移入口。
#
# 用法：
#   bash tools/schema_migrate.sh --db <存档> [--tool <game-ops-tool>] [--expect <版本>]
#
# 当前 schema 版本由 game/infrastructure/constants.hpp 的 kCurrentSchemaVersion 定义，
# 仓储打开数据库时自动按序执行迁移（幂等）。本脚本做三件事：
#   1. 迁移前记录当前版本到 schema_history.log；
#   2. 调用真实工具执行迁移；
#   3. 迁移后校验版本，并追加审计行（时间、版本、git sha）。
#
# 失败语义：迁移失败立即非零退出，存档不会被改写为半迁移状态——
# SQLite 迁移在仓储内部按版本顺序执行，每步是独立事务。
#
# 版本回滚：schema 本身没有 down 迁移（数据兼容优先）；
# 需要回退时先用 rollback.sh 从部署前备份恢复存档，
# 旧版本二进制自然读到旧 schema。这是「备份即回滚」策略。
set -euo pipefail

script_dir="$(cd "$(dirname "$0")" && pwd)"
repo_root="$(cd "$script_dir/.." && pwd)"

DB=""
TOOL="$repo_root/build/release/bin/game-ops-tool"
EXPECT=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        --db)     DB="$2"; shift 2 ;;
        --tool)   TOOL="$2"; shift 2 ;;
        --expect) EXPECT="$2"; shift 2 ;;
        *) printf '未知参数: %s\n' "$1" >&2; exit 2 ;;
    esac
done
if [[ -z "$DB" ]]; then
    printf '必须指定 --db\n' >&2
    exit 2
fi
if [[ ! -f "$TOOL" && ! -f "$TOOL.exe" ]]; then
    printf '[FAILED] game-ops-tool 不存在: %s\n' "$TOOL" >&2
    exit 2
fi
if [[ -f "$TOOL.exe" ]]; then TOOL="$TOOL.exe"; fi

HISTORY="$(dirname "$DB")/schema_history.log"
BEFORE="$("$TOOL" inspect --db "$DB" 2>/dev/null | grep -o 'schema_version=[0-9]*' | cut -d= -f2 || printf 0)"

"$TOOL" migrate --db "$DB"
AFTER="$("$TOOL" inspect --db "$DB" | grep -o 'schema_version=[0-9]*' | cut -d= -f2)"

if [[ -n "$EXPECT" && "$AFTER" != "$EXPECT" ]]; then
    printf '[FAILED] schema 版本不符: expect=%s actual=%s\n' "$EXPECT" "$AFTER" >&2
    exit 1
fi

printf '%s schema %s -> %s git=%s db=%s\n' \
    "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$BEFORE" "$AFTER" \
    "$(git -C "$repo_root" rev-parse --short HEAD 2>/dev/null || printf unknown)" "$DB" \
    >> "$HISTORY"
printf '[MIGRATE_OK] %s -> %s (history: %s)\n' "$BEFORE" "$AFTER" "$HISTORY"
