#!/usr/bin/env bash
# 环境探测：输出可复用的构建环境变量，供 CI 与人手排查使用。
set -euo pipefail

echo "=== 系统 ==="
uname -a 2>/dev/null || echo "未知"

echo "=== CMake ==="
cmake --version 2>/dev/null | head -1 || echo "未安装"

echo "=== 构建工具 ==="
for tool in ninja make; do
    if command -v "$tool" >/dev/null 2>&1; then
        echo "$tool: $("$tool" --version 2>/dev/null | head -1)"
    else
        echo "$tool: 未安装"
    fi
done

echo "=== C++ 编译器 ==="
for cxx in g++ clang++ c++; do
    if command -v "$cxx" >/dev/null 2>&1; then
        echo "$cxx: $("$cxx" --version 2>/dev/null | head -1)"
    fi
done

echo "=== Git ==="
git --version 2>/dev/null || echo "未安装"
