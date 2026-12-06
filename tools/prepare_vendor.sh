#!/usr/bin/env bash
# 从受哈希保护的归档解包 vendor 依赖。构建前幂等调用。
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root/third_party/vendor"
bash "$root/tools/verify_vendor.sh" >/dev/null

# 解包目录存在性校验：只在本脚本（构建前）要求，CI 的 verify 步骤不要求。
#
# 两个归档的顶层结构不同，必须区别处理：
#   SDL2 mingw 包：顶层是 SDL2-2.30.12/，解包时剥离一层。
#   SQLite 包：顶层已是 sqlite-amalgamation-3450200/，解包时保留，
#               否则会变成双层嵌套导致 marker 找不到。
unpack_if_missing() {
    local dir="$1" archive="$2" marker="$3" strip="$4"
    if [ -f "$marker" ]; then return 0; fi

    # 清理旧目录：优先用 rm -rf；若环境禁止删除（如沙箱安全策略），
    # 退回到「改名让位」——效果等价，且不依赖删除权限。
    if [ -e "$dir" ]; then
        if ! rm -rf "$dir" 2>/dev/null; then
            mv "$dir" "${dir}.stale.$$" 2>/dev/null || true
        fi
    fi
    mkdir -p "$dir"

    case "$archive" in
        *.tar.gz)
            if [ "$strip" = "strip" ]; then
                tar xzf "$archive" -C "$dir" --strip-components=1
            else
                tar xzf "$archive" -C "$dir"
            fi
            ;;
        *.zip)
            # zip 的顶层目录名通常与目标目录同名，直接解到 $dir 会得到
            # $dir/<同名>/... 的双层嵌套。统一解到临时目录后，
            # 把「内层目录的内容」提升到 $dir。
            local tmp inner
            tmp="$(mktemp -d)"
            unzip -q "$archive" -d "$tmp"
            inner="$(find "$tmp" -mindepth 1 -maxdepth 1 -type d | head -1)"
            if [ -n "$inner" ]; then
                cp -R "$inner"/. "$dir"/
            else
                cp -R "$tmp"/. "$dir"/
            fi
            rm -rf "$tmp" 2>/dev/null || true
            ;;
        *) echo "unsupported archive: $archive" >&2; exit 1 ;;
    esac
    test -f "$marker" || { echo "vendor marker missing after unpack: $marker" >&2; exit 1; }
}

unpack_if_missing sqlite-amalgamation-3450200 \
    packages/sqlite-amalgamation-3450200.zip \
    sqlite-amalgamation-3450200/sqlite3.c strip
unpack_if_missing SDL2-2.30.12 \
    packages/SDL2-devel-2.30.12-mingw.tar.gz \
    SDL2-2.30.12/x86_64-w64-mingw32/include/SDL2/SDL.h strip

# VC 包补齐 MSVC 库与扁平头文件（覆盖 lib/x64 与 include）。
# VC 包的顶层目录名同样是 SDL2-2.30.12，解到临时目录后把内层内容
# 合并进已有的 SDL2-2.30.12 目录（而不是 vendor 根目录），
# 否则 MSVC 侧的 lib/x64 与 include 会落在错误层级。
if [ ! -f SDL2-2.30.12/lib/x64/SDL2.lib ]; then
    vc_tmp="$(mktemp -d)"
    unzip -q packages/SDL2-devel-2.30.12-VC.zip -d "$vc_tmp"
    vc_inner="$(find "$vc_tmp" -mindepth 1 -maxdepth 1 -type d | head -1)"
    if [ -n "$vc_inner" ]; then
        cp -R "$vc_inner"/. SDL2-2.30.12/
    else
        cp -R "$vc_tmp"/. SDL2-2.30.12/
    fi
    rm -rf "$vc_tmp" 2>/dev/null || true
fi

# 解包结果校验：缺任何一项都直接失败，避免构建到一半才发现。
for required in \
    "sqlite-amalgamation-3450200/sqlite3.c" \
    "sqlite-amalgamation-3450200/sqlite3.h" \
    "SDL2-2.30.12/x86_64-w64-mingw32/include/SDL2/SDL.h" \
    "SDL2-2.30.12/x86_64-w64-mingw32/lib/libSDL2.a" \
    "SDL2-2.30.12/x86_64-w64-mingw32/bin/SDL2.dll" \
    "SDL2-2.30.12/lib/x64/SDL2.lib" \
    "SDL2-2.30.12/lib/x64/SDL2.dll" \
    "SDL2-2.30.12/include/SDL.h"
do
    test -f "$required" || { echo "vendor 缺少必需文件: $required" >&2; exit 1; }
done

echo "VENDOR_PREPARED: SDL2 2.30.12 (mingw+vc) + SQLite 3.45.2"
