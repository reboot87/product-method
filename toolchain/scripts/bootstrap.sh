#!/usr/bin/env bash
# 一键配置构建目录。用法：./bootstrap.sh [dev|release]
set -euo pipefail

PRESET="${1:-dev}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"

echo "[bootstrap] 项目根目录: $ROOT"
echo "[bootstrap] 预设: $PRESET"

if ! command -v cmake >/dev/null 2>&1; then
    echo "[bootstrap] 错误: 未找到 cmake" >&2
    exit 1
fi

cmake --preset "$PRESET" -S "$ROOT"
echo "[bootstrap] 完成。接下来运行: toolchain/scripts/build.sh $PRESET"
