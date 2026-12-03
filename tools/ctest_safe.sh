#!/usr/bin/env bash
# ctest 包装器：在 WSL2 + GCC9 libasan 组合下禁用 ASLR 后再运行 ctest。
#
# 背景：WSL2 的地址空间随机化与 GCC9 libasan 的 shadow memory 映射冲突，
# 当测试进程 fork+exec 子进程（stdio RPC helper）时会偶发 SIGSEGV，
# ASan 的 handler 递归触发导致 DEADLYSIGNAL 无限刷屏。
# 最小复现程序（20 行 fork+exec）在该组合下 8/30 崩溃；
# 禁用 ASLR 后最小程序 0/30、项目双后端单测 10/10 稳定通过。
#
# personality(ADDR_NO_RANDOMIZE) 会被 fork/exec 继承，
# 所以只需在 ctest 进程上设置，它派生的所有测试可执行文件自动生效。
#
# 非 WSL2 或没有 setarch 时直接透传，行为与裸 ctest 完全一致。
# 用法与 ctest 相同：bash tools/ctest_safe.sh --test-dir build/dev --output-on-failure
set -uo pipefail

KERNEL_RELEASE="$(uname -r 2>/dev/null || true)"
HAS_SETARCH=0
command -v setarch >/dev/null 2>&1 && HAS_SETARCH=1

# 只在真实 WSL2 内核上启用。原生 Linux / GitHub Actions runner 不受影响。
if [ "$HAS_SETARCH" -eq 1 ] && printf '%s' "$KERNEL_RELEASE" | grep -qi 'microsoft-standard-WSL'; then
    printf '[ctest_safe] WSL2 detected (kernel=%s): disabling ASLR via setarch -R\n' "$KERNEL_RELEASE"
    exec setarch "$(uname -m)" -R ctest "$@"
fi

exec ctest "$@"
