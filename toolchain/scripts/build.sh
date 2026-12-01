#!/usr/bin/env bash
# 一键 配置 -> 编译 -> 测试。用法：./build.sh [dev|release|linux|macos|mingw-cross]
#
# CMake >= 3.21 走 CMakePresets；WSL 20.04 自带 3.16 不支持 --preset / ctest
# --test-dir，自动降级为等价的 cmake -S/-B + 在构建目录内 ctest。
set -euo pipefail

PRESET="${1:-dev}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"

EXTRA_ARGS=()
if [[ -n "${FW_NET_BACKEND:-}" ]]; then
    EXTRA_ARGS+=("-DFW_NET_BACKEND=$FW_NET_BACKEND")
fi

read -r CMAKE_MAJOR CMAKE_MINOR <<<"$(cmake --version | sed -n '1s/.* \([0-9][0-9]*\)\.\([0-9][0-9]*\).*/\1 \2/p')"
if ((CMAKE_MAJOR > 3 || (CMAKE_MAJOR == 3 && CMAKE_MINOR >= 21))); then
    echo "[build] CMake ${CMAKE_MAJOR}.${CMAKE_MINOR}: 使用预设 $PRESET"
    ARTIFACT_BIN="$ROOT/build/$PRESET/bin"
    cmake --preset "$PRESET" -S "$ROOT" "${EXTRA_ARGS[@]}"
    cmake --build --preset "$PRESET"
    if [[ "$PRESET" == "mingw-cross" ]]; then
        echo "[build] 交叉编译产物无法在本机执行，跳过 ctest"
    else
        ctest --preset "$PRESET"
    fi
else
    echo "[build] CMake ${CMAKE_MAJOR}.${CMAKE_MINOR} < 3.21: 降级为直接配置（$PRESET）"
    # 独立目录，避免与 Windows 侧 build/$PRESET 缓存、以及不同后端缓存互相污染
    BUILD_DIR="$ROOT/build/wsl-$PRESET-${FW_NET_BACKEND:-native}"
    ARTIFACT_BIN="$BUILD_DIR/bin"
    case "$PRESET" in
        dev)
            BUILD_TYPE=Debug
            SANITIZERS=ON
            TOOLCHAIN_ARG=()
            ;;
        release)
            BUILD_TYPE=Release
            SANITIZERS=OFF
            TOOLCHAIN_ARG=()
            ;;
        linux)
            BUILD_TYPE=Release
            SANITIZERS=OFF
            TOOLCHAIN_ARG=(-DCMAKE_TOOLCHAIN_FILE="$ROOT/toolchain/cmake/linux-gcc.cmake")
            ;;
        macos)
            BUILD_TYPE=Release
            SANITIZERS=OFF
            TOOLCHAIN_ARG=(-DCMAKE_TOOLCHAIN_FILE="$ROOT/toolchain/cmake/macos-clang.cmake")
            ;;
        mingw-cross)
            BUILD_TYPE=Release
            SANITIZERS=OFF
            TOOLCHAIN_ARG=(-DCMAKE_TOOLCHAIN_FILE="$ROOT/toolchain/cmake/mingw-w64.cmake")
            ;;
        *)
            echo "[build] 未知预设: $PRESET" >&2
            exit 2
            ;;
    esac

    cmake -S "$ROOT" -B "$BUILD_DIR" -G Ninja \
        -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
        -DENABLE_SANITIZERS="$SANITIZERS" \
        "${TOOLCHAIN_ARG[@]}" "${EXTRA_ARGS[@]}"
    cmake --build "$BUILD_DIR" -j 4
    if [[ "$PRESET" == "mingw-cross" ]]; then
        echo "[build] 交叉编译产物无法在本机执行，跳过 ctest"
    else
        # ctest 3.16 没有 --test-dir，必须在构建目录内执行
        (cd "$BUILD_DIR" && ctest --output-on-failure --timeout 300)
    fi
fi

echo "[build] 全部完成。产物在 $ARTIFACT_BIN/"
