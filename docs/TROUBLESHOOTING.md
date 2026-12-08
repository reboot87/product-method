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

- `docker/Dockerfile` 使用 `gcc:12-bookworm` 构建、`debian:bookworm-slim` 运行，
  两者必须同代：用 `gcc:13` 编出的二进制依赖 `GLIBCXX_3.4.32`，bookworm-slim
  的 libstdc++ 只有 3.4.30，容器一启动就报版本缺失。
- `.dockerignore` 必须放在**构建上下文根目录**（仓库根），放在 `docker/` 下不生效；
  否则本机 `build/` 里的旧 `CMakeCache.txt` 会进镜像，cmake 报
  "current CMakeCache.txt directory ... is different"。
- configure 阶段会检查 SDL 依赖（项目约定缺依赖即失败），所以构建阶段需要装
  `libsdl2-dev libsdl2-ttf-dev libsdl2-mixer-dev`；运行镜像不含 SDL（只跑服务端）。
- 先 `bash tools/verify_vendor.sh && bash tools/prepare_vendor.sh` 确保 vendor 就绪。
- 非 root 运行（uid 10001），存档挂 `/app/data` 卷，确保卷对 10001 可写。

## 现象 9：容器起来了但配置全是默认值

镜像内 `APP_*` 变量名按「配置键的 `.` 转 `_` 并全大写」生成。键名自带下划线时
（如 `server.game_listen_endpoint`），反推会把 `_` 也当 `.`，环境变量被静默忽略。
服务端已在 `game_server_main.cpp` 显式注册这四个键；新增同类键时也要一起注册。

写成 `APP_GAME_LISTEN_ENDPOINT` 不会生效，必须是 `APP_SERVER_GAME_LISTEN_ENDPOINT`。

## 现象 10：本机 Docker 相关环境坑

- 同时存在 `HTTP_PROXY`/`http_proxy` 这类大小写重复变量时，Docker Desktop 后端
  会退出（日志：`backend exited before becoming ready: exit status 5`）。
  启动前用 `env -u http_proxy -u https_proxy <Docker Desktop.exe>` 清理小写副本。
- Windows 保留端口范围（如 8977-9276）不能做容器宿主端口；用
  `netsh interface ipv4 show excludedportrange protocol=tcp` 查看，避开即可。
- Docker Hub 直连不通时，可从可达镜像源预拉基础镜像再 `docker tag` 成
  `gcc:12-bookworm` / `debian:bookworm-slim`；apt 阶段用 `--build-arg` 传代理。
