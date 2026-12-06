#!/usr/bin/env bash
# 数值硬编码门禁：游戏数值必须来自配置表，不得写死在逻辑代码里。
#
# 判定规则：
# - 只扫描 game/ 下的 .cpp 与 .hpp（不含 tests/ 与 config/）。
# - 排除注释行与结构体默认成员初始化（`{数字}` 形式的默认兜底值），
#   因为那些会被配置文件覆盖，属于结构定义而非逻辑硬编码。
# - 剩余出现的裸数字字面量即视为违规：必须提取为具名常量或移入配置表。
#
# 生产级强制门禁，CI 必跑。
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"

if [ ! -d "game" ]; then
    echo "NUMERIC_OK: game/ 尚未建立，跳过"
    exit 0
fi

violations=0
# 匹配：数字字面量前面不是标识符字符、也不是字符串引号内部。
# 排除行内注释与默认成员初始化 `int xxx{123};`
pattern='(^|[^A-Za-z0-9_."'"'"'])[0-9]{2,}([^A-Za-z0-9_]|$)'

# 豁免文件：算法常量、协议结构性常量与配置缺省兜底集中在各层的 constants.hpp，
# 它们不是可调平衡性数值，不应进配置表。
# 按 basename 豁免，协议层新增 constants.hpp 时自动生效。
while IFS= read -r file; do
    if [ "$(basename "$file")" = "constants.hpp" ]; then
        continue
    fi
    # 去掉整行注释与行尾注释后的有效代码
    code="$(sed -e 's://.*::' "$file" | grep -v '^\s*//' || true)"
    # 去掉默认成员初始化 {数字}
    code="$(printf '%s\n' "$code" | sed -E 's/\{[0-9]+\}/{}/g' || true)"
    hits="$(printf '%s\n' "$code" | grep -nE "$pattern" || true)"
    if [ -n "$hits" ]; then
        echo "NUMERIC_VIOLATION: $file 存在硬编码数值" >&2
        printf '%s\n' "$hits" | head -5 >&2
        violations=$((violations + 1))
    fi
done < <(find game -type f \( -name '*.cpp' -o -name '*.hpp' \))

if [ "$violations" -gt 0 ]; then
    echo "数值硬编码检查失败：$violations 个文件违规（数值应移入 config/game/*.json）" >&2
    exit 1
fi
echo "NUMERIC_OK: game/ 无硬编码游戏数值"
