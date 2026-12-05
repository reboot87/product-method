#!/usr/bin/env bash
# 架构依赖门禁：领域层不得依赖框架网络层、SDL 或任何 IO 头。
# 生产级强制门禁，CI 必跑。游戏领域代码加入后自动生效。
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"

domain_dir="game/domain"
if [ ! -d "$domain_dir" ]; then
    echo "ARCH_OK: game/domain 尚未建立，跳过（无代码可违反）"
    exit 0
fi

violations=0
# 禁止领域层直接依赖网络、渲染、存储 IO
forbidden='framework/net/|framework/sdk/|SDL\.h|sqlite3\.h|fstream|windows\.h|#include <filesystem>'
while IFS= read -r file; do
    if grep -nE "$forbidden" "$file" >/dev/null 2>&1; then
        echo "ARCH_VIOLATION: $file 依赖了 IO/网络/渲染层" >&2
        grep -nE "$forbidden" "$file" >&2
        violations=$((violations + 1))
    fi
done < <(find "$domain_dir" -type f \( -name '*.hpp' -o -name '*.cpp' -o -name '*.h' \))

if [ "$violations" -gt 0 ]; then
    echo "架构检查失败：$violations 个文件违规" >&2
    exit 1
fi
echo "ARCH_OK: game/domain 依赖方向正确"
