#!/usr/bin/env bash
# 一键 配置 -> 编译 -> 测试。用法：./build.sh [dev|release]
set -euo pipefail

PRESET="${1:-dev}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"

echo "[build] 预设: $PRESET"
cmake --preset "$PRESET" -S "$ROOT"
cmake --build --preset "$PRESET"
ctest --preset "$PRESET" --test-dir "$ROOT"

echo "[build] 全部完成。产物在 $ROOT/build/$PRESET/bin/"
