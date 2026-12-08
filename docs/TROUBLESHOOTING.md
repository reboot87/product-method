# 故障排查手册

按现象定位，先看证据再改代码。所有结论以日志/指标/复现为准，不接受猜测。

## 现象 1：客户端连不上服务端

| 检查项 | 命令/指标 | 正常表现 |
|---|---|---|
| 监听端点 | 启动日志「监听端点」 | 非 `tcp://127.0.0.1:0` |
| 存活 | `curl <ops>/healthz` | 200 |
| 就绪 | `curl <ops>/readyz` | 200（停机中会先变 503） |
| 防火墙 | 检查 19090 / 9090 | 放行 |
| 每 IP 连接数 | 服务端日志/审计 | 未触发限流 |

注意：默认 `--listen tcp://127.0.0.1:0` 是本地开发值（端口 0 由系统分配）。
生产必须显式指定 `0.0.0.0` 与固定端口，否则外部连不上。

## 现象 2：tick P99 突然升高

1. 看 `/metrics` 的 `game_tick_latency_ms` 直方图与 `game_broadcast_latency_ms`。
2. 若广播延迟同步升高：多半是同屏人数增加导致位置广播放大。
   服务端已用 `move.snapshot` 按会话聚合 + 广播预算轮转 + 快照实体上限把 O(n²) 降到 O(n)。
   检查 `kMaxBroadcastEntitiesPerTick` / `kMaxSnapshotEntities` 是否被人改大。
3. 若只有 tick 升高：查是否有同步 DB 写混进逻辑帧。位置落库已改为独立线程批量写，
   不允许在 tick 里直接调 `repository_->save`。
4. 复现：`bash tools/capacity_gate.sh --players 500 --duration 60 --moves 1`。

## 现象 3：角色位置瞬移 / 不走动

- 根因通常是服务端直接把坐标设成目标点。正确行为：`move.request` 只设目标，
  服务端逐 tick 推进，`move.update` / `move.snapshot` 携带**当前进度点**。
- 客户端预测速度必须与服务端一致（`kMoveSpeedUnitsPerSecond`），
  和解时小偏差保留本地目标继续走，大偏差才吸附。
- 回归测试：`unit_game_server_integration` 的移动用例（验证出现中间坐标）。

## 现象 4：存档损坏或角色丢失

```bash
game-ops-tool inspect --db <存档>          # 先看完整性与玩家数
game-ops-tool restore --db <存档> --from <最近备份>
bash tools/backup_restore_drill.sh          # 验证恢复链路本身
```

- WAL 模式下 `game.db` 单独拷贝可能丢在途事务；备份/恢复必须用 `game-ops-tool`
  （SQLite 在线备份 API），不要直接 `cp` 数据库文件。
- 若 `inspect` 报完整性失败，停止写入，从最近备份恢复；不要试图在坏库上继续写。

## 现象 5：部署/回滚失败

- `bash tools/deployment_gate.sh` 可复现全流程。
- 「版本已存在」：版本目录不可覆盖，换新版本名或手工清理旧目录（先确认无在用）。
- 「目标版本校验不通过」：目标版本缺 `bin/game-server`、`bin/game-ops-tool` 或 `manifest.txt`。
- 回滚后存档版本不符：`restore` 用目标版本部署前的备份；确认备份时间早于 schema 变更。
- 任何失败都应保持 `current` 不变——脚本在切换前完成所有校验。

## 现象 6：日志/界面中文方块

客户端需要中文字体：`assets/fonts/NotoSansSC-Subset.otf`。缺失时回退字体会显示方块。
检查字体文件是否存在、`locate_font()` 是否找到子集字体（见 `game_client_main.cpp`）。

## 现象 7：测试偶发被杀 / 进程消失

本工作环境注入了 `tsbx.dll`，hook Winsock `ConnectEx`，在 socket 密集场景
（500 人容量、混沌测试）可能偶发终止测试进程——这是**环境注入缺陷**，不是产品缺陷，
CI 干净环境不受影响。判别方法：看进程退出信号与是否伴随注入 warning；
用协议层采样（中间坐标帧数）而非截图来证明行为。

## 现象 8：Docker 构建失败

- `docker/Dockerfile` 使用 `gcc:13-bookworm` 构建、`debian:bookworm-slim` 运行。
- configure 阶段会检查 SDL 依赖（项目约定缺依赖即失败），所以构建阶段需要装
  `libsdl2-dev libsdl2-ttf-dev libsdl2-mixer-dev`；运行镜像不含 SDL（只跑服务端）。
- 先 `bash tools/verify_vendor.sh && bash tools/prepare_vendor.sh` 确保 vendor 就绪。
- 非 root 运行（uid 10001），存档挂 `/app/data` 卷，确保卷对 10001 可写。
