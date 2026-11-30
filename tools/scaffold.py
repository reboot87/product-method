#!/usr/bin/env python3
"""产品脚手架生成器。

从当前框架 + 模板生成一套全新的产品骨架，框架内核代码直接复用，
业务层用模板生成占位代码。生成的项目可立即用 build.sh 编译。

用法:
    python tools/scaffold.py <产品名> [输出目录]

示例:
    python tools/scaffold.py order   F:/projects/order-system
"""
from __future__ import annotations

import os
import re
import shutil
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FRAMEWORK = ROOT / "framework"
TEMPLATES = ROOT / "templates"

# 需要复制的框架与基建文件（相对路径）
FRAMEWORK_FILES = [
    "CMakeLists.txt",
    "CMakePresets.json",
    ".gitignore",
    "framework/include/framework/core/result.hpp",
    "framework/include/framework/core/cancellation.hpp",
    "framework/include/framework/core/process.hpp",
    "framework/include/framework/core/log.hpp",
    "framework/include/framework/core/config.hpp",
    "framework/include/framework/core/platform.hpp",
    "framework/include/framework/core/worker_pool.hpp",
    "framework/include/framework/core/sleep.hpp",
    "framework/include/framework/core/spin_lock.hpp",
    "framework/include/framework/core/native_thread.hpp",
    "framework/include/framework/sdk/pending.hpp",
    "framework/include/framework/serial/json.hpp",
    "framework/include/framework/net/message.hpp",
    "framework/include/framework/net/codec.hpp",
    "framework/include/framework/net/transport.hpp",
    "framework/include/framework/net/transport_tcp.hpp",
    "framework/include/framework/net/transport_pipe.hpp",
    "framework/include/framework/net/transport_memory.hpp",
    "framework/include/framework/net/transport_stdio.hpp",
    "framework/include/framework/net/http.hpp",
    "framework/include/framework/net/net_backend.hpp",
    "framework/include/framework/net/router.hpp",
    "framework/include/framework/net/auth.hpp",
    "framework/include/framework/net/envelope.hpp",
    "framework/include/framework/sdk/api_client.hpp",
    "framework/include/framework/app/application.hpp",
    "framework/src/framework/core/log.cpp",
    "framework/src/framework/core/config.cpp",
    "framework/src/framework/core/platform.cpp",
    "framework/src/framework/core/process.cpp",
    "framework/src/framework/core/worker_pool.cpp",
    "framework/src/framework/serial/json.cpp",
    "framework/src/framework/net/socket_util.hpp",
    "framework/src/framework/net/reactor.hpp",
    "framework/src/framework/net/client_reactor.hpp",
    "framework/src/framework/net/asio_server_reactor.hpp",
    "framework/src/framework/net/asio_client_reactor.hpp",
    "framework/src/framework/net/net_backend_internal.hpp",
    "framework/src/framework/net/codec.cpp",
    "framework/src/framework/net/transport.cpp",
    "framework/src/framework/net/transport_tcp.cpp",
    "framework/src/framework/net/reactor.cpp",
    "framework/src/framework/net/client_reactor.cpp",
    "framework/src/framework/net/asio_server_reactor.cpp",
    "framework/src/framework/net/asio_client_reactor.cpp",
    "framework/src/framework/net/net_backend.cpp",
    "framework/src/framework/net/transport_pipe.cpp",
    "framework/src/framework/net/transport_memory.cpp",
    "framework/src/framework/net/transport_stdio.cpp",
    "framework/src/framework/net/http.cpp",
    "framework/src/framework/net/router.cpp",
    "framework/src/framework/net/auth.cpp",
    "framework/src/framework/sdk/api_client.cpp",
    "framework/src/framework/app/application.cpp",
    "cmake/Warnings.cmake",
    "cmake/Sanitizers.cmake",
    "toolchain/cmake/mingw-w64.cmake",
    "toolchain/cmake/linux-gcc.cmake",
    "toolchain/cmake/macos-clang.cmake",
    "toolchain/scripts/detect-env.sh",
    "toolchain/scripts/detect-env.ps1",
    "toolchain/scripts/bootstrap.sh",
    "toolchain/scripts/build.sh",
    "toolchain/scripts/build.ps1",
    "config/app.conf",
    "docker/Dockerfile",
    ".github/workflows/ci.yml",
    "tests/CMakeLists.txt",
    "tests/main.cpp",
    "tests/test_framework.hpp",
    "tests/test_framework.cpp",
    "tests/test_transport.cpp",
    "tests/test_net_backend.cpp",
]

# 需要整棵复制的第三方依赖（vendor，固定版本）
THIRD_PARTY_DIRS = [
    "third_party/asio",
]

TEMPLATE_MAP = {
    "templates/entity.hpp.tmpl": "include/{pkg}/domain/{name}.hpp",
    "templates/use_case.hpp.tmpl": "include/{pkg}/application/{name}_use_case.hpp",
    "templates/controller.hpp.tmpl": "include/{pkg}/interfaces/{name}_controller.hpp",
}


def identifiers(product: str) -> dict[str, str]:
    """生成各种命名风格的标识符。"""
    normalized = re.sub(r"[^0-9a-zA-Z]+", "_", product).strip("_").lower()
    if not normalized:
        raise ValueError("产品名必须包含字母或数字")
    parts = normalized.split("_")
    pascal = "".join(p.capitalize() for p in parts)
    return {
        "product": product,
        "name": normalized,
        "Name": pascal,
        "UPPER": normalized.upper(),
    }


def render(text: str, ids: dict[str, str]) -> str:
    for key, value in ids.items():
        text = text.replace("{{" + key + "}}", value)
    return text


def generate(product: str, output: Path) -> None:
    ids = identifiers(product)

    if output.exists() and any(output.iterdir()):
        print(f"[scaffold] 目标目录非空，将合并写入: {output}")
    output.mkdir(parents=True, exist_ok=True)

    for rel in FRAMEWORK_FILES:
        src = ROOT / rel
        if not src.exists():
            print(f"[scaffold] 警告: 跳过不存在的文件 {rel}")
            continue
        dst = output / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dst)

    for rel in THIRD_PARTY_DIRS:
        src = ROOT / rel
        if not src.is_dir():
            print(f"[scaffold] 警告: 跳过不存在的依赖目录 {rel}")
            continue
        dst = output / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copytree(src, dst, dirs_exist_ok=True)

    for tmpl_rel, dst_rel in TEMPLATE_MAP.items():
        src = TEMPLATES / Path(tmpl_rel).name
        if not src.exists():
            continue
        dst = output / dst_rel.format(pkg=ids["name"], name=ids["name"])
        dst.parent.mkdir(parents=True, exist_ok=True)
        content = render(src.read_text(encoding="utf-8"), ids)
        dst.write_text(content, encoding="utf-8")

    # 生成最小的业务目录与入口（引用 framework）
    (output / "include" / ids["name"] / "domain").mkdir(parents=True, exist_ok=True)
    (output / "include" / ids["name"] / "application").mkdir(parents=True, exist_ok=True)
    (output / "include" / ids["name"] / "interfaces").mkdir(parents=True, exist_ok=True)
    (output / "src" / ids["name"] / "domain").mkdir(parents=True, exist_ok=True)
    (output / "src" / ids["name"] / "application").mkdir(parents=True, exist_ok=True)
    (output / "src" / ids["name"] / "interfaces").mkdir(parents=True, exist_ok=True)
    (output / "apps").mkdir(parents=True, exist_ok=True)

    # 生成适配新产品的 CMakeLists（只保留 framework + 空的业务库 + 测试）
    cmake = render((TEMPLATES / "PRODUCT_CMAKE.tmpl").read_text(encoding="utf-8"), ids)
    (output / "CMakeLists.txt").write_text(cmake, encoding="utf-8")

    server_main = render((TEMPLATES / "PRODUCT_SERVER.tmpl").read_text(encoding="utf-8"), ids)
    (output / "apps" / "server_main.cpp").write_text(server_main, encoding="utf-8")

    tests_cmake = render((TEMPLATES / "PRODUCT_TESTS.tmpl").read_text(encoding="utf-8"), ids)
    (output / "tests" / "CMakeLists.txt").write_text(tests_cmake, encoding="utf-8")

    readme = render((TEMPLATES / "PRODUCT_README.md.tmpl").read_text(encoding="utf-8"), ids)
    (output / "README.md").write_text(readme, encoding="utf-8")

    print(f"[scaffold] 产品 '{product}' 骨架已生成: {output}")
    print(f"[scaffold] 标识符: name={ids['name']} Name={ids['Name']} UPPER={ids['UPPER']}")
    print("[scaffold] 下一步: cd 到输出目录，运行 toolchain/scripts/build.sh release")


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    product = sys.argv[1]
    output = Path(sys.argv[2]) if len(sys.argv) > 2 else ROOT.parent / product
    try:
        generate(product, output.resolve())
    except (ValueError, OSError) as exc:
        print(f"[scaffold] 失败: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
