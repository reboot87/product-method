#!/usr/bin/env bash
# 校验提交进仓库的黄金文件与当前源码/配置一致。
#
# 两类黄金文件：
#   config/protocol/protocol_contract.txt  协议契约（消息与字段定义）
#   config/game/game_config.export.json     配置导出产物（服务端与客户端共用）
#
# 契约测试（ctest）已经守护这两项，本脚本提供更直观的失败原因：
# 直接指出「哪个字段变了」或「配置改了但没重新导出」。
#
# 用法：verify_artifacts.sh <构建目录>
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"

build_dir="${1:-}"
if [ -z "$build_dir" ]; then
    echo "用法: verify_artifacts.sh <构建目录>" >&2
    exit 2
fi

# 定位可执行文件：Windows 下带 .exe 后缀。
tool="$build_dir/bin/game-config-tool"
if [ ! -x "$tool" ] && [ -x "$tool.exe" ]; then
    tool="$tool.exe"
fi
if [ ! -x "$tool" ]; then
    echo "未找到 game-config-tool：$tool" >&2
    exit 1
fi

echo "--- 校验协议契约黄金文件 ---"
"$tool" protocol --out config/protocol/protocol_contract.txt
if ! git diff --exit-code -- config/protocol/protocol_contract.txt; then
    echo "协议契约已变更但未提交：请检查上面的差异并一并提交" >&2
    exit 1
fi

echo "--- 校验配置导出产物 ---"
"$tool" verify --config config/game --artifact config/game/game_config.export.json

echo "ARTIFACTS_OK: 黄金文件与当前源码/配置一致"
