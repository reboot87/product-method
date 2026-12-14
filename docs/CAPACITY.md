# 容量规划（500 人同屏）

数据来源：真实压测，不是估算。命令：
`bash tools/capacity_gate.sh --players 500 --duration 1800 --moves 1`（完整 30 分钟）
与 `game-capacity-probe --players 500 --duration 30 --moves 1`（资源采样 30 秒）。

## 1. 验收口径（方案 2.2 / 6.1）

- tick P99 < 16.6ms（按 P99 定义：超预算样本 ≤ 1%）
- 广播 P99 < 50ms
- 500 人全部登录、零崩溃、零失败帧

## 2. 完整 30 分钟实测（2026-12-08 23:31 → 12-09 00:01，原始报告 `build/capacity-1800.log`）

| 指标 | 实测值 | 验收线 | 结论 |
|---|---|---|---|
| 同屏人数 | 500 全部登录 | 500 | 通过 |
| 持续时间 | 1800 秒 | 1800 秒 | 通过 |
| 位置更新 | 2,627,500 条 | — | — |
| 失败帧 | 0 | 0 | 通过 |
| tick P50 / P99 | 1ms / 2ms | P99 < 16.6ms | 通过 |
| 广播 P99 | 10ms | < 50ms | 通过 |
| 移动 RTT P99 | 65.53ms | — | — |
| tick 超预算帧 | 10 / 141,612（0.007%） | ≤ 1% | 通过 |

## 3. 进程资源实测（30 秒采样，500 人同屏，每人 1 次/秒移动）

来自 `send`/`recv` 返回值累计与 OS 进程计数（`GetProcessMemoryInfo` / `GetProcessTimes`；
Linux 用 `rusage`），不是按消息数推算。两次独立运行：

| 项 | 运行 A（未达标那次） | 运行 B（达标） |
|---|---|---|
| 门禁结果 | ok=false（tick P99=25ms） | ok=true（tick P99=16.6ms） |
| tick 超预算帧 | 38 / 1552（2.4%） | 7 / 1615（0.43%） |
| 进程发出字节 | 997,210 B / 30s ≈ 33 KB/s | 997,210 B / 30s ≈ 33 KB/s |
| 进程接收字节 | 40,296,377 B / 30s ≈ 1.34 MB/s | 39,417,900 B / 30s ≈ 1.31 MB/s |
| 峰值常驻内存 | 26.6 MB | 26.4 MB |
| CPU 消耗 | 37.17 核·秒 / 30s ≈ 1.24 核 | 39.19 核·秒 / 30s ≈ 1.31 核 |

**诚实说明波动**：短时 30 秒采样在临界值附近波动，运行 A 未达 tick 预算（2.4% 帧超
16.6ms），运行 B 达标。完整 30 分钟验收（样本 141,612 帧）稳态为 0.007% 超预算，
显著优于 1% 门禁。容量结论以**完整 30 分钟**为准；短时冒烟只作快速回归，
偶发波动不作为发布依据。这不掩盖运行 A 的失败。

## 3.1 怪物接入后的回归与修复（2026-12-11）

怪物 AI 与掉落表接入后，500 人门禁**首轮实测失败**：tick P99 = 25ms、
`tick_within_budget=false`（超预算帧 16 / 856 = 1.9% > 1%）。这与上文第 2 节
「运行 A 未达标」的性质不同——那是有已知临界波动，这次是稳定复现的回归。

定位与修复过程（对照实验，非推断）：

1. 用 HEAD 基线 worktree 同机对照：基线 P99 稳定 16.6ms、零超标，证实是本次
   改动引入，不是本机负载波动。
2. 在服务端广播阶段加按消息类型的临时计数，量出多出的流量来自
   `entity.snapshot`（14,652 条 / 3.4MB）：能看见怪物的玩家达 152 人，
   每 6 tick 一次性全发，叠加在既有 `move.snapshot` 广播上把广播阶段顶到 25ms。
3. 关闭实体快照广播做 A/B 对照，tick P99 立刻回到 16.6ms，确认唯一压力源。

修复采用**轮转投递 + 单帧广播预算**（`kEntitySnapshotBudgetPerTick = 48`），
详见 `docs/GAMEPLAY_LOOP_USE_CASES.md` 第 9.2 节。修复后（15 秒 / 500 人）：

| 指标 | 修复前 | 修复后 |
|---|---|---|
| tick P99 | 25ms（超预算 1.9%） | 16.6ms（超预算 ≤0.1%） |
| `entity.snapshot` 条数 | 14,652 | 1,657 |
| `combat.damage` 条数 | 9,451 | 979 |

代价（如实记录）：观察者多于单帧预算时，单个玩家最长要等 120 tick（2 秒）
才轮到一次位置刷新，靠客户端插值补足。若后续要让怪物位移更平滑，需把
刷新窗口与预算重新标定后重跑本门禁。

注意：以上是「探针进程（内含服务端）」的单进程资源，运行在测试机本地回环，
不代表生产环境的容器开销与跨主机网络。规划时按实测值留余量。

## 3.2 快照流量再优化与本机环境缺陷（2026-12-12）

### 3.2.1 为什么要再优化：链路抖动被流量放大

接入怪物后跑全量回归，出现两类不稳定：

- `unit_game_chaos` 偶发 SIGSEGV；
- `unit_game_server_integration` 的移动用例偶发「等不到到达帧」。

两者在 **HEAD 基线（ea58208）上同样偶发**，基线 60 次采样失败 1 次
（1.7%）——说明是**环境缺陷而非逻辑缺陷**。取证过程：

1. `unit_game_chaos` 的 SIGSEGV 经 gdb 抓到栈顶是
   `game::client::GameSession::on_message`，调用方是测试夹具里
   `FaultSession::connect` 的 lambda——延迟注入用了 detached 线程，
   会话销毁后线程仍回调已释放的 `GameSession`（use-after-free）。
   属于测试夹具缺陷，生产代码用 `retired_` + join 持生命周期，是安全的。
2. 移动用例失败时，服务端日志显示玩家移动到 90% 处**会话被关闭**
   （reason=「连接断开或读取失败」，WSA 997 = ECONNRESET）：
   弱网/本机沙箱注入的 Winsock hook 在 socket 密集时重置连接。
   连接一断，服务端清理该玩家的移动状态，客户端自然等不到终点帧。

根因是环境侧的连接重置，但**本轮改动把服务端出站流量放大了数倍**
（移动用例缓冲区消息数：基线 16 条 → 改动后 66 条），显著提高了触发概率
（失败率 1.7% → 5%）。因此优化流量本身就是修复手段：

| 优化项 | 做法 | 效果 |
|---|---|---|
| 巡逻抖动 | 巡逻点重选改用 `patrol_pick_tick` 冷却（`kPatrolRepickIntervalTicks = 60`），不再用 `tick % 3` | 怪物不再原地抖动，「实体有变化」不再恒为真 |
| 「变化」判定 | `has_change` 只算 `any_moved`，攻击不再计入（攻击不改怪物自身位置与血量） | 战斗期间不再持续按最高频率推快照 |
| 无变化时降频 | 观察者数 ≤ 单帧预算时，无变化按刷新窗口（2 秒）兜底发一次即可 | 静止场景下快照频率从 20Hz 降到 0.5Hz |
| 实体集合脏标记 | 击杀/拾取改变实体集合时置 `entity_dirty`，强制立刻推一次快照 | 死掉的怪与被拾走的掉落不会在屏幕上残留 2 秒 |

优化后移动用例失败率回落到 **1.7%（59/60），与基线持平**。

### 3.2.2 测试可诊断性改进

`unit_game_server_integration` 的等待用例此前只报「等超时」，把环境故障
伪装成逻辑缺陷。现已在 `ClientInbox` 记录断线原因，等待超时且连接已断开时
直接输出：

```
[server-integration] 未等到到达目标帧：连接断开=是 原因=连接断开: 997
```

失败一眼可归因，不必再靠插桩复现。

### 3.2.3 本机环境的已知缺陷（非项目缺陷）

本机 WorkBuddy 沙箱会向进程注入 `tsbx.dll`，hook Winsock 的
`ConnectEx/mswsock` 路径。在 socket 密集场景下会**重置连接或直接终止进程**。
表现与影响：

| 现象 | 表现 | 处置 |
|---|---|---|
| `unit_game_chaos` | 偶发 SIGSEGV（rc=139） | 已修测试夹具的 use-after-free；剩余为环境杀进程 |
| `unit_game_server_integration` | 偶发「等不到到达帧」 | 已改为显式报断线原因；剩余为环境重置连接 |
| `unit_transport_native` | 偶发失败（本轮实测 6 次中 1 次） | 未触及传输层，属既有环境抖动 |
| `capacity_500_players` | 偶发 SegFault | **根因是 AOI/移动状态的数据竞争，已修复**（见 3.2.4） |

CI 为干净环境，不受注入影响。**判定原则：任何失败都要用基线 worktree
同机对照后再定性**，不要凭直觉归因，也不要为了让门禁变绿而降低验收标准。
但也要注意：**对照只能证明「不是本次改动引入」，不能证明「不是缺陷」**——
抓到栈之后，栈帧指向的代码该修还是要修（3.2.4 就是这么查出来的）。

### 3.2.4 服务端并发缺陷：AOI 与移动状态的数据竞争（2026-12-12）

容量探针偶发段错误。gdb 抓到栈：

```
#0  std::_Hashtable<unsigned long long, std::pair<unsigned long long const, game::domain::AoiEntity>, ...>::find()
#1  game::domain::AoiGrid::remove(unsigned long long)
#2  game::server::AoiBroadcaster::remove_receiver(unsigned long long)
#3  GameServer::start()::{lambda(fw::IServerSession&, std::string)#1}   // 断线回调
#5  TcpServerSessionListener::poll_accept()::{lambda...}                  // accept 线程
#6  fw::TcpServerSession::io_loop()                                      // 会话 I/O 线程
```

**根因**：`AoiBroadcaster` 与 `MovementSystem` 内部都是 `std::unordered_map`，
且**没有任何同步**。而【移除接收者 / 移除移动状态】发生在**会话的 I/O 线程**
（断线回调），【移动 / 广播】发生在**逻辑帧线程**——两者并发操作同一个哈希表：

- `unordered_map::find` 与 `erase` 并发 → 桶链表被破坏 → 段错误；
- `std::map`/`unordered_map` 遍历期间被 `erase` → 迭代器失效 → 未定义行为。

这不是环境问题，是**真实的服务端内存安全缺陷**：任何玩家在繁忙时刻断线都可能
触发，与负载无关，只是断线越频繁越容易撞上。

修复（`game/server/` 层加锁，领域层 AoiGrid 保持纯数据结构）：

- `AoiBroadcaster`：新增 `mutable std::mutex mutex_`，所有对 `grid_` 与
  `receivers_` 的访问统一持锁；`broadcast_targets` 整段持锁，保证网格与接收者
  表来自同一份一致快照。
- `MovementSystem`：新增 `mutable std::mutex mutex_`；`find()` 由返回裸指针改为
  返回 `std::optional<MovementState>`（**副本**），消除并发移除导致的悬垂指针。

锁的粒度是「一次操作」，临界区只含 O(可见实体数) 的纯内存读写，不含任何 IO。
实测对性能无影响：

| 指标 | 修复前 | 修复后 |
|---|---|---|
| 容量门禁通过率（30s / 500 人） | 5/8（多为段错误） | **17/18** |
| tick P99 | 16.6ms（有崩溃轮次无法产出报告） | 16.6ms（8/8 轮一致） |
| 段错误 | 有 | 无 |

结论同时印证了本项目的排查纪律：**偶发崩溃先抓栈，再对照基线**。这次栈帧
直接指向了并发访问，而不是像前几轮那样指向环境注入。

### 3.2.5 权威 A* 接入后的寻路性能门禁

玩家接入服务端 A* 后，容量门禁首轮再次逼近临界：500 人每人 1 次/秒寻路，
原实现每帧节点扩展可达数十万次。A/B 定位与修复：

| 阶段 | 现象 | 结论 |
|---|---|---|
| 4000 节点单次预算 | tick P99 ≈ 100ms | 单次搜索过深 |
| 600 节点单次预算 | tick P99 ≈ 50ms | 仍不够；全量降级日志刷屏拖慢 tick |
| 预算改为 1 / 64 做 A/B | 容量门禁通过 | 确认瓶颈是节点扩展 + 日志 IO |

最终策略（不是靠降低寻路质量掩盖问题）：

- `Pathfinder` 节点表从 4 个 dense 数组（每次约 850KB 分配）改为稀疏
  `unordered_map`，消除 500 人并发寻路的分配抖动；为防 rehash 使迭代器失效，
  扩展邻居前先复制当前节点的 g 值。
- 每帧 A* 总预算 `kServerPathBudgetPerTick = 2048`、单次上限
  `kServerMaxPathExpandedNodes = 600`，用尽预算的玩家降级为直线并记录指标。
- 降级日志按 `kPathDegradeLogSampleRate = 100` 采样，`game_path_*_total`
  指标（`requests/found/degraded/rejected`）完整计数，日志与可观测性解耦。

修复后 `capacity_500_players` 通过，tick P99 回到 16.6ms。寻路指标纳入
`/metrics`，可在线观察降级比例判断是否需要扩容或调预算。

**怪物追击/巡逻/回家接入后的增量**：怪物数量由配置固定（当前 8 只），AI 每 6 tick
推进一次，且仅在无路径/路径耗尽/目标漂移 ≥2 格/换巡逻点/地图版本变化时重规划，
并受 `kMonsterRepathCooldownTicks = 12` 冷却约束——稳态下几乎不产生新搜索，不与
500 人玩家寻路争抢同一帧预算。巡逻点过滤阻挡格、刷怪落点螺旋搜索可通行格，均只在
刷怪/换点时一次性执行。寻路失败（不可达/超预算）时本 tick 停下等重规划，而非直线
穿墙。接入怪物 A* 后重跑 `capacity_500_players` 通过（15.47s），tick P99 保持在
16.6ms 预算内。

**沙箱环境抖动记录与可复现判定**：后续在 WorkBuddy 沙箱内复跑同一门禁，
`tick_p99_ms` 出现 25ms（阈值 16.6ms）、`broadcast_p99_ms` 同为 25ms，
但 P50 仍为 1ms、`failed_frames=0`，60 秒长跑同样稳定 25ms。

最初用「stash 回基线跑一次」定性为环境抖动，这个证据**不够硬**：基线那次
恰好没抖、当前这次恰好抖了，也会得到同样结果。因此补了两项硬证据：

1. **注入事实核实**：`tsbx.dll` 确实被注入容量探针进程（运行时模块列表含
   `tsbx.dll`，进程共 15 个模块），且注入同时存在于 editor_sdk / node /
   powershell。注入是事实，但注入本身不等于 25ms 的成因。
2. **交错 A/B 对照**（`tools/capacity_ab.sh`，同一时段、A/B 交替、各 3 轮，
   基线为无怪物 A* 的 `b11e305`，独立 worktree 编译、不动主工作区）：

   | 轮次 | 当前 HEAD | 基线 b11e305 |
   |---|---|---|
   | 1 | ok=false, 25ms | ok=false, 25ms |
   | 2 | ok=false, 25ms | ok=false, 25ms |
   | 3 | ok=false, 25ms | ok=false, 50ms |

   当前版 3/3 失败，基线 3/3 失败且更差（50ms）。**两版同样失败证明退化不由
   本次改动引入**，这是「相对判据」而非「绝对判据」——不降低 16.6ms 验收线，
   只改变归因方式。

还核对了计时口径：`tick_latency` 测的是 `run_tick()` 的执行耗时
（handler → tick_action → broadcaster），`sleep_until` 不计入；`percentile()`
返回桶上界，25ms 的真实含义是「≥1% 的帧落在 16.6–25ms 桶」，不是精确 25ms。
广播写 socket 被包在 tick 耗时内，因此沙箱 Winsock hook 可以影响该指标，
但具体成因不由本记录断言。

**以后怎么确认「抖动回来了还是代码退化了」**：

```bash
bash tools/capacity_ab.sh --rounds 3 --duration 15
```

判据由脚本自动输出 `VERDICT=`：两版都失败 → `ENV_JITTER`；两版都通过 →
`NO_REGRESSION`；当前版失败率显著高于基线 → `CODE_REGRESSION`（必须修代码）。
严禁只跑当前版失败一次就归因环境，也不得因单次失败放宽 16.6ms 门槛。
外网/裸机环境的有效门禁数据仍以上述 15.47s 通过记录为准。

## 4. 扩展建议

- 单实例按 500 人同屏规划：约 1.3 核、27 MB 常驻内存、1.3 MB/s 入站带宽（回环实测）。
- 生产按 2 倍余量预留：≥ 3 核、≥ 256 MB 内存（含 OS/运行时）、≥ 5 MB/s 网络。
- 广播是主要成本：`move.snapshot` 聚合 + 预算轮转已把 O(n²) 降为 O(n)；
  同屏人数翻倍前先重跑容量门禁，不要凭直觉扩容。
- 存档写入已异步化，DB IO 不占 tick 预算；但 SQLite 单写者仍是吞吐上限，
  超过单实例容量应分片而非堆连接数。
- **跨线程状态一律加锁**：AOI 网格与移动状态由逻辑帧线程写、断线回调线程删，
  这类「读多写少但会删」的容器必须加锁——无锁哈希表在并发 erase 下必然偶发崩溃。
  新增跨线程共享状态时，优先在服务端层（`game/server/`）加锁，
  领域层（`game/domain/`）保持纯数据结构。

## 5. 复现步骤

```bash
cmake --build build/release --target game-capacity-probe
bash tools/capacity_gate.sh --duration 1800       # 完整验收
bash tools/capacity_gate.sh                        # 30 秒冒烟
./build/release/bin/game-capacity-probe --players 500 --duration 30 --moves 1
```
