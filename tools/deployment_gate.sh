#!/usr/bin/env bash
# 部署回滚门禁：真实跑一遍 deploy -> upgrade -> rollback -> 失败保护。
#
# 用法：bash tools/deployment_gate.sh [构建目录]
# 验收：全部步骤退出码 0；回滚后 current 指向旧版本；失败场景被正确拒绝。
set -euo pipefail

script_dir="$(cd "$(dirname "$0")" && pwd)"
repo_root="$(cd "$script_dir/.." && pwd)"
BUILD="${1:-$repo_root/build/release}"
ROOT="$repo_root/build/deploy-gate"

rm -rf "$ROOT"
mkdir -p "$ROOT/data"

echo "--- 1. 首次部署 v1 ---"
bash "$script_dir/deploy.sh" --version v1 --root "$ROOT" --build "$BUILD"
[[ "$(cat "$ROOT/current")" == "v1" ]]

echo "--- 2. 升级 v2（自动生成部署前备份）---"
bash "$script_dir/deploy.sh" --version v2 --root "$ROOT" --build "$BUILD"
[[ "$(cat "$ROOT/current")" == "v2" ]]
[[ -n "$(find "$ROOT/backups" -maxdepth 1 -name 'pre-deploy-v2-*.db' -print -quit)" ]]

echo "--- 3. 回滚 v1（从备份恢复存档）---"
bash "$script_dir/rollback.sh" --root "$ROOT" --to v1 --data restore
[[ "$(cat "$ROOT/current")" == "v1" ]]

echo "--- 4. schema 迁移幂等 ---"
bash "$script_dir/schema_migrate.sh" --db "$ROOT/data/game.db" --expect 1

echo "--- 5. 失败保护：重复版本必须拒绝 ---"
if bash "$script_dir/deploy.sh" --version v1 --root "$ROOT" --build "$BUILD" >/dev/null 2>&1; then
    echo '[FAILED] 重复版本未被拒绝' >&2
    exit 1
fi
[[ "$(cat "$ROOT/current")" == "v1" ]]

echo "--- 6. 失败保护：回滚到不存在的版本必须拒绝 ---"
if bash "$script_dir/rollback.sh" --root "$ROOT" --to ghost-version >/dev/null 2>&1; then
    echo '[FAILED] 不存在的回滚目标未被拒绝' >&2
    exit 1
fi
[[ "$(cat "$ROOT/current")" == "v1" ]]

echo 'DEPLOYMENT_GATE_OK: 部署/回滚/schema 迁移/失败保护全部通过'
