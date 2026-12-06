#!/usr/bin/env bash
# 架构依赖门禁：分层依赖方向必须与方案 4 一致。
#
# 分层与允许的依赖：
#   game/domain     纯逻辑。禁止依赖 framework 网络层、SDL、任何 IO 头。
#   game/protocol   协议契约。允许依赖 framework 的纯数据组件（Json / Result），
#                   但禁止依赖网络层、SDL、IO 头，也禁止依赖 game/domain
#                   （客户端要复用协议定义，不能因此拖入服务端领域实现）。
#   game/infrastructure 允许依赖 game/domain 与 game_protocol。
#
# 生产级强制门禁，CI 必跑。
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"

violations=0

# 检查某个目录是否包含禁止的依赖。
# 用法：check_forbidden <目录> <禁止模式> <说明>
check_forbidden() {
    local dir="$1"
    local forbidden="$2"
    local description="$3"

    if [ ! -d "$dir" ]; then
        echo "ARCH_OK: $dir 尚未建立，跳过（无代码可违反）"
        return 0
    fi

    local found=0
    while IFS= read -r file; do
        # 只扫描有效代码行：注释里提到某个路径不代表真的依赖它。
        code="$(sed -e 's://.*::' "$file" | grep -v '^\s*//' || true)"
        if printf '%s\n' "$code" | grep -nE "$forbidden" >/dev/null 2>&1; then
            echo "ARCH_VIOLATION: $file 依赖了 $description" >&2
            printf '%s\n' "$code" | grep -nE "$forbidden" >&2
            found=$((found + 1))
        fi
    done < <(find "$dir" -type f \( -name '*.hpp' -o -name '*.cpp' -o -name '*.h' \))

    if [ "$found" -gt 0 ]; then
        violations=$((violations + found))
    fi
}

# 领域层：禁止网络、渲染、存储 IO。
io_forbidden='framework/net/|framework/sdk/|SDL\.h|sqlite3\.h|fstream|windows\.h|#include <filesystem>'
check_forbidden "game/domain" "$io_forbidden" "IO/网络/渲染层"

# 协议层：同样禁止 IO/网络/渲染，且禁止依赖 game/domain。
protocol_forbidden="$io_forbidden|game/domain/"
check_forbidden "game/protocol" "$protocol_forbidden" "IO/网络/渲染层或 game/domain"

# 客户端只允许 framework + game/protocol + game_client，不得反向依赖服务端实现。
client_forbidden='game/domain/|game/server/|game/apps/|game/infrastructure/'
check_forbidden "game_client" "$client_forbidden" "服务端实现层"

if [ "$violations" -gt 0 ]; then
    echo "架构检查失败：$violations 个文件违规" >&2
    exit 1
fi
echo "ARCH_OK: game/domain、game/protocol 与 game_client 依赖方向正确"
