#!/usr/bin/env bash
# 静态分析门禁：cppcheck 扫描 framework/game/app 源码，warning 及以上阻断。
# CI 必须安装完整 cppcheck（含 std.cfg）；本机安装损坏时脚本明确报错，不静默跳过。
#
# 扫描分两段，标准不同：
#   1) framework + app_lib：既有代码，对已知的既有告警做精确抑制。
#   2) game/（domain / protocol / infrastructure / server / apps）与 game_client/：
#      新增的游戏层与客户端，零抑制。门禁必须覆盖全部自有代码，
#      否则「静态分析全绿」只是错觉。
#
# 两段分开执行：既有问题不因新增扫描范围而放大，游戏层也不能借既有代码
# 的历史问题获得豁免。
#
# 关于抑制清单：
#   cppcheck 的检查项会随版本增删，不同版本报告的项也不同
#   （CI 用发行版 apt 包，本机可能是更新的 2.14）。因此 framework 段
#   逐条列出已确认的既有告警 id，新增项不自动放行——门禁对真实的新问题
#   保持敏感。game/ 段不加任何抑制，新增代码必须零告警。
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

common_flags=(
    --enable=warning,performance,portability
    --error-exitcode=1
    --inline-suppr
    -q
    --std=c++20
    --suppress=missingIncludeSystem
    --suppress=unusedFunction
    # cppcheck 2.14 新增的提示：默认分支分析上限说明。
    # 这是工具行为提示而非代码问题，CI 使用的旧版本不产生该消息。
    --suppress=normalCheckLevelMaxBranches
)

# 既有 framework 代码的已知告警，逐条精确抑制。
#
# 抑制限定到「检查项:文件」，而不是全局抑制某个检查项：
# 这样将来其它文件出现同类问题仍会被拦截，只放过已确认的具体位置。
# 每条都标注性质与位置，便于后续真正修复而非长期掩盖。
framework_suppressions=(
    # 构造函数体内赋值句柄 vs 初始化列表：纯风格。
    --suppress=useInitializationList:framework/src/framework/net/socket_util.hpp
    --suppress=useInitializationList:framework/src/framework/net/client_reactor.cpp
    --suppress=useInitializationList:framework/src/framework/net/transport_stdio.cpp
    # lambda 按值收 std::string：纯风格。
    --suppress=passedByValue:framework/src/framework/net/transport_stdio.cpp
    # 指针算术（void* 参与偏移计算）：改为显式 char* 转换即可，待修。
    --suppress=arithOperationsOnVoidPointer:framework/src/framework/net/reactor.cpp
    # op.release() 刻意移交所有权，返回值本就应忽略。
    --suppress=ignoredReturnValue:framework/src/framework/net/client_reactor.cpp
    # 析构函数调用虚函数 stop()：HttpServer 的既有写法，
    # 新版 cppcheck 归入 style 级并会阻断 CI，待修。
    --suppress=virtualCallInConstructor:framework/include/framework/net/http.hpp
)

echo "--- 静态分析: framework + app_lib ---"
cppcheck "${common_flags[@]}" "${framework_suppressions[@]}" \
    -I framework/include -I include -I framework/src \
    framework/src framework/include include src 2>&1

echo "--- 静态分析: game/ + game_client/ ---"
# 游戏层与客户端不加任何抑制：新增代码必须在零告警下通过。
cppcheck "${common_flags[@]}" \
    -I framework/include \
    -I game/domain/include -I game/protocol/include -I game/infrastructure/include \
    -I game/server/include -I game/apps/include -I game_client/include \
    -I third_party/vendor/SDL2-2.30.12/x86_64-w64-mingw32/include/SDL2 \
    -I third_party/vendor/SDL2_ttf-2.24.0/x86_64-w64-mingw32/include/SDL2 \
    -I third_party/vendor/SDL2_mixer-2.8.0/x86_64-w64-mingw32/include/SDL2 \
    game/domain game/protocol game/infrastructure game/server game/apps game_client 2>&1

echo "STATIC_OK: cppcheck 无阻断项"
