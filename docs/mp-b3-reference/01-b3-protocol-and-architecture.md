# Route B3 联机同步架构与协议规范

## 1. 为什么选择 Route B3（而不是纯 Track 2 或直接写内存）

| 方案 | 同步安全 | 移动开火 / 移动停火 | 无红框闪烁 | 协议侵入度 | 结论 |
| :--- | :---: | :---: | :---: | :---: | :--- |
| 直接调用 `SetTarget`（单机 Track 1） | 必不同步 | 支持 | 支持 | 无 | 仅限单机/遭遇战 |
| 纯原版 `MegaMission` / `Idle`（Track 2） | 同步 | **不支持（强行急停）** | **不支持（7 帧红框）** | 零 Hook | 实战手感严重退化 |
| **Route B3（`Archive 0x1E` 哨兵通道 + `Hook E`）** | **100% 严格帧同步** | **完整保留** | **完整保留** | **仅增 1 个 Hook，不改网络包长表** | **采用方案** |

### 核心原理
1. **本地决策、全网同帧执行**：火控求解器（`FireControlSolver`）与 1 帧熔断护盾（`RunFastCeaseFireGuard`）只在开启火控的玩家本机运行，**在联机模式下严禁直接修改任何单位状态**。
2. **复用原版 10 字节 `EventType::Archive (0x1E)`**：
   - `EventClass::Archive` 原生携带两个 5 字节 `TargetClass`（`Whom1` + `Whom2`，共 10 字节负载），由 `gamemd.exe`、`Ares.dll`、`cncnet5.dll` 原生打包、压缩、广播、ACK 重传、并按 `CurrentFrame + MaxAhead` 排入所有客户端的 `DoList`。
   - 合法单位的 `TargetClass::m_RTTI` 恒为 `AbstractType::Abstract (0x34)`。我们把 `Whom1.m_RTTI` 设为非 `0x34` 的哨兵标记（`0xF1`~`0xF4`），这样：
     - `Hook E @ 0x004C6CB0`（`EventClass::Execute` 入口）识别哨兵并确定性执行静默切靶/停火；
     - 返回 `0` 交回原版函数后，原版 `Whom1.As_Techno()` 因 `m_RTTI != 0x34` 返回 `nullptr`，原版代码自动安全空转（无副作用）。
3. **观战者（Observer）透明同步**：观战端从不运行求解器、不发包，但同样运行 `Hook E`，与选手在同一逻辑帧执行完全相同的 `SetTarget` / `CeaseFire`，确保观战视角与录像 100% 同步。

---

## 2. 10 字节哨兵包线协议（`EventType::Archive = 0x1E`）

所有哨兵包均满足 `pEvent->Type == EventType::Archive` 且 `Whom1.m_RTTI ∈ {0xF1, 0xF2, 0xF3, 0xF4}`；`pEvent->HouseIndex` 由游戏引擎自动校验并标识发送方阵营。

| Tag (`Whom1.m_RTTI`) | 名称 | `Whom1.m_ID` (4B) | `Whom2.m_ID` (4B) | `Whom2.m_RTTI` (1B) | 语义 |
| :---: | :--- | :--- | :--- | :---: | :--- |
| **`0xF1`** | `Ping` | `sampleUnitUid` | `0x53460000 \| seq16` | `0xA5` | 手动同步自检（`Shift+F12`），核对双端 `UniqueID` / 阵营 / 血量 |
| **`0xF2`** | `SilentRetarget` | `unitUid` | `targetUid` | `0xA0 \| flags` | 静默切靶：`bit0=senderWasMoving`，`bit1=isSpecialChannel` |
| **`0xF3`** | `SilentCeaseFire` | `unitUid` | `0x53460000 \| (reason4 << 12) \| seq12` | `0xA3` | 静默停火，携带停火原因码（见下表）供接收端防过期校验 |
| **`0xF4`** | `ModeStatus` | `0x53460000 \| (protoVer8 << 8) \| mode8` | `0x53460000 \| seq16` | `0xA4` | 玩家按 `F8` 切换模式时向对手与观战者透明广播当前火控状态 |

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
   - 防止 1 帧 `RunFastCeaseFireGuard` 与 4 帧 `FireControlSolver` 在指令尚未落地前反复重发相同指令；收到本方回包执行时立即清除对应表项。
   - 切靶防抖：若同一单位已有在途切靶且目标仍存活，至少间隔 `clamp(MaxAhead + FrameSendRate, 12, 64)` 帧才允许换发新目标；若在途目标已死亡或已进入无敌壳，则立刻放行重选。
2. **虚拟目标前瞻（Virtual Target Lookahead）**：
   - 在 [shooter_builder.cpp](../../src/solver/shooter_builder.cpp) 中，若单位有未过期且仍存活的在途 `PendingRetarget`，直接将该目标视作单位的虚拟当前目标 `CurEnemyIdx`。
   - 效果：在 21~42 帧飞行窗口内，求解器能正确扣除该单位的 `AllocHp` 预留伤害，避免多辆坦克在延迟期间重复集火同一残血敌人，同时 0 冗余发包。
3. **发送帧对齐、单帧限流与人类指令带宽保留**：
   - **发送帧对齐（防大团战拉扯吃操作）**：在 `COMM_PROTOCOL_MULTI_E_COMP`（`FrameSendRate > 1`，实测 7 帧）下，联机 Guard 与求解器仅在 `Frame > 0 && Frame % FrameSendRate == 0` 触发发包——紧接 `Queue_AI()` 抽干 `OutList`，非发送帧火控对 `OutList` 的占用恒为 `0`，确保人类全选 100+ 单位拉扯独享完整 128 槽。
   - 普通切靶：`<= 16 包/帧` 且 `EventClass::OutList.Count < 96`（`OutList` 容量 128，至少保留 32 槽给人类/系统指令）。
   - 紧急停火熔断（如反治疗/无敌壳）：享有 `+4` 优先级余量（`<= 20 包/帧` 且 `OutList.Count < 104`）。
4. **人类手动操作优先 + `MaxAhead` 延迟补偿**：
   - `Hook C1` / `Hook C2` 捕获玩家手动点击攻击/停火/部署时，保护窗自动叠加 `SessionClass::Instance.MaxAhead`，确保保护时间从命令**实际生效帧**算起，同时立即清空该单位的在途火控表项。

---

## 4. 引擎函数确定性与只读安全表

在联机模式下，**凡是在 `Hook A`（仅本机运行）调用的引擎函数必须 100% 只读且绝不推进 `ScenarioClass::Random`**；凡是在 `Hook E`（全员同帧运行）调用的函数必须 100% 确定性且不得依赖本机状态（如 `HouseClass::CurrentPlayer`、`IsSelected`、HUD 开关等）。

| 引擎函数 | 地址 | 是否碰 RNG | 联机 `Hook A` | 联机 `Hook E` | 备注 |
| :--- | :---: | :---: | :---: | :---: | :--- |
| `TechnoClass::SelectWeapon` | `0x006F3330` | 否 | 安全 | 安全 | 纯读取武器槽选择 |
| `TechnoClass::GetFireError` | `0x006FC0B0` | 否 | 安全 | 安全 | `checkRange=true` 含原生悬崖/围墙 LOS 检测 |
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

- **联机默认关闭**：每次进入联机对局，第一逻辑帧强制将模式设为 `Off`（不覆盖玩家 `SmartFireControl.ini` 中的单机偏好），避免未约定情况下误开。
- **单机偏好自动恢复**：同一进程内从联机返回单机遭遇战时，自动恢复 `SmartFireControl.ini` 保存的单机模式。
- **状态透明广播与版本熔断**：玩家在联机按 `F8` 切换模式（或 Auto 版开局延至首个发送帧）时，通过 `0xF4` 广播给对手与观战者（队列满时自动重试）；若收到不匹配的协议版本号（`protoVer != kProtocolVersion`），本机立刻触发告警并熔断禁发战斗包。
- **录像回放与战败观战保护**：当 `SessionClass::Instance.Play != 0`（录像回放）或本机玩家处于观战 / 战败观战状态（`Defeated` / `IsCurrentPlayerDefeatedObserver`）时，自动禁跑 `Hook A` 本地求解与发包，仅由 `Hook E` 确定性同步执行/重放 B3 事件。
- **快捷键总览**：
  - `F8`：切换火控模式（`关闭 -> 仅选中单位 -> 全军自动`）
  - `F7`：显隐左上角 HUD；`Shift+F7`：切换极简 / 详细遥测 HUD
  - `Shift+F12`：发送 B3 同步自检暗号包（验证双端 DLL 版本与通道连通）
  - `F9`：导出只读决策快照（`SmartFireControl_snapshot_f<N>.json`，无游戏状态副作用）
  - **注意**：切勿使用裸 `F10`（会触发 Win32 `WM_SYSKEYDOWN` 菜单挂起，导致游戏画面冻结直至鼠标点击）。
