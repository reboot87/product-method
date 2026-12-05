#!/usr/bin/env bash
# 静态分析门禁：cppcheck 扫描 framework/game/app 源码，warning 及以上阻断。
# CI 必须安装完整 cppcheck（含 std.cfg）；本机安装损坏时脚本明确报错，不静默跳过。
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"

if ! command -v cppcheck >/dev/null 2>&1; then
    echo "cppcheck 未安装，无法执行静态分析门禁" >&2
    exit 1
fi

cfg_check=$(cppcheck --enable=warning -q --std=c++20 2>&1 || true)
if echo "$cfg_check" | grep -qi 'std.cfg.*not found\|installation is broken'; then
    echo "cppcheck 安装损坏（缺 std.cfg），请重装完整版" >&2
    exit 1
fi

cppcheck --enable=warning,performance,portability --error-exitcode=1 \
    --inline-suppr -q --std=c++20 \
    --suppress=missingIncludeSystem --suppress=unusedFunction \
    -I framework/include -I include -I framework/src \
    framework/src framework/include include src 2>&1

echo "STATIC_OK: cppcheck 无阻断项"
