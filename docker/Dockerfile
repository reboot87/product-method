# 多阶段构建：builder 只负责编译，运行镜像只装运行时
FROM gcc:13 AS builder
WORKDIR /src
COPY . .
RUN apt-get update && apt-get install -y ninja-build \
    && cmake --preset release \
    && cmake --build --preset release --parallel

FROM debian:bookworm-slim
WORKDIR /app
COPY --from=builder /src/build/release/bin/task-server /app/task-server
COPY --from=builder /src/build/release/bin/task-cli /app/task-cli
COPY --from=builder /src/build/release/bin/task-client /app/task-client
COPY config/app.conf /app/config/app.conf
EXPOSE 8080
CMD ["/app/task-server"]
