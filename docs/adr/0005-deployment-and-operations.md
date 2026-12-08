# ADR 0005：部署、回滚与备份恢复

- 状态：已采纳
- 日期：2026-12-09
- 关联：方案 2.8 部署与运维、6.3 持久化

## 背景

服务端上线需要：多阶段镜像、非 root、配置外部化、优雅停机、版本化回滚、
schema 迁移与回滚、可验证的备份恢复演练。项目此前只有旧 `task-server` 的
Dockerfile 与仓储层的 `backup_to` API，缺命令行与演练链路。

## 决策

### 1. 镜像与配置
- 多阶段构建：`gcc:12-bookworm` 编译，`debian:bookworm-slim` 运行；
  两代必须匹配，否则运行期缺 `GLIBCXX_3.4.32`。
- 运行镜像只含 `game-server` + `game-ops-tool` + 配置表，不含 SDL 与客户端。
- 非 root（uid/gid 10001），存档走 `/app/data` 挂载卷。
- 配置优先级：命令行 > `APP_*` 环境变量 > 配置文件 > 默认值；
  镜像内不含绑定地址与存档路径。

**备选**：配置全打进镜像 —— 否决，违反「镜像内无环境特定配置」。
**备选**：运行镜像也带 SDL —— 否决，服务端不需要，增大攻击面与体积。

### 2. 优雅停机
signal handler 只置 `volatile sig_atomic_t` 标志；`GameServer::run(predicate)`
在主循环检测标志后调用 `stop()`，完成「摘流量 → 停 accept → drain → 落库 → 退出」。

**备选**：handler 里直接调 `stop()` —— 否决，含锁/线程 join/IO，非 async-signal-safe，
可能在停机过程中死锁或崩溃。

### 3. 版本化回滚
`releases/<version>/` + `current` 文本指针。部署前备份存档，任一步失败自动切回。
旧版本目录不自动删除。回滚默认从目标版本的部署前备份恢复数据。

**备选**：覆盖式部署 —— 否决，失败后无旧版本可回。
**备选**：只切代码不动数据 —— 保留为 `--data keep` 选项，但默认不用，
避免新版本数据带着旧 schema 回退。

### 4. Schema 迁移
仓储打开数据库时按 `kCurrentSchemaVersion` 顺序迁移，每步独立事务、幂等。
`schema_migrate.sh` 记录迁移历史。**不提供 down 迁移**：版本回退靠
`rollback.sh --data restore` 从备份恢复旧 schema。

**备选**：为每个版本写 down SQL —— 否决，数据兼容优先；真实业务里 down 迁移
常因数据已变更而失败，备份恢复更可靠。

### 5. 备份与恢复
统一用 SQLite 在线备份 API（`backup_to` 与恢复时的反向复制），不用文件拷贝。
恢复前校验源备份完整性，坏备份拒绝恢复且不改动目标。
演练分两层：单元测试做「落盘→误删→恢复→逐字段校验」，
`backup_restore_drill.sh` 用真实二进制做「生成存档→备份→恢复→比对→坏备份拒绝」。

**备选**：`cp game.db backup.db` —— 否决，WAL 模式下可能丢在途事务、状态不一致。

## 验证

- `unit_game_ops`：备份恢复往返、schema 幂等、CLI 四命令、坏备份拒恢复。
- `tools/deployment_gate.sh`：部署→升级→回滚→失败保护全流程，真实执行通过。
- `tools/backup_restore_drill.sh`：真实 12 人存档演练通过。
- 容量资源实测见 `docs/CAPACITY.md`。
- 2026-12-09：本机 Docker 实际构建并运行镜像通过（141 MB，`/healthz`、`/readyz`
  200，`/metrics` 正常，`game-ops-tool inspect` 通过，SIGTERM 1.03 秒退出码 0）。
  构建过程中修复三处真实缺陷：`.dockerignore` 位置、gcc/glibcxx 代际不匹配、
  `APP_*` 环境变量映射（含下划线的键需显式注册）。
