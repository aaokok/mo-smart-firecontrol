# Route B3 联机同步架构与协议规范

## B3 v2 准入与验收

仅在全员知情的隔离 LAN 使用。以下两项位于 DLL 同目录 `SmartFireControl.ini` 的 `[SmartFireControl]` 节。新文件及旧配置缺项均默认 `ExperimentalLAN=1`、`ExpectedLanParticipants=0`（自动匹配 2–8 人），开箱即用；如需禁用 LAN 可显式设 `ExperimentalLAN=0`，如需锁定人数可设 `ExpectedLanParticipants=2..8`。显式填写非法值以及 Internet/未知会话均不启用。修改后需重启。下例为默认自动人数配置。

```ini
[SmartFireControl]
ExperimentalLAN=1
ExpectedLanParticipants=0
```

| 环境 | 本机操作 | 同步事件 |
|---|---|---|
| 战役、遭遇战中的活动玩家 | 单机模式和快捷键可用 | 不收发 B3 |
| Internet、未知模式、已禁用 LAN、单机录像 | 禁用 | 禁用 |
| 实验 LAN 等待确认 | 禁用求解、保护与诊断 | 只可发送一次 F5，接收兼容信息。禁止 F2/F3 |
| 实验 LAN 已就绪的选手 | Debug 默认关闭，Auto 默认全军，本机模式同步后可求解 | 按 F4 同步状态执行有效选手的事件 |
| 实验 LAN 初始观战者 | 仅在等待时发送 F5，禁用本机求解 | 就绪后只接收 |
| 战败观战、实验 LAN 录像 | 不发包，不运行本机求解 | 满足同一份兼容条件后按同步事件执行 |

1. `SessionClass::MPlayerCount` 与 `IsHumanPlayer` 阵营数必须相符（2～8，含初始观战者，不含 AI）；填固定人数时还必须等于该值。初始观战身份取 `IsInitiallyObserver()`。首次有效名册固定，之后人数、成员、角色或兼容信息改变则本局停用。切图或读档后重新确认。
2. F5 由每个端点独立发出，包括模式关闭的 Debug 端。队列满时下个发送帧重试，入队成功后等待同步回送。只按执行流里的不同阵营计数，本机也需回送。没有超时放行或自动缩减人数。F4 仅同步模式，不能替代 F5。
3. 自 v0.6.0 起，构建指纹涵盖根目录 `CMakeLists.txt`、正式 DLL 源码与头文件、YRpp 头文件及编译器版本，文本输入统一换行，排除 `cmake/Offline.cmake`、`sim/` 和 `src/bench/`。Debug 与 Auto 共享构建指纹。取组合摘要 SHA-256 的前 32 位，再混入受支持的 Ares 时间戳和两张阵营位图。另计算只读核心摘要：需有地图名、底层规则、完整的三个核心类型表及受支持的 Ares 数据。摘要纳入地图基本名、引擎校验值（若有）、选定的全局、单位、武器、弹头字段及已加载的 Ares Verses 和许可标志。输入不可信时不确认；会话切换/重置清除缓存，基本绑定变化立即失效，表内数据每 150 逻辑帧复核一次。F5 确认的是兼容信号和核心摘要，并非身份认证或完整规则/地图验证。仍须单独核对同批构建、完整规则与地图，不与旧构建混用。旧端独立发出的指令无法由新端控制。
4. 全员确认后，只有已同步开启的非观战选手可发出 F2/F3。本机等待 F4 回送与当前模式一致后才运行联机求解和保护。接收端只看同步状态。F4 关闭落地后拒绝后续战斗事件，无法撤回排在关闭事件前的指令，也无法区分跨越关闭再开启的旧请求。手动指令代次仍待实现。
5. `[MP-B3][WAIT]` 显示人数及位图，`[MP-B3][CAP]` 显示收到的确认，`ready=1` 表示收齐。`blocked=1` 或 `[MP-B3][BLOCKED]` 表示本局停用。若引擎不转发初始观战端事件，或录像缺少名册或确认记录，保持禁用。勿以减少期望人数绕过等待。

**实机验收仍待进行**。用 Debug 关闭、Auto 和初始观战端各一份，同步记录各端的名册、F5 位图、模式变化、实际执行数和校验和。分开验证正常加入、少一份确认、错误规则、掉线、读档、录像和队列拥塞。观战者只能提交兼容信息，录像必须零发送。缺少确认时本版应保持 F2/F3 零发送、零执行。离线 T10、T11 和 T16 只验证共享策略及事件先后，未验证引擎字段、封包或传输。

## 1. Route B3 设计

| 方案 | 同步安全 | 移动开火 / 移动停火 | 无红框闪烁 | 协议侵入度 | 结论 |
| :--- | :---: | :---: | :---: | :---: | :--- |
| 直接调用 `SetTarget`（单机 Track 1） | 必不同步 | 支持 | 支持 | 无 | 仅限单机/遭遇战 |
| 纯原版 `MegaMission` / `Idle`（Track 2） | 同步 | **不支持（强行急停）** | **不支持（7 帧红框）** | 零 Hook | 实战手感严重退化 |
| **Route B3（`Archive 0x1E` 哨兵通道 + `Hook E`）** | 依赖全员兼容和同步事件流 | **完整保留** | **完整保留** | **仅增 1 个 Hook，不改网络包长表** | **采用方案** |

### 核心原理
1. **本地决策、全网同帧执行**：火控求解器（`FireControlSolver`）与 1 帧熔断护盾（`RunFastCeaseFireGuard`）只在开启火控的玩家本机运行，**在联机模式下严禁直接修改任何单位状态**。
2. **复用原版 10 字节 `EventType::Archive (0x1E)`**：
   - `EventClass::Archive` 原生携带两个 5 字节 `TargetClass`（`Whom1` + `Whom2`，共 10 字节负载），由 `gamemd.exe`、`Ares.dll`、`cncnet5.dll` 原生打包、压缩、广播、ACK 重传、并按 `CurrentFrame + MaxAhead` 排入所有客户端的 `DoList`。
   - 合法单位的 `TargetClass::m_RTTI` 恒为 `AbstractType::Abstract (0x34)`。我们把 `Whom1.m_RTTI` 设为非 `0x34` 的哨兵标记（`0xF1`~`0xF5`），这样：
     - `Hook E @ 0x004C6CB0`（`EventClass::Execute` 入口）识别哨兵并确定性执行静默切靶/停火；
     - 返回 `0` 交回原版函数后，原版 `Whom1.As_Techno()` 因 `m_RTTI != 0x34` 返回 `nullptr`，原版代码自动安全空转（无副作用）。
3. **观战同步**。初始观战端仅发送兼容确认，与选手一起按同步事件执行。战败观战端和录像不发包。

---

## 2. 10 字节哨兵包线协议（`EventType::Archive = 0x1E`）

所有哨兵包均满足 `pEvent->Type == EventType::Archive` 且 `Whom1.m_RTTI ∈ {0xF1, 0xF2, 0xF3, 0xF4, 0xF5}`；`pEvent->HouseIndex` 由游戏引擎自动校验并标识发送方阵营。

| Tag (`Whom1.m_RTTI`) | 名称 | `Whom1.m_ID` (4B) | `Whom2.m_ID` (4B) | `Whom2.m_RTTI` (1B) | 语义 |
| :---: | :--- | :--- | :--- | :---: | :--- |
| **`0xF1`** | `Ping` | `sampleUnitUid` | `0x53460000 \| seq16` | `0xA5` | 手动同步自检（`Shift+F12`），核对双端 `UniqueID` / 阵营 / 血量 |
| **`0xF2`** | `SilentRetarget` | `unitUid` | `targetUid` | `0xA0 \| flags` | 静默切靶：`bit0=senderWasMoving`，`bit1=isSpecialChannel` |
| **`0xF3`** | `SilentCeaseFire` | `unitUid` | `0x53460000 \| (reason4 << 12) \| seq12` | `0xA3` | 静默停火，携带停火原因码（见下表）供接收端防过期校验 |
| **`0xF4`** | `ModeStatus` | `0x53460000 \| (protoVer8 << 8) \| mode8` | `0x53460000 \| seq16` | `0xA4` | 玩家按 `F8` 切换模式时向对手与观战者透明广播当前火控状态 |
| **`0xF5`** | `Capability` | 兼容指纹 | 引擎规则校验值 | 协议版本 `2` | 不同阵营的兼容确认，含初始观战者 |

### `CeaseFireReason` 原因码（`0xF3` bits 12..15）
| 值 | 枚举名 | 接收端 `Hook E` 确定性防过期判定 |
| :---: | :--- | :--- |
| `0` | `General` | 只要单位存活且归属发送方即执行 |
| `1` | `AntiHealNegFP` | 仅当单位自身或敞篷载具乘客此刻仍满足 `FirepowerMultiplier <= 0.0` 时执行（避免 Debuff 已结束仍误停火） |
| `2` | `InvulnShell` | 仅当单位或敞篷乘客当前目标此刻仍处于铁幕或 `ArmorMultiplier >= 5.0` 时执行（避免铁幕已散/已换目标仍误停火） |
| `3` | `MindOverload` | 仅当无限心控单位当前控制槽 `ControlNodes.Count >= OverloadSafe` 时执行 |
| `4` | `UnintendedFriendly` | 仅当非狂暴单位当前目标仍为己方/盟友时执行 |
| `5` | `SolverClear` | 求解器主动清空（如悬崖 LOS 阻塞、严峻 AOE 误伤熔断），无条件执行 |

---

## 3. 针对真实 `MaxAhead`（21~42 帧）的四大防线

实测 MO 3.3.6 局域网 `MaxAhead` 开局为 `42 帧`、稳定后降至 `21 帧`（`SendRate = 7`）。为避免延迟窗口引发刷包、过量集火或指令打架，实现包含四道机制：

1. **在途指令去重表（1024 槽开放定址，零堆分配）**：
   - 动态 TTL：`clamp(SessionClass::Instance.MaxAhead + SessionClass::Instance.FrameSendRate + 4, 12, 96)`。
   - 联机 Guard 仅在可用发送帧检测，收到回包后核销。实际停火还要等待网络事件落地。
   - 切靶防抖：若同一单位已有在途切靶且目标仍存活，至少间隔 `clamp(MaxAhead + FrameSendRate, 12, 64)` 帧才允许换发新目标；若在途目标已死亡或已进入无敌壳，则立刻放行重选。
2. **虚拟目标前瞻（Virtual Target Lookahead）**：
   - 在 [shooter_builder.cpp](../../src/solver/shooter_builder.cpp) 中，若单位有未过期且仍存活的在途 `PendingRetarget`，直接将该目标视作单位的虚拟当前目标 `CurEnemyIdx`。
   - 此时预留属于预测，不能证明动作最终执行。
3. **发送帧对齐、单帧限流与人类指令带宽保留**：
   - **发送帧对齐（防大团战拉扯吃操作）**：在 `COMM_PROTOCOL_MULTI_E_COMP`（`FrameSendRate > 1`，实测 7 帧）下，联机 Guard 与求解器仅在 `Frame > 0 && Frame % FrameSendRate == 0` 触发发包——紧接 `Queue_AI()` 抽干 `OutList`，非发送帧火控对 `OutList` 的占用恒为 `0`，确保人类全选 100+ 单位拉扯独享完整 128 槽。
   - 普通切靶：`<= 16 包/帧` 且 `EventClass::OutList.Count < 96`（`OutList` 容量 128，至少保留 32 槽给人类/系统指令）。
   - 紧急停火熔断（如反治疗/无敌壳）：享有 `+4` 优先级余量（`<= 20 包/帧` 且 `OutList.Count < 104`）。
4. **人类手动操作优先 + `MaxAhead` 延迟补偿**：
   - 手动操作在本机清除在途记录并增加 `MaxAhead` 冷却补偿。已入队事件仍可能与手动操作交错。

---

## 4. 引擎函数确定性与只读安全表

在联机模式下，**凡是在 `Hook A`（仅本机运行）调用的引擎函数必须 100% 只读且绝不推进 `ScenarioClass::Random`**；凡是在 `Hook E`（全员同帧运行）调用的函数必须 100% 确定性且不得依赖本机状态（如 `HouseClass::CurrentPlayer`、`IsSelected`、HUD 开关等）。

| 引擎函数 | 地址 | 是否碰 RNG | 联机 `Hook A` | 联机 `Hook E` | 备注 |
| :--- | :---: | :---: | :---: | :---: | :--- |
| `TechnoClass::SelectWeapon` | `0x006F3330` | 否 | 安全 | 安全 | 纯读取武器槽选择 |
| `TechnoClass::GetFireError` | `0x006FC0B0` | 否 | 只读 | 只读 | 保持既有第三参数，参数语义待实测。接收端遇到 REARM/BUSY 时额外检查 IsCloseEnough |
| `TechnoClass::IsCloseEnough` | `0x006F77B0` | 否 | 安全 | 安全 | 穿透 `REARM` 直接测距+LOS |
| `TargetClass::As_Techno` | `0x006E6F20` | 否 | 安全 | 安全 | 通过 `UniqueID` 确定性查找对象 |
| `CaptureManagerClass::CanCapture` | — | 否 | 安全 | 安全 | 心控免疫/满槽判定 |
| `TemporalClass::CanWarpTarget` | — | 否 | 安全 | 安全 | 时空抹除合法性判定 |
| `TechnoClass::SetTarget` | — | 否 | **禁止** | **安全（仅此调用）** | 改写 `TarCom`，不中断移动 |
| `TechnoClass::GetROF` | — | **是！** | **严格禁止** | **严格禁止** | 内部调用随机数，本插件已用纯只读 `ComputeReadOnlyROF` 替代 |
| `TechnoClass::GreatestThreat` | — | **是！** | **严格禁止** | **严格禁止** | 内部随机扰动且高开销 |
| `MapClass::Map_Cell` / `TAction 16` | — | 否（但按本机 `PlayerPtr` 差异改状态） | **禁止** | **禁止** | 会导致双端 `IsVisionary` 不一致而不同步 |

---

## 5. 比赛对照测试合规与 UX 约定

- **实验 LAN 需全员确认**。Debug 初始关闭，Auto 在准入后请求全军模式。
- **单机偏好自动恢复**：同一进程内从联机返回单机遭遇战时，自动恢复 `SmartFireControl.ini` 保存的单机模式。
- **模式广播**。初始模式与 F8 变更通过 F4 同步。F4 或 F5 版本不匹配时，本局禁用 B3。
- **录像与观战**。参见本文开头的权限表。
- **快捷键总览**：
  - `F8`：切换火控模式（`关闭 -> 仅选中单位 -> 全军自动`）
  - `F7`：显隐左上角 HUD；`Shift+F7`：切换极简 / 详细遥测 HUD
  - `Shift+F12` 在下一个可用发送帧请求诊断 Ping。
  - `F9`：导出只读决策快照（`SmartFireControl_snapshot_f<N>.json`，无游戏状态副作用）
  - **注意**：切勿使用裸 `F10`（会触发 Win32 `WM_SYSKEYDOWN` 菜单挂起，导致游戏画面冻结直至鼠标点击）。
