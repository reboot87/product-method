#!/usr/bin/env bash
# 版本化部署：打包 -> 预备份 -> schema 迁移 -> 健康检查 -> 原子切换 -> 失败回滚。
#
# 用法：
#   bash tools/deploy.sh --version <版本名> [--root <发布根目录>] [--build <构建目录>]
#
# 默认：root=<仓库>/build/deploy-root，build=<仓库>/build/release。
# 版本名建议用 git sha 或日期，例如 208566f 或 20261209-0015。
#
# 幂等性与回滚安全：
#   * 部署前一定备份当前存档（release 之外）；
#   * 健康检查用 game-ops-tool inspect 验证新版本的 schema 与数据可读；
#   * 任一步失败，自动把 current 切回旧版本，并保留现场日志；
#   * 失败时绝不删除旧版本目录——回滚永远可用。
set -euo pipefail

script_dir="$(cd "$(dirname "$0")" && pwd)"
repo_root="$(cd "$script_dir/.." && pwd)"
source "$script_dir/release_common.sh"

ROOT="$repo_root/build/deploy-root"
BUILD="$repo_root/build/release"
VERSION=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        --version) VERSION="$2"; shift 2 ;;
        --root)    ROOT="$2"; shift 2 ;;
        --build)   BUILD="$2"; shift 2 ;;
        *) printf '未知参数: %s\n' "$1" >&2; exit 2 ;;
    esac
done
if [[ -z "$VERSION" ]]; then
    printf '必须指定 --version\n' >&2
    exit 2
fi

mkdir -p "$ROOT/releases" "$ROOT/backups" "$ROOT/data"
TARGET="$(release_dir "$ROOT" "$VERSION")"
CURRENT="$(release_current_version "$ROOT")"

if [[ -d "$TARGET" ]]; then
    printf '[FAILED] 版本已存在，拒绝覆盖: %s\n' "$TARGET" >&2
    exit 2
fi

bin_dir="$BUILD/bin"
if [[ ! -f "$bin_dir/game-server" && ! -f "$bin_dir/game-server.exe" ]]; then
    printf '[FAILED] 构建产物缺失，请先 cmake --build：%s\n' "$bin_dir" >&2
    exit 2
fi

rollback() {
    local reason="$1"
    printf '[ROLLBACK] %s\n' "$reason" >&2
    if [[ -n "$CURRENT" ]] && release_validate "$ROOT" "$CURRENT"; then
        release_set_current "$ROOT" "$CURRENT"
        printf '[ROLLBACK] 已切回版本 %s\n' "$CURRENT"
    else
        # 首次部署失败：清掉 current，服务不应启动在半成品上。
        rm -f "$(release_current_file "$ROOT")"
        printf '[ROLLBACK] 无旧版本，已清除 current\n'
    fi
    exit 1
}

# 1) 打包版本目录（二进制 + 配置表 + 元数据）。
mkdir -p "$TARGET/bin" "$TARGET/config"
cp "$bin_dir/game-server" "$bin_dir/game-server.exe" "$TARGET/bin/" 2>/dev/null || true
cp "$bin_dir/game-ops-tool" "$bin_dir/game-ops-tool.exe" "$TARGET/bin/" 2>/dev/null || true
cp -r "$repo_root/config/game/." "$TARGET/config/"
{
    printf 'version=%s\n' "$VERSION"
    printf 'git_sha=%s\n' "$(git -C "$repo_root" rev-parse HEAD 2>/dev/null || printf unknown)"
    printf 'deployed_at=%s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)"
} > "$TARGET/manifest.txt"
release_validate "$ROOT" "$VERSION" || rollback "版本打包后校验失败"

# 2) 部署前备份存档（有存档才备份）。
DB="$ROOT/data/game.db"
TOOL="$TARGET/bin/game-ops-tool"
if [[ -f "$TOOL.exe" ]]; then TOOL="$TOOL.exe"; fi
if [[ -f "$DB" ]]; then
    STAMP="$(date -u +%Y%m%dT%H%M%SZ)"
    BACKUP="$ROOT/backups/pre-deploy-$VERSION-$STAMP.db"
    "$TOOL" backup --db "$DB" --to "$BACKUP" || rollback "部署前备份失败"
    printf '[BACKUP] %s\n' "$BACKUP"
fi

# 3) 新版本执行 schema 迁移（幂等）。
"$TOOL" migrate --db "$DB" || rollback "schema 迁移失败"

# 4) 健康检查：新版本工具能打开存档、schema 一致。
"$TOOL" inspect --db "$DB" || rollback "健康检查失败"

# 5) 原子切换 current（单文件写入，读取方要么看到旧值要么看到新值）。
release_set_current "$ROOT" "$VERSION"
printf '[DEPLOY_OK] version=%s root=%s\n' "$VERSION" "$ROOT"
printf '提示：优雅停机用 SIGTERM，停止接客->drain->落库->退出。\n'
