# 运维手册

适用范围：游戏服务端 `game-server` 与存档。客户端是纯本地程序，不在本手册范围。

## 1. 交付物与目录

| 项 | 位置 | 说明 |
|---|---|---|
| 服务端二进制 | `build/release/bin/game-server` | 逻辑帧 + 会话 + AOI + 存档 |
| 运维工具 | `build/release/bin/game-ops-tool` | 备份/恢复/schema 迁移/存档检查 |
| 容量探针 | `build/release/bin/game-capacity-probe` | 500 人同屏门禁与资源采样 |
| 生产镜像 | `docker/Dockerfile` | 多阶段构建、非 root、配置外部化 |
| 发布根目录 | `<root>`（默认 `build/deploy-root`） | releases / current / data / backups |

## 2. 配置外部化

服务端配置优先级（高到低）：**命令行 > `APP_*` 环境变量 > 配置文件 > 代码默认值**。

| 代码键 | 环境变量 | 命令行 | 默认 |
|---|---|---|---|
| `server.game_listen_endpoint` | `APP_GAME_LISTEN_ENDPOINT` | `--listen` | `tcp://127.0.0.1:0` |
| `server.game_config_directory` | `APP_GAME_CONFIG_DIRECTORY` | `--config` | `config/game` |
| `server.game_database_path` | `APP_GAME_DATABASE_PATH` | `--db` | `:memory:` |
| `server.game_ops_endpoint` | `APP_GAME_OPS_ENDPOINT` | `--ops` | 空（不启动） |

运维端点：`/healthz`（存活）、`/readyz`（就绪，停机时先置 false）、`/metrics`（Prometheus）。
敏感信息不进镜像：镜像内不含绑定地址与存档路径，全部由环境变量注入。

## 3. 启停与优雅停机

```bash
# 前台启动（生产用 systemd / Docker 托管）
game-server --listen tcp://0.0.0.0:19090 \
            --config config/game \
            --db /app/data/game.db \
            --ops tcp://0.0.0.0:9090

# 优雅停机：SIGTERM / SIGINT
kill -TERM <pid>
```

停机顺序：`/readyz` 先置 false（摘流量）→ 停止 accept → 停止逻辑帧并 drain 在途消息 →
异步落库线程排空 → 关闭存档 → 退出。signal handler 只置 `sig_atomic_t` 标志，
真正的停机在主循环执行，避免在信号上下文里做锁/线程/IO。

**禁止 `kill -9`**：会跳过 drain 与落库，可能丢失最后一段位置更新；
WAL 模式下虽不破坏库一致性，但未 checkpoint 的事务需要恢复流程。

## 4. 发布与回滚

```bash
# 首次部署 / 升级（版本名建议用 git short sha）
bash tools/deploy.sh --version <版本> --root <发布根目录> --build build/release

# 回滚（默认恢复到目标版本部署前的备份）
bash tools/rollback.sh --root <发布根目录> --to <版本> --data restore
# --data keep 表示保留当前存档、只切版本（确认无 schema 变更时可用）

# 一键门禁：部署→升级→回滚→失败保护
bash tools/deployment_gate.sh
```

发布目录约定见 `tools/release_common.sh`。要点：

- 每个版本目录含 `bin/`、`config/`、`manifest.txt`（git sha + 部署时间）；
- `current` 是纯文本文件，切换是单文件写入（原子可见）；
- 存档在 `releases/` 之外，回滚不会用旧二进制覆盖新数据；
- 部署前一定备份；任一步失败自动切回旧版本并保留日志；
- 旧版本目录永不自动删除——回滚始终可用。

## 5. Schema 迁移

```bash
bash tools/schema_migrate.sh --db <存档> --expect 1
```

当前 schema 版本由 `game/infrastructure/constants.hpp` 的 `kCurrentSchemaVersion` 定义，
仓储打开数据库时按版本顺序执行迁移（每步独立事务，幂等）。迁移历史写入
`<存档目录>/schema_history.log`（时间、前后版本、git sha）。

**版本回滚策略**：不提供 down 迁移（数据兼容优先）。需要回退时执行
`rollback.sh --data restore`，让旧版本二进制读到旧 schema。这是「备份即回滚」。

## 6. 备份与恢复演练

```bash
# 在线备份（不停服，SQLite 在线备份 API，一致性快照）
game-ops-tool backup  --db <存档> --to <备份文件>

# 恢复（同样用 SQLite 备份 API 反向复制；先验源备份完整性）
game-ops-tool restore --db <存档> --from <备份文件>

# 存档检查（schema 版本 / 玩家数 / 完整性）
game-ops-tool inspect --db <存档>

# 每日演练：真实生成存档 → 备份 → 恢复 → 比对 → 坏备份拒恢复
bash tools/backup_restore_drill.sh
```

恢复是破坏性操作，务必先确认目标与源路径。工具内置保护：坏备份直接拒绝，
不覆盖现存存档。恢复演练的单元级证据见 `unit_game_ops`
（真实落盘→误删→恢复→逐字段校验）。

## 7. 监控与容量

- 指标：`/metrics` 暴露 tick/消息/DB/广播延迟直方图、在线数、AOI 实体数、连接数。
- 容量门禁：`bash tools/capacity_gate.sh --duration 1800`（500 人 30 分钟完整验收）；
  CI 用 `capacity_500_players`（15 秒冒烟）。
- 实测数据与扩展建议见 `docs/CAPACITY.md`。

## 8. 故障速查

见 `docs/TROUBLESHOOTING.md`。
