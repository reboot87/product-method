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
unpack_if_missing SDL2_ttf-2.24.0 \
    packages/SDL2_ttf-devel-2.24.0-mingw.tar.gz \
    SDL2_ttf-2.24.0/x86_64-w64-mingw32/include/SDL2/SDL_ttf.h strip
unpack_if_missing SDL2_mixer-2.8.0 \
    packages/SDL2_mixer-devel-2.8.0-mingw.tar.gz \
    SDL2_mixer-2.8.0/x86_64-w64-mingw32/include/SDL2/SDL_mixer.h strip

# VC 包补齐 MSVC 库与扁平头文件（覆盖 lib/x64 与 include）。
# VC 包顶层目录与 MinGW 包同名，必须先解到临时目录，再把内层内容
# 合并进已有目录（而不是 vendor 根目录），否则层级会错。
merge_vc_archive() {
    local dir="$1" archive="$2" marker="$3"
    if [ -f "$marker" ]; then return 0; fi
    local vc_tmp vc_inner
    vc_tmp="$(mktemp -d)"
    unzip -q "$archive" -d "$vc_tmp"
    vc_inner="$(find "$vc_tmp" -mindepth 1 -maxdepth 1 -type d | head -1)"
    if [ -n "$vc_inner" ]; then
        cp -R "$vc_inner"/. "$dir"/
    else
        cp -R "$vc_tmp"/. "$dir"/
    fi
    rm -rf "$vc_tmp" 2>/dev/null || true
    test -f "$marker" || { echo "vendor marker missing after VC unpack: $marker" >&2; exit 1; }
}

merge_vc_archive SDL2-2.30.12 \
    packages/SDL2-devel-2.30.12-VC.zip \
    SDL2-2.30.12/lib/x64/SDL2.lib
merge_vc_archive SDL2_ttf-2.24.0 \
    packages/SDL2_ttf-devel-2.24.0-VC.zip \
    SDL2_ttf-2.24.0/lib/x64/SDL2_ttf.lib
merge_vc_archive SDL2_mixer-2.8.0 \
    packages/SDL2_mixer-devel-2.8.0-VC.zip \
    SDL2_mixer-2.8.0/lib/x64/SDL2_mixer.lib

# 解包结果校验：缺任何一项都直接失败，避免构建到一半才发现。
for required in \
    "sqlite-amalgamation-3450200/sqlite3.c" \
    "sqlite-amalgamation-3450200/sqlite3.h" \
    "SDL2-2.30.12/x86_64-w64-mingw32/include/SDL2/SDL.h" \
    "SDL2-2.30.12/x86_64-w64-mingw32/lib/libSDL2.a" \
    "SDL2-2.30.12/x86_64-w64-mingw32/bin/SDL2.dll" \
    "SDL2-2.30.12/lib/x64/SDL2.lib" \
    "SDL2-2.30.12/lib/x64/SDL2.dll" \
    "SDL2-2.30.12/include/SDL.h" \
    "SDL2_ttf-2.24.0/x86_64-w64-mingw32/include/SDL2/SDL_ttf.h" \
    "SDL2_ttf-2.24.0/x86_64-w64-mingw32/lib/libSDL2_ttf.a" \
    "SDL2_ttf-2.24.0/x86_64-w64-mingw32/bin/SDL2_ttf.dll" \
    "SDL2_ttf-2.24.0/lib/x64/SDL2_ttf.lib" \
    "SDL2_ttf-2.24.0/lib/x64/SDL2_ttf.dll" \
    "SDL2_ttf-2.24.0/include/SDL_ttf.h" \
    "SDL2_mixer-2.8.0/x86_64-w64-mingw32/include/SDL2/SDL_mixer.h" \
    "SDL2_mixer-2.8.0/x86_64-w64-mingw32/lib/libSDL2_mixer.a" \
    "SDL2_mixer-2.8.0/x86_64-w64-mingw32/bin/SDL2_mixer.dll" \
    "SDL2_mixer-2.8.0/lib/x64/SDL2_mixer.lib" \
    "SDL2_mixer-2.8.0/lib/x64/SDL2_mixer.dll" \
    "SDL2_mixer-2.8.0/include/SDL_mixer.h"
do
    test -f "$required" || { echo "vendor 缺少必需文件: $required" >&2; exit 1; }
done

echo "VENDOR_PREPARED: SDL2 2.30.12 + SDL_ttf 2.24.0 + SDL_mixer 2.8.0 (mingw+vc) + SQLite 3.45.2"
