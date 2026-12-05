#!/usr/bin/env bash
# 从受哈希保护的归档解包 vendor 依赖。构建前幂等调用。
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root/third_party/vendor"
bash "$root/tools/verify_vendor.sh" >/dev/null

# 解包目录存在性校验：只在本脚本（构建前）要求，CI 的 verify 步骤不要求。
verify_marker() {
    test -f "$1" || { echo "vendor marker missing after unpack: $1" >&2; exit 1; }
}

unpack_if_missing() {
    local dir="$1" archive="$2" marker="$3"
    if [ -f "$marker" ]; then return 0; fi
    rm -rf "$dir"
    mkdir -p "$dir"
    case "$archive" in
        *.tar.gz) tar xzf "$archive" -C "$dir" --strip-components=1 ;;
        *.zip)    unzip -q "$archive" -d "$dir" ;;
        *) echo "unsupported archive: $archive" >&2; exit 1 ;;
    esac
    test -f "$marker" || { echo "marker not found after unpack: $marker" >&2; exit 1; }
}

unpack_if_missing sqlite-amalgamation-3450200 packages/sqlite-amalgamation-3450200.zip sqlite-amalgamation-3450200/sqlite3.c
unpack_if_missing SDL2-2.30.12 packages/SDL2-devel-2.30.12-mingw.tar.gz SDL2-2.30.12/include/SDL.h
# VC 包补齐 MSVC 库（同名头文件与 mingw 一致，仅覆盖 lib/x86 lib/x64）
if [ ! -f SDL2-2.30.12/lib/x64/SDL2.lib ]; then
    unzip -oq packages/SDL2-devel-2.30.12-VC.zip
fi
echo "VENDOR_PREPARED: SDL2 2.30.12 (mingw+vc) + SQLite 3.45.2"
