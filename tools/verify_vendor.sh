#!/usr/bin/env bash
# 验证 vendor 归档哈希，防止供应链篡改。生产构建与 CI 必跑。
# 只校验归档，不要求解包目录（CI checkout 后尚未解包）。
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root/third_party/vendor"
sha256sum -c SHA256SUMS
echo "VENDOR_OK: SDL2 2.30.12 + SDL_ttf 2.24.0 + SDL_mixer 2.8.0 + SQLite 3.45.2 archives verified"
