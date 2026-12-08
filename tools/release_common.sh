#!/usr/bin/env bash
# 发布目录约定（deploy.sh / rollback.sh / schema_migrate.sh 共用）。
#
# 目录结构：
#   <root>/releases/<version>/bin/        版本化二进制
#   <root>/releases/<version>/config/     版本化配置表
#   <root>/releases/<version>/manifest.txt 版本元数据（git sha / 时间 / schema）
#   <root>/current                        当前生效版本名（纯文本）
#   <root>/data/game.db                   存档（ releases 之外，回滚不覆盖数据 ）
#   <root>/backups/<version>-<timestamp>.db 部署前数据库备份
#   <root>/schema_history.log             schema 迁移历史

release_current_file() { printf '%s/current' "$1"; }
release_current_version() {
    local file
    file="$(release_current_file "$1")"
    [[ -f "$file" ]] && cat "$file" || true
}
release_set_current() { printf '%s' "$2" > "$(release_current_file "$1")"; }
release_dir() { printf '%s/releases/%s' "$1" "$2"; }

# 校验版本目录完整可用：缺任何关键文件都拒绝部署/回滚。
release_validate() {
    local root="$1" version="$2" dir server tool
    dir="$(release_dir "$root" "$version")"
    [[ -d "$dir" ]] || { printf '版本目录不存在: %s\n' "$dir" >&2; return 1; }
    server="$dir/bin/game-server"
    tool="$dir/bin/game-ops-tool"
    [[ -f "$server" || -f "$server.exe" ]] || {
        printf '版本缺 game-server: %s\n' "$dir" >&2; return 1; }
    [[ -f "$tool" || -f "$tool.exe" ]] || {
        printf '版本缺 game-ops-tool: %s\n' "$dir" >&2; return 1; }
    [[ -f "$dir/manifest.txt" ]] || {
        printf '版本缺 manifest.txt: %s\n' "$dir" >&2; return 1; }
    return 0
}
