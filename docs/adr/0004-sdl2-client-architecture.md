# ADR-0004：SDL2 客户端架构与网络回调边界

- 状态：已采纳
- 日期：2026-12-06
- 关联：`GAME_TECH_PLAN.md` 7（客户端设计）、5（协议设计）；`docs/PROTOCOL.md`

## 背景

第 7 步要求交付完整 SDL2 客户端，而不是演示窗口：必须包含渲染、输入、
音频、UI、断线重连与登录态恢复，并与服务端共用协议契约。

现有 `fw::ISession` 的推送回调运行在会话自己的 I/O 线程上。若在该回调里
直接修改场景、触发音频、发送网络消息或释放会话对象，会引入三类问题：

1. 渲染线程与 I/O 线程同时读写实体状态，产生数据竞争；
2. 回调里做重逻辑会阻塞收发，影响心跳与服务端推送；
3. 断开时释放最后一个会话引用会在 I/O 线程上 join 自己，造成死锁（与
   ADR-0003 中服务端遇到的问题同构）。

## 决策

### 1. 网络回调只入队，渲染帧统一消费

`GameSession` 持有 `MessageQueue`，`on_push` 只把消息放入有上限的队列。
`GameClientApp::pump_once` 在每帧开始 drain 队列，依次更新 `WorldState`、
播放音效、刷新 UI。

**理由**：场景状态只有一个写者（渲染主线程），不需要细粒度锁；
队列有上限，长时间卡顿后不会一次性消费大量陈旧快照。

### 2. 会话生命周期由主线程管理，断开会话延迟回收

`on_close` 只置状态与退避时间，不调用 `close()`。旧会话移入 `retired_`，
由下一帧的 `update()` 在主线程析构并 join。重连时创建全新会话实例，
因为 `ISession` 的 `close()` 是一次性终态，不能复用。

### 3. 重连后自动恢复登录态

`GameSession` 记住 `login_required_`。每次连接成功后先发 `session.hello`，
收到兼容的 `session.hello_ok` 再发 `session.login`。登录成功后重置退避计数。
版本不兼容进入 `Failed`，不做无意义重连。

### 4. 预测只影响画面，不替代服务端权威

点击/键盘输入生成目标点，客户端按固定速度向目标推进，便于操作反馈。
服务端 `move.update` 到达后，按 tick 移除已确认的 pending move，并把权威
坐标作为新的预测起点。伤害、掉落、任务进度等一律只显示服务端结果。

### 5. 渲染/音频/网络全部可注入

`IRenderer`、`IAudio`、`GameSession::SessionFactory` 都可以替换。
生产入口使用 `SdlRenderer` + `MixerAudio` + TCP 会话；CI 用 `NullRenderer`
与 `NullAudio` 跑无显示器帧循环，同时保留真实进程自测验证装配。

### 6. SDL_ttf / SDL_mixer 是必需依赖

字体优先随仓库分发 Noto Sans SC 的 GB2312 常用字子集（含 OFL 许可证），
确保日志与聊天中的中文正常渲染；DejaVu Sans 仅作兼容回退。
音效和 BGM 由内存 PCM 合成，不引入外部素材。依赖缺失时构建或启动明确失败，
不静默降级。

### 7. 画面全部程序化生成

地形瓦片（草地/土路/河流）、树木岩石花朵、角色造型、移动与战斗特效、
HUD 图标全部由 `renderer.cpp` 中的 SDL 绘制代码生成，按世界坐标的确定性哈希
选择地形变体与装饰位置，不加载外部贴图、不调用图像生成服务。
这一决策的代价是画面风格受限于几何绘制（非美术贴图级别），收益是零素材依赖、
零供应链风险、确定性可复现，且渲染改造被限制在 `SdlRenderer::Impl` 内，
不影响协议、场景状态与输入层。

## 代价

- 消息消费延迟最多一帧（16.6ms）；对移动插值与 UI 反馈可接受。
- Null 实现会绕过真实 SDL  API，因此必须额外运行 `unit_game_client` 中的
  SDL/SDL_mixer 真实初始化用例，以及 `game-client --self-test` 进程级用例。
- 每帧全量重绘 HUD 文本，文本纹理靠缓存复用；极端长聊天记录会受限长裁剪。

## 后果

- `game_client` 只允许依赖 framework 与 game_protocol；架构门禁禁止反向依赖
  `game/domain`、`game/server`、`game/apps`、`game/infrastructure`。
- 协议字段变更会同时触发客户端载荷校验测试失败，客户端不能偷偷放宽 schema。
- UDP 通道落地后，`GameSession` 可以扩展第二条通道，但场景状态消费模型不变。
