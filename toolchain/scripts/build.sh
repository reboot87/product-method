#!/usr/bin/env bash
# 一键 配置 -> 编译 -> 测试。用法：./build.sh [dev|release]
set -euo pipefail

PRESET="${1:-dev}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"

echo "[build] 预设: $PRESET"
cmake --preset "$PRESET" -S "$ROOT"
cmake --build --preset "$PRESET"
if [[ "$PRESET" == "mingw-cross" ]]; then
    echo "[build] 交叉编译产物无法在本机执行，跳过 ctest"
else
    ctest --preset "$PRESET"
fi

echo "[build] 全部完成。产物在 $ROOT/build/$PRESET/bin/"
