# 游戏服务端生产镜像：多阶段构建，运行镜像非 root，配置完全外部化。
#
# 构建（在仓库根目录）：
#   docker build -f docker/Dockerfile -t product-method/game-server:latest .
# 运行：
#   docker run --rm -p 19090:19090 -p 9090:9090 \
#     -e APP_SERVER_GAME_LISTEN_ENDPOINT=tcp://0.0.0.0:19090 \
#     -e APP_SERVER_GAME_OPS_ENDPOINT=tcp://0.0.0.0:9090 \
#     -v game-data:/app/data \
#     product-method/game-server:latest
#
# 说明：运行时镜像不包含 SDL 运行库——只构建 game-server / game-ops-tool，
# 客户端不在服务端镜像内。SDL dev 包仅在构建阶段需要（configure 会检查依赖）。

# ---------------- 构建阶段 ----------------
# 构建器与 debian:bookworm-slim 运行库同代（GCC 12 / GLIBCXX 3.4.30）。
# 用 gcc:13 会链接到 GLIBCXX_3.4.32，bookworm-slim 上运行期报版本缺失。
FROM gcc:12-bookworm AS builder

RUN apt-get update && apt-get install -y --no-install-recommends \
        cmake ninja-build \
        libsdl2-dev libsdl2-ttf-dev libsdl2-mixer-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY . .

# vendor 归档在仓库内，解包产物不入库；SQLite/SDL 版本哈希由 prepare_vendor 校验。
RUN bash tools/prepare_vendor.sh \
    && cmake -S . -B build/release -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DENABLE_SANITIZERS=OFF \
    && cmake --build build/release --target game-server game-ops-tool --parallel "$(nproc)"

# ---------------- 运行阶段 ----------------
FROM debian:bookworm-slim

RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates \
    && rm -rf /var/lib/apt/lists/* \
    && groupadd --gid 10001 game \
    && useradd --uid 10001 --gid game --create-home --home-dir /app game

WORKDIR /app
COPY --from=builder /src/build/release/bin/game-server /app/bin/game-server
COPY --from=builder /src/build/release/bin/game-ops-tool /app/bin/game-ops-tool
# 游戏配置表是静态数据，随镜像发布；环境特定配置（端点/存档路径）走环境变量。
COPY --from=builder /src/config/game /app/config/game

RUN mkdir -p /app/data && chown -R game:game /app

# 非 root 运行（方案 2.8）。
USER 10001:10001

# 外部化配置：镜像内不含绑定地址与存档路径，全部由环境变量注入。
# 映射规则：配置键 server.game_xxx -> APP_SERVER_GAME_XXX（点号转下划线、全大写）。
ENV APP_SERVER_GAME_CONFIG_DIRECTORY=/app/config/game \
    APP_SERVER_GAME_DATABASE_PATH=/app/data/game.db \
    APP_SERVER_GAME_LISTEN_ENDPOINT=tcp://0.0.0.0:19090 \
    APP_SERVER_GAME_OPS_ENDPOINT=tcp://0.0.0.0:9090

EXPOSE 19090 9090

# SIGTERM 触发优雅停机：handler 只置标志，主循环完成 drain + 落库后退出。
STOPSIGNAL SIGTERM

HEALTHCHECK --interval=10s --timeout=3s --start-period=5s --retries=3 \
    CMD ["sh", "-c", "test -f /app/data/game.db"]

ENTRYPOINT ["/app/bin/game-server"]
