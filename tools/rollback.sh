#!/usr/bin/env bash
# 版本回滚：把 current 切回上一个健康版本，并从部署前备份恢复存档。
#
# 用法：
#   bash tools/rollback.sh [--root <发布根目录>] [--to <目标版本>] [--data <restore|keep>]
#
# 默认：root=<仓库>/build/deploy-root，目标=current 的上一个版本，
#       data=restore（恢复到目标版本部署前的备份；keep 表示保留当前数据）。
#
# 安全约束：
#   * 只允许回滚到存在的、校验通过的版本目录；
#   * 恢复存档前先校验备份完整性（game-ops-tool restore 内部保证）；
#   * 回滚是破坏性操作，默认从备份恢复数据，避免把新版本产生的数据带回旧 schema。
set -euo pipefail

script_dir="$(cd "$(dirname "$0")" && pwd)"
repo_root="$(cd "$script_dir/.." && pwd)"
source "$script_dir/release_common.sh"

ROOT="$repo_root/build/deploy-root"
TARGET=""
DATA_MODE="restore"
while [[ $# -gt 0 ]]; do
    case "$1" in
        --root) ROOT="$2"; shift 2 ;;
        --to)   TARGET="$2"; shift 2 ;;
        --data) DATA_MODE="$2"; shift 2 ;;
        *) printf '未知参数: %s\n' "$1" >&2; exit 2 ;;
    esac
done

CURRENT="$(release_current_version "$ROOT")"
if [[ -z "$CURRENT" ]]; then
    printf '[FAILED] 当前没有生效版本\n' >&2
    exit 2
fi
if [[ -z "$TARGET" ]]; then
    # 从 manifest 的 deployed_at 排序取上一个版本；没有则拒绝。
    TARGET="$(find "$ROOT/releases" -mindepth 1 -maxdepth 1 -type d -printf '%f\n' 2>/dev/null \
        | grep -v "^$CURRENT$" | sort | tail -1 || true)"
fi
if [[ -z "$TARGET" ]]; then
    printf '[FAILED] 没有可回滚的目标版本，请用 --to 指定\n' >&2
    exit 2
fi
release_validate "$ROOT" "$TARGET" || {
    printf '[FAILED] 目标版本校验不通过: %s\n' "$TARGET" >&2
    exit 2
}

TARGET_DIR="$(release_dir "$ROOT" "$TARGET")"
TOOL="$TARGET_DIR/bin/game-ops-tool"
if [[ -f "$TOOL.exe" ]]; then TOOL="$TOOL.exe"; fi
DB="$ROOT/data/game.db"

if [[ "$DATA_MODE" == "restore" ]]; then
    # 选目标版本的部署前备份，其次选任意最近备份。
    BACKUP="$(find "$ROOT/backups" -maxdepth 1 -type f -name "pre-deploy-$TARGET-*.db" \
        -printf '%T@ %p\n' 2>/dev/null | sort -rn | head -1 | cut -d' ' -f2- || true)"
    if [[ -z "$BACKUP" ]]; then
        BACKUP="$(find "$ROOT/backups" -maxdepth 1 -type f -name '*.db' \
            -printf '%T@ %p\n' 2>/dev/null | sort -rn | head -1 | cut -d' ' -f2- || true)"
    fi
    if [[ -n "$BACKUP" && -f "$DB" ]]; then
        "$TOOL" restore --db "$DB" --from "$BACKUP" || {
            printf '[FAILED] 数据恢复失败，current 未改动\n' >&2
            exit 1
        }
        printf '[RESTORE] %s -> %s\n' "$BACKUP" "$DB"
    else
        printf '[WARN] 无可用备份，跳过数据恢复（请人工确认数据一致性）\n' >&2
    fi
elif [[ "$DATA_MODE" != "keep" ]]; then
    printf '[FAILED] --data 仅支持 restore|keep\n' >&2
    exit 2
fi

# 回滚后健康检查：旧版本工具必须能打开存档。
if [[ -f "$DB" ]]; then
    "$TOOL" inspect --db "$DB" || {
        printf '[FAILED] 回滚后健康检查失败，current 未改动\n' >&2
        exit 1
    }
fi
release_set_current "$ROOT" "$TARGET"
printf '[ROLLBACK_OK] %s -> %s (data=%s)\n' "$CURRENT" "$TARGET" "$DATA_MODE"
