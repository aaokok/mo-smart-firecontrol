# 09. Step 5 局部战术微操（V3）预研设计文档

> **文档状态**：预研与架构打地基阶段（尚未合入代码）。
> **适用范围**：心灵终结 3.3.6（`YR 1.001 + Ares 3.0`，无 Phobos 引擎），兼容单机 Track 1 与联机 Route B3 同步架构，并复用独立离线仿真器 `sfc_sim.exe`。
> **前置基线**：`v0.5.1`（Step 1~4C + Route B3 第一轮加固 + 武器路由与 LOS 预算加固；参见 [07-solver-v2-implementation-and-milestones.md](07-solver-v2-implementation-and-milestones.md) 与 [08-active-review-backlog.md](08-active-review-backlog.md)）。

---

## 一、定位、设计哲学与架构铁律

Step 1~4（V1/V2）之所以在 300+ 单位高压团战下仍保持 `104~151 μs` 稳态耗时与零抢手感，根本原因在于**只写炮塔目标（`TarCom`），绝不干预移动路径（`NavCom` / 寻路）**。

**Step 5（局部战术微操 V3）**将首次引入主动位移指令。为避免引入“A* 寻路掉帧、阵型崩溃、与玩家抢走位、MO 特殊单位自残”四大风险，V3 明确不追求全自动 AI，而是定位为**“短缰绳局部战术反射神经（Local Tactical Reflexes）”**，必须遵守 5 条硬性铁律：

1. **短缰绳微位移（Short-Leash Micro）**：单次自动位移仅限以当前格为中心的 **1~4 格局部邻域**，并记录交战锚点（Anchor，最大偏离 ≤ 5 格），严禁跨图寻路或一路退回老家。
2. **双轨玩家意图隔离（Move 优先于 Micro）**：在 [fire_control_state.h](../src/control/fire_control_state.h) 中将**位移让权（`ManualMoveUntilFrame`）**与**火力让权（`ManualAttackUntilFrame`）**解耦。玩家点地板 `Move` 仍允许 V2 静默换靶，但**在冷却窗内严格禁止 V3 自动位移**；`AttackMove`、`Stop`、`Deploy`、`Enter`、`PlanningPath` 均压制 V3。
3. **零新增 Hook、零堆分配、零 RNG 污染**：完全复用现有 9 个零碰撞 Hook（[probe_hooks.cpp](../src/hooks/probe_hooks.cpp)），不新增 Syringe Hook、不硬编码 `Ares.dll` RVA、战斗帧零 `malloc/new`、严禁调用任何触碰 `ScenarioClass::Random` 的引擎函数。
4. **独立子开关 + 默认保守（Opt-In）**：慢弹规避（5A）、残血后撤（5B）、装填风筝（5C）各自独立开关，持久化至 `SmartFireControl.ini`（[config.h](../src/bridge/config.h)），受 `F8` 总模式（`Off / SelectedOnly / AllUnits`）统一门控；联机开局默认全关。
5. **影子模式先行（Shadow Mode First）**：在放开真实位移发令前，先落地纯只读评估与遥测统计（不发移动令），通过 `F9` 快照、日志与离线仿真验证误触发率、选格合法性与微秒耗时后再灰度放行。

---

## 二、前置地基依赖（与现有 Backlog 的衔接）

在启动 V3 编码前，必须先闭环 [08-active-review-backlog.md](08-active-review-backlog.md) 中的两项高优先级联机地基：

| 前置项 | 来源 | 对 Step 5 的决定性作用 |
| :--- | :---: | :--- |
| **`H-1` 同步人工指令代次** | `08` §二.1 | 在 `Hook E` 同步侧维护每单位的人工指令代次。若缺失此机制，联机 `MaxAhead`（21~42 帧）飞行期间发出的旧自动位移包会直接顶掉玩家新点出的走位，手感灾难级退化。 |
| **`H-3` 分离在途追踪表** | `08` §二.1 | 现有在途表 F2/F3 共槽覆写；引入移动包（预留 `0xF5`）前必须按包类别分离在途追踪，避免切靶、停火与微操位移互相覆盖或误核销。 |
| **人类走位意图记录** | `probe_hooks.cpp` `Hook C1` | `Hook C1 (0x006FFBE0)` 已截获 `Mission::Move` / `Mission::AttackMove`，当前仅放行换靶而未记录移动冷却；需新增 `FireControlState::RecordHumanMove(uid, frame, mpDelay)` 写入 `ManualMoveUntilFrame`。 |

---

## 三、引擎底层核验结论（`ra2-decomp` & `YRpp`）

以下结论已对照本地 `references/ra2-decomp` 与 `third_party/YRpp` 初步核实（实施前需对标 `BulletClass::AI` 做最终反汇编复核）：

### 3.1 只读地形与辐射检测（100% 纯净，可安全用于 `Hook A`）
- **`CellClass::Is_Clear_To_Move`**（`references/ra2-decomp/src/cell.cpp:2716-2776`，`YRpp/CellClass.h:381`）：
  - 函数签名为 `const`，内部仅执行 `SPEED_WINGED` 短路、`Map.Get_Cell_Zone` 连通区校验、高差与桥梁高度校验（`Height` / `IsUnderBridge`）、占格位掩码（`OccupationFlags` / `AltOccupationFlags`，支持 `ignoreInfantry` / `ignoreVehicles`）、可碾压围墙与 `Ground[land].Cost[loco]` 查表。
  - **结论**：**100% 纯只读、零 RNG、零状态副作用**，单次调用为纯位运算与查表（~25–50 ns），可在局部 8~12 格采样中直接调用。
- **`CellClass::RadLevel`**（`YRpp/CellClass.h:246, 444`）：
  - 直接读取 `double RadLevel` 字段（零函数调用开销），用于避开核爆/辐射工兵/废墟留下的高辐射格。
- **`FootClass::IsLandZoneClear`**（`YRpp/FootClass.h:77`）与空中占格：
  - MO 3.3.6 含 **52 种 `Jumpjet` 单位**；引擎不允许两台 Jumpjet 停在同一格（下一帧会被 locomotor 强制踢开），采样空中落点时必须检测目标格周边是否存在其他己方空中单位。

### 3.2 移动发令副作用核验（`FootClass::Assign_Destination`）
已核验 `references/ra2-decomp/src/foot.cpp:2012-2064`：
- **内置护栏**：`Assign_Destination(target)` 在 `IsAttackedByLocomotor`（正被磁电拉扯）、`InOpenToppedTransport`（在敞篷车内）、`BunkerLinkedItem != nullptr`（在坦克碉堡内）时直接返回。
- **高危隐性副作用（关键发现）**：
  ```cpp
  if (LocomotorTarget != NULL && target != NULL) {
      ReleaseLocomotor(true); // 正在使用磁电/牵引武器的单位一旦被下达移动令，会立刻摔落敌方目标！
  }
  ```
  因此所有处于 `LocomotorTarget != nullptr` 状态的己方单位**必须被 V3 硬门禁跳过**。
- **与 `TarCom` / `Mission` 的交互**：
  - `Assign_Destination(pCell)` 本身不清空 `TarCom` 和 `MegaMission`，会调用 `Locomotion->Move_To(...)` 并重置 `PathDelay = 0`。
  - 但若单位当前处于 `Mission::Attack`，引擎 `FootClass::Approach_Target`（`foot.cpp:867-937`）在目标超出射程时会主动覆写 `NavCom` 追敌；若切换为 `Mission::Move`，非 `OpportunityFire` 单位在移动期间不开火，而 **`OpportunityFire=yes` 单位只要保留 `TarCom` 即可边移动边持续开火**。
  - **待立项阶段补验项**：需核验 `FootClass::Mission_Move` 与 `UnitClass::Mission_Move` 在 `Assign_Destination(pCell)` + `QueueMission(Mission::Move)` 下是否保留 `TarCom`、`MegaDestination`（`AttackMove` 终极终点），以及单机/联机如何优雅实现“微操短步结束后若原在 `AttackMove` 或原地警戒，能无缝恢复接敌”。

### 3.3 在飞弹丸落点与剩余飞行时间（待立项复核）
- `BulletClass`（`YRpp/BulletClass.h`）直接暴露 `Location`、`TargetCoords`、`Velocity`（`Vector3D<double>`）、`Speed`、`Target`、`Health`、`WH` 及 `Type->Arcing / Inaccurate / ROT / Vertical / Dropping`。
- 关键区分：
  - **定点/抛物线慢弹**（`Arcing=yes` 或 `Inaccurate=yes` 或 `ROT == 0`）：`TargetCoords` 落点在发射后即已锁定，剩余飞行帧数可由水平距离 / 水平速度（`hypot(dx, dy) / max(hypot(vx, vy), 1.0)`）或竖直抛物线求根（基于 `Velocity.Z` 与 `RulesClass::Instance->Gravity`）在纯数学内 O(1) 算出，**零引擎调用**。
  - **制导追踪弹**（`Type->ROT > 0 && !Inaccurate && Target != nullptr`）：无法靠单步躲开单体直击，但若 `WH->CellSpread >= 0.8`，被锁单位周边友军可散开避溅射。

---

## 四、MO 3.3.6 特殊单位与机制全量适配矩阵

基于对本机 [rulesmo.ini.orig](file:///d:/心灵终结/_MO_Mod_Backup/rulesmo.ini.orig) 的全量静态扫描（`InfantryTypes + VehicleTypes + AircraftTypes`），MO 3.3.6 在位移层面存在大量极易踩坑的特种单位，必须在 `UnitProfile` 静态画像与动态门禁中显式覆盖：

### 4.1 绝对禁止自动位移（Hard Opt-Out，5A/5B/5C 全部跳过）

| 类别 | MO 3.3.6 实测数量与典型单位 | 跳过判定条件（纯静态/实时字段） | 不跳过的后果 |
| :--- | :--- | :--- | :--- |
| **开火自定身** | `[ROADR]`（走鹃，开火挂 180f `SpeedMultiplier=0`） | `profile.IsSelfRootOnFire`（5C 永久跳过）+ 实时 `pFoot->SpeedMultiplier <= 0.05`（全模块跳过） | 反复下令导致无效寻路或误判卡路 |
| **时空传送（Teleport）** | **9 种**：`CLEG`, `SIEG`, `CMIN`, `UMIN`, `QUICK`, `CMON`, `UMON` 等 | `pType->Teleporter` 或 `Locomotor == CLSID::Teleport` | **致命陷阱**：短距微调瞬移会触发 `ChronoDelay` 长期定身冻结，直接变成活靶子 |
| **持续时空抹除中** | `CHRTNK`, `CHRTNK2`, `CLEG`, `SIREN` | `pTechno->TemporalImUsing && pTechno->TemporalImUsing->Target != nullptr` | 一移动即中断抹除进度，前功尽弃 |
| **地下掘地（Tunnel）** | **4 种**：`DRIL`, `SCAV`, `WORMQ`, `SMIN` | `Locomotor == CLSID::Tunnel`（尤其地下潜行中） | 地表通行性检测失效，易引发错误出地挨打 |
| **部署架设 / 变身类** | `DeployToFire=yes` **6 种**（`SWPR`, `ORCIN`, `MSA`, `BOID`, `GRUMBLE`, `MSAW`）；`DeploysInto` **18 种**（MCV/展开车）；`IsSimpleDeployer` **30 种**（`CHRTNK`, `BURA`, `DEVO`, `SHADOW`, `SIREN` 等） | `pType->DeployToFire`、`pType->DeploysInto != nullptr`、或当前 `CurrentMission == Mission::Unload / Deploy` / 已部署不可移动形态 | 强行拉动会导致反复收起/展开，彻底丧失火力或被秒 |
| **磁电 / 牵引工作中** | 磁电类（`MAGN` 等带 Locomotor 武器单位） | `pFoot->LocomotorTarget != nullptr` 或 `pFoot->IsAttackedByLocomotor` | `Assign_Destination` 会调 `ReleaseLocomotor(true)` 摔落目标 |
| **受控 / 无法移动态** | 全部单位 | `EMPLockRemaining > 0`、`Deactivated`、`ext.DriverKilled`、`InOpenToppedTransport`、`BunkerLinkedItem != nullptr`、`BeingWarpedOut` | 单位无法执行移动或会污染载具/掩体状态 |
| **高 `RateDown` 蓄力中** | `CRYO`, `PROME`, `TARCHIA`, `MTNK` | `profile.IsChargeGattling && pTechno->GattlingValue > 0`（5C 绝对跳过；5A/5B 仅在必死级大招下可选例外） | 移动打断持续射击，高 `RateDown` 瞬间清空蓄力 |
| **非战斗 / 特殊职责** | 51 种机场 `AircraftClass`、子机（`SpawnOwner != nullptr`）、`Suicide=yes`（`DTRUCK`, `DRON`, 自爆蜘蛛）、`Harvester`、`Engineer`、间谍/劫持者、`PlanningPathIdx != -1` | 复用 `profile.OptOutAuto` + `IsSuicideUnit` + `Harvester` + `Engineer` + `PlanningPathIdx != -1` | 机场战机维持原版；自爆/工程师冲锋不可拉退；矿车与规划路径不可打断 |

### 4.2 分级限制与精细适配单位（Restricted / Specialized）

| 类别 | MO 3.3.6 实测数量与典型单位 | 适配规则 |
| :--- | :--- | :--- |
| **无炮塔慢转体载具** | **36 种**（`!Turret && ROT <= 4`：`EMPR`, `MIND`, `DRED`, `AKULA`, `BSUB`, `SALA`, `BASIL`, `ARMA`, `WOLF`, `VCARR` 等） | **禁用 5C 风筝**（车体调头 180° 再转回的耗时往往超过装填周期，净亏 DPS）；仅开放 5A 极端慢弹侧闪与 5B 濒死后撤。 |
| **`Jumpjet` 空中悬浮单位** | **52 种**（`COMA`, `THOR`, `CRYO`, `WASP`, `URAGAN`, `SALA`, `ZEP`, `GOTTER`, `JUMPJET` 等） | 不受地面障碍与悬崖限制（`SPEED_WINGED`），但候选落点**必须排斥其他空中友军占格**（防引擎强制互踢抖动），且不查地面 `RadLevel`。 |
| **气垫与海军单位** | `Hover` **14 种** / `SpeedType=Hover` **91 种**；`Ship` **29 种** / `Float` **30 种**；`Amphibious` **13 种** | 严格传入单位真实 `SpeedType`、`MovementZone` 与 `Zone` 调用 `CellClass::IsClearToMove`，避免船只选到陆地格、陆军选到水格或跨悬崖不可达格。 |
| **`OpportunityFire=yes` 主力** | **113 种**（`ABRM`, `PANTHER`, `BLZZ`, `MAMM`, `COYO`, `COON`, `THOR`, `COMA`, `MTNK`, `FV`, `AMC` 等） | **5B/5C 模范单位**：微操移动期间保留 `TarCom`，由 V2 求解器同步维持静默换靶，实现“边后拉/边闪避、零 DPS 损失持续输出”。 |
| **高价值心控/控制核心** | `MIND`（Cost 1800）、`YURIPR`（1200）、`LIBRA`（1500）、`COYO`（1000）、`COON`（900） | 5B 残血保命权重提升；其中 `LIBRA`（`Spd=10, Rng=10, ROF=90`）、`VOLKOV`（`Spd=6, Rng=8`）等长手高机动力英雄/特种单位适合纳入 5C 白名单。 |
| **廉价炮灰单位** | `Cost < kRetreatMinUnitCost`（默认 `700`）且无星级（`Veterancy < Veteran`）的常规步兵/轻甲 | **禁用 5B 残血后撤**（炮灰就应顶在前排吸收伤害，严禁大批量低价步兵往回跑把后排重炮/英雄彻底堵死）；仅在 5A 超大范围灭团慢弹（如 `CellSpread >= 2.0`）时按预算有限散开。 |

### 4.3 5A 高危危险源特征（MO 3.3.6 实测）

`rulesmo.ini.orig` 中已统计到大量适合 5A 规避的高价值慢速/大溅射威胁源：
- **慢速高伤抛物线武器（92 种）**：如百夫长 `CNTR`（`BSpd=1, Dmg=135, CellSpread=2, Rng=18`）、西格弗里德 `SIEG`（`BSpd=10, Dmg=100, CellSpread=2, Rng=12`）、布拉提诺 `BURA`（`Arc+Inacc, CellSpread=1, Rng=15`）、女皇 `EMPR`（`BSpd=40, Dmg=130, CellSpread=2, RadLevel=100`）、塔奇亚 `TARCHIA`（3 阶段重炮 `110×3, Rng=18`）、`CruiserCannonA/B`（`BSpd=30, Dmg=135, CellSpread=1.3`）、`StalkerGrenade`（`BSpd=15, Dmg=110, CellSpread=1.2`）。
- **高伤不精确/投弹与 `MissileSpawn` 火箭**：如 `ZEP` `BlimpBomb`（`Dmg=375, BSpd=30, CellSpread=2`）、`UraganFragment`（`BSpd=20, CellSpread=2`）、`ZorbAttack`（`CellSpread=1.8`）、以及 6 种 `MissileSpawn` 火箭（`V3`, `DRED`, `CMISL` 等）。
- **逼近中的自爆移动源**：`DTRUCK`（`CellSpread=8`）、`MADMAN`、自爆蜘蛛、`NATEK`（`CellSpread=6`），作为移动危险圆写入 `HazardZone` 触发高价值友军横向散开。
- **持续辐射地形（26 种产辐射武器）**：通过候选格 `CellClass::RadLevel` 惩罚项自动规避，防止躲炮弹钻进辐射坑。

---

## 五、核心算法架构：两级混合场 + 三大子模块

### 5.1 两级混合场（复用 `64×64` 空间网格，避免全图重型热力图）

直接建 `512×512` 全图浮点热力图会占用 `1 MB+` 内存且每周期刷新成本过高；而单纯用现有 `SpatialGrid`（`8×8` Cells/桶）又因桶粒度太粗，无法分辨“向侧后方微移 1.5 格”的局部梯度。因此采用**两级混合场**：

1. **Level 1：粗粒度桶级威胁图（`CoarseThreatMap`，仅 `16 KB`）**
   - 直接复用 [spatial_grid.h](../src/solver/spatial_grid.h) 的 `64×64` 坐标映射（`coord >> 11`，零除法）：
     - `float GroundThreat[4096]`（16 KB，可选加 16 KB `AirThreat[4096]` 供 `Jumpjet` 专用，或按位合并）。
   - 在 Step 1 遍历 `EnemySnap[0..EnemyCount)` 时顺手把每个有武装、未瘫痪敌军的 `LiveThreat` 写入其覆盖射程的 `1×1` ~ `3×3` 个粗桶（$O(M)$，耗时 **`< 6 μs`**）。
   - 用途：快速筛选“当前身处交火高危区的己方单位”，并提供宏观安全撤退象限。

2. **Level 2：动态危险源表（`HazardZone[32]`，仅 `~1.5 KB`）**
   - 在 Step 0 顺手遍历 `BulletClass::Array` 构建在飞账本时，**零额外遍历**筛选出高危慢速弹丸写入 `HazardZone[kMaxHazards]`（上限 `32`）：
     - 入选门槛：`IsEnemyBullet && (EffectiveDmg >= 80 || CellSpread >= 1.0)`；
     - 时间窗过滤：单机 `12 <= RemainingFrames <= 120`；联机 `RemainingFrames > MaxAhead + 18`（避免来不及躲反而走进落点）；
     - 同时把距离我方高价值单位 `< 4.5` 格的敌方 `IsSuicide` 单位写入移动型 `HazardZone`。

3. **Level 3：按需局部环状精确采样（On-Demand Local Ring Sampler）**
   - **仅对本周期触发微操条件的少数单位**（每周期硬上限 `kMaxMicroEvaluationsPerCycle = 12`，实际发令上限 `kMaxMicroMovesPerCycle = 4~6`）执行精确选格：
   - 以单位当前 `CellStruct` 为圆心，按宏观安全方向优先采样 **8 方向 × 2 半径（1.5 格 & 3.0 格）= 最多 12~16 个候选格**，对每个候选格打分：
     $$\text{CellScore}(c) = -\infty \quad (\text{若 } \neg\text{IsClearToMove}(c) \text{ 或超锚点半径或空中重格})$$
     $$\text{CellScore}(c) = -w_{\text{haz}} \cdot \text{HazardPenalty}(c) - w_{\text{thr}} \cdot \text{LocalEnemyThreat}(c) - w_{\text{rad}} \cdot \text{RadPenalty}(c) - w_{\text{crowd}} \cdot \text{AllyCrowdPenalty}(c) - w_{\text{dist}} \cdot \text{StepCost}(c)$$
   - 其中 `LocalEnemyThreat(c)` 通过查邻近 `SpatialGrid` 桶内的少量敌军精确距离计算（是否退出其 `MaxRange`），`AllyCrowdPenalty(c)` 统计 `c` 及其 1 格内友军密度防止倒车堵死后排。

### 5.2 三大子模块决策逻辑（按优先级独立开关）

#### 5A：高危慢弹与自爆规避（`MicroDodge`，优先级最高）
- **触发条件**：己方合规移动单位落入任意 `HazardZone[h]` 的有效半径（`RadiusLeptons + 192`）内。
- **分类响应**：
  - **定点/抛物线慢弹**：沿远离落点中心（并偏向低威胁方向）的最短路径选 1~3 格脱圈落点；若单位当前在 `OpportunityFire=yes` 态则保留 `TarCom`。
  - **追踪锁死 AOE 弹（`ROT > 0 && Spread >= 1.0`）**：对被锁单位本身若周围友军密集则外移 1~2 格（防把 AOE 带入人群）；对周边友军触发径向避让。
- **冷却**：单单位 `kMicroDodgeCooldownFrames = 14`（~0.47 秒），紧急优先级可豁免 5B/5C 冷却。

#### 5B：高价值残血后撤（`MicroRetreat`，第二优先）
- **触发条件**（须全部满足）：
  - 价值门槛：`Cost >= 700` 或 `Veterancy >= Veteran` 或英雄/特种辅助单位；
  - 血量迟滞：进入后撤态 `HealthRatio < 0.35f`（且所处格存在敌方有效威胁）；退出后撤态 `HealthRatio > 0.55f` 或已脱离全部敌方射程 `> 1.5` 格；
  - 非绝境守卫：若 12 个局部候选格均无明显威胁下降（被包围或身后绝壁），放弃后撤、原地拼命换血。
- **锚点保护**：记录首次触发后撤时的交战坐标 `AnchorCoord`，限制累计后撤距离 `<= 5` 格，避免一路退散阵型；后撤后如仍具备射程则由 V2 继续输出。
- **冷却**：`kMicroRetreatCooldownFrames = 24`（~0.8 秒）。

#### 5C：装填期长手风筝（`MicroKite`，最后落地）
- **触发条件**（最严格准入）：
  - 静态画像：`!IsSelfRootOnFire && !IsTurretlessSlowTurn && !DeployToFire && !IsChronoTeleport && Speed >= 5`；
  - 射程优势：威胁范围内最近的敌方活跃威胁满足 `MyEffMaxRange > EnemyApproxRange + 384`（至少长 1.5 格），绝不对射程更长的敌方炮兵倒退（越退越白挨打）；
  - 时机窗口：
    - **移动开火单位（`OpportunityFire=yes`）**：当短手敌人逼近至 `< 0.75 * MyEffMaxRange` 时，沿 `[0.82, 0.94] * MyEffMaxRange` 环带滑步；
    - **非移动开火长手单位**：仅在 `RearmTimer >= 25` 时向后滑步 1~2 格，并在 `RearmTimer <= 9` 前自动停稳准备下一轮开火，确保 **0 DPS 损失**。
- **冷却**：`kMicroKiteCooldownFrames = 22`（~0.73 秒）。

---

## 六、原代码风格对齐与模块化接口规划

严格对齐现有工程规范：C++20 x86（`/utf-8 /MT /Zp8 /EHs-c- /GR-`）、`namespace sfc`、所有运行期方法标记 `noexcept`、零堆分配静态 POD、常量 `kCamelCase`、方法/结构 `PascalCase`、私有成员 `m_camelCase`、通过 `#ifndef SFC_OFFLINE_SIM` 保证与 `sim/` 共享同一份纯数据逻辑。

### 6.1 建议新增/扩展文件布局

```text
src/
├── bridge/
│   ├── config.h / config.cpp           # 扩展 UserConfig：MicroShadowOnly / MicroDodge / MicroRetreat / MicroKite 等 INI 开关
│   └── mp_b3_transport.h / .cpp        # 预留 kTagSilentMicroMove = 0xF5u（10 字节 Archive 哨兵包，需在 H-1/H-3 后启用）
├── control/
│   ├── fire_control_state.h / .cpp     # 扩展 UnitControlEntry：ManualMoveUntilFrame、AutoMicroUntilFrame、AnchorCell
│   └── order_dispatcher.h / .cpp       # 新增 AssignMicroMoveSilent() / ExecuteMicroMoveDirect() 双轨发令入口
└── solver/
    ├── unit_profile_cache.h / .cpp     # 扩展 UnitProfile：MicroFlags 位掩码（Chrono/Tunnel/Jumpjet/DeployToFire/OpportunityFire 等）
    ├── micro_context.h                 # POD 结构：HazardZone、CoarseThreatMap、MicroCandidate、MicroDecision、超参数
    ├── micro_field.h / .cpp            # 粗粒度威胁图填充、HazardZone 采集与局部 8/12 方向只读选格器
    └── tactical_micro.h / .cpp         # 5A/5B/5C 调度管线（支持 Shadow Mode 只读遥测与真实派发切换）
```

### 6.2 关键数据结构草案（对齐现有 POD 风格）

#### 1) `UnitProfile` 静态扩展位（[unit_profile_cache.h](../src/solver/unit_profile_cache.h)）
```cpp
namespace MicroCapBits {
constexpr uint16_t None            = 0u;
constexpr uint16_t OpportunityFire = 1u << 0; // OpportunityFire=yes && !DeployToFire
constexpr uint16_t DeployToFire    = 1u << 1; // SWPR/ORCIN/MSA/BOID/GRUMBLE/MSAW
constexpr uint16_t SimpleDeployer  = 1u << 2; // IsSimpleDeployer / DeploysInto
constexpr uint16_t ChronoTeleport  = 1u << 3; // Teleporter / Teleport locomotor (FORBID auto-move)
constexpr uint16_t TunnelLoco      = 1u << 4; // Subterranean Tunnel locomotor (FORBID auto-move)
constexpr uint16_t JumpjetLoco     = 1u << 5; // Airborne Jumpjet (check air-cell overlap, skip ground rad)
constexpr uint16_t NavalOrHover    = 1u << 6; // Float / Hover / Amphibious
constexpr uint16_t NonCombatRole   = 1u << 7; // Harvester / Engineer / Spy / MCV
constexpr uint16_t KiteEligible    = 1u << 8; // Pre-computed static 5C eligibility
} // namespace MicroCapBits
```
仅在 `UnitProfile` 末尾增加 `uint16_t MicroCaps` 与 `uint8_t BaseSpeed`，缓存条目体积几乎零增长。

#### 2) `FireControlState` 移动让权扩展（[fire_control_state.h](../src/control/fire_control_state.h)）
```cpp
struct UnitControlEntry {
    uint32_t UniqueId = 0;
    uint32_t ManualTargetUniqueId = 0;
    int32_t  ManualAttackUntilFrame = -1;
    int32_t  ManualHoldUntilFrame = -1;
    int32_t  ManualMoveUntilFrame = -1;   // NEW: Hook C1 Move/AttackMove 压制 V3 位移，不压制 V2 换靶
    int32_t  AutoRetargetUntilFrame = -1;
    int32_t  AutoMicroUntilFrame = -1;    // NEW: V3 位移防抖冷却
    int16_t  AnchorCellX = -1;            // NEW: 交战短缰绳锚点 X（-1 表示未建锚）
    int16_t  AnchorCellY = -1;            // NEW: 交战短缰绳锚点 Y
    int32_t  LastTouchedFrame = -999;
};
```
对应冷却建议常量：`kManualMoveCooldownFrames = 75`（~2.5 秒，联机叠加 `MaxAhead`）。

#### 3) 联机 Route B3 线协议预留（`0xF5 SilentMicroMove`）
复用现有 10 字节 `EventType::Archive (0x1E)`，无需更改引擎网络包长表，零额外 Hook：

| 字段 | 字节数 | 编码内容 | 说明 |
| :--- | :---: | :--- | :--- |
| `Whom1.m_RTTI` | 1B | `0xF5` | 哨兵标记（`kTagSilentMicroMove`），原版安全空转 |
| `Whom1.m_ID` | 4B | `unitUid` | 目标我方单位 `UniqueID` |
| `Whom2.m_ID` | 4B | `(cellX << 16) \| cellY` | 精确编码任意 512×512 地图格坐标（每维 16 bit） |
| `Whom2.m_RTTI` | 1B | `0xA0 \| (keepTar << 3) \| (reason2 << 1) \| genBit` | `reason2`：`0=Dodge, 1=Retreat, 2=Kite`；`keepTar`：是否保留 `TarCom`；校验位/代次配合 `H-1`（若需多 bit 代次可将 `cellX/cellY` 压缩至 `10b+10b=20b`，腾出 12 bit 存放人工代次 `humanGen12`！） |

> **关键设计亮眼点**：YR 地图最大仅 `512×512`（每维只需 `10 bit`，共 `20 bit`）。因此 `Whom2.m_ID`（32 bit）可采用 **`(humanGen12 << 20) | (cellX10 << 10) | cellY10`** 紧凑位打包——天然携带完整的 12-bit 同步人工指令代次（`H-1`），彻底杜绝在途移动包覆盖玩家新走位，同时严格保持在原生 10 字节 `Archive` 负载内！

#### 4) `SmartFireControl.ini` 新增独立开关（[config.h](../src/bridge/config.h)）
```ini
[Micro]
; 0=关闭, 1=开启（需总模式非 Off 才生效）
ShadowOnly=1        ; 1=影子模式（仅只读评估与遥测，不发位移指令）
EnableDodge=0       ; 5A 高危慢弹与自爆规避
EnableRetreat=0     ; 5B 高价值残血后撤
EnableKite=0        ; 5C 装填期长手风筝
RetreatMinCost=700  ; 残血后撤单位造价门槛
RetreatHpRatio=35   ; 触发后撤血量百分比
MaxMovesPerCycle=4  ; 单求解周期最大位移发令数（寻路护栏）
```

---

## 七、预计额外内存、性能与网络开销评估

以当前实测基线（[07-solver-v2-implementation-and-milestones.md](07-solver-v2-implementation-and-milestones.md)：95v95 稳态 `20~92 μs`，300~319 单位全通道混战稳态 `104~151 μs`，静态常驻 `~256 KB`）为对照，量化预估 Step 5 增量开销如下：

### 7.1 静态内存增量（零堆分配）

| 新增静态结构 | 大小 | 缓存层级与说明 |
| :--- | :---: | :--- |
| `CoarseThreatMap`（`float[4096]` 地面 + 可选空中） | `16 ~ 32 KB` | 常驻 CPU L2 Cache |
| `HazardZone[32]` + 候选缓冲 `MicroCandidate[64]` | `~4 KB` | 常驻 CPU L1 Cache |
| `UnitControlEntry` 新增字段（1024 槽 × +12 B） | `+12 KB` | 并入现有 `FireControlState` 静态表 |
| **合计额外静态内存** | **`~32 ~ 48 KB`** | 总常驻内存约 `~290–305 KB`（零 `malloc/new`） |

### 7.2 CPU 单周期耗时增量（按每 `4` 帧 = `7.5 Hz` 调度）

| 子阶段 | 复杂度 | `60v60` 常规 | `100v100` 高压 | `300+` 极限团战 |
| :--- | :---: | :---: | :---: | :---: |
| 1. `CoarseThreatMap` 清零 + $O(M)$ 威胁写入 | $O(4096 + M)$ | `2 ~ 4 μs` | `3 ~ 6 μs` | `6 ~ 10 μs` |
| 2. `HazardZone` 采集（并入 Step 0 弹丸扫描） | $O(B)$ 顺带判断 | `1 ~ 2 μs` | `2 ~ 4 μs` | `4 ~ 8 μs` |
| 3. 候选筛选 + 局部 12 格采样（预算 `<= 12` 单位/周期，含 `IsClearToMove` 与 `RadLevel`） | $O(C_{\text{cap}} \cdot 12)$ | `8 ~ 18 μs` | `15 ~ 30 μs` | `20 ~ 38 μs` |
| 4. 差分发令（预算 `<= 4~6` 条/周期） | $O(\Delta_{\text{micro}})$ | `2 ~ 6 μs` | `4 ~ 10 μs` | `6 ~ 12 μs` |
| **插件侧总计增量（本帧 Hook A）** | — | **`+13 ~ +30 μs`** | **`+24 ~ +50 μs`** | **`+36 ~ +68 μs`** |
| **叠加 V2 后单周期插件总耗时** | — | **`0.08 ~ 0.14 ms`** | **`0.13 ~ 0.24 ms`** | **`0.15 ~ 0.22 ms`** |

> **关键隐性成本预警：引擎侧次帧寻路放大效应**
> 上表仅衡量插件自身的 C++ 计算耗时（`< 0.07 ms`，完全在红线内）。真正可能拖慢帧率的隐患是**引擎在下一帧对新 `Destination` 执行 A\* 寻路**！
> - **控费手段**：
>   1. 严格限制 `MaxMovesPerCycle <= 4`（单机上限 6，联机上限 4），错峰分摊寻路尖峰；
>   2. 局部采样只选 `1~3` 格内已通过 `IsClearToMove` 的同 `Zone` 邻格，使 YR 引擎高概率走轻量直连路径而非长距离回溯 A\*；
>   3. 实测验收时必须以 **全帧时间（`FrameTime` p99 / max）** 与 **5 ms 尖峰计数** 为准，而非只看插件自身 QPC 微秒数。

### 7.3 联机 `OutList` 带宽与同步预算影响
- 现有联机单发送帧上限为 `16` 个切靶包 + `4` 个紧急停火预留（`OutList` 软上限 `96 / 104`，保留 ≥ 24~32 槽给人类操作）。
- 建议为 V3 `0xF5` 设立**独立小配额**：每发送帧最多 `4` 个微操包，且仅当 `EventClass::OutList.Count < 88` 时允许发送（优先级低于紧急停火与人类操作），确保大团战拉扯绝不吃人类操作。

---

## 八、分阶段落地与验收路线

为保持主线 `main` 始终可发布、零退化，建议按以下 5 个可独立验收的小阶段推进：

1. **Phase 5.0 — 地基收口与源码补验**
   - 先闭环 [08-active-review-backlog.md](08-active-review-backlog.md) 的 `H-1`（同步人工代次）与 `H-3`（分离在途表）。
   - 核验 `references/ra2-decomp` 中的 `BulletClass::AI`（抛物线落地帧公式）与 `UnitClass/FootClass::Mission_Move`（保留 `TarCom` / `AttackMove` 行为），补录至 [06-source-verification-notes.md](06-source-verification-notes.md)。
2. **Phase 5.1 — 基础设施 + Shadow Mode（零侵入灰度）**
   - 落地 `MicroCapBits` 画像扩展、`ManualMoveUntilFrame`、`CoarseThreatMap`、`HazardZone`、局部采样器与 `ShadowOnly=1` 只读模式。
   - 在 `sim/`（`sfc_sim.exe`）扩展基础位移与慢弹单元测试；在真实 MO 3.3.6 `test.map` 压测 300 单位团战，验证 Shadow Mode 增量耗时 `< 50 μs`、误触发率为 0、所有特殊单位豁免生效。
3. **Phase 5.2 — 上线 5A（高危慢弹 & 自爆规避）**
   - 仅放开 `EnableDodge`，实机专项验收：`CNTR` / `SIEG` / `BURA` / `TARCHIA` / `V3` / `DTRUCK` 对照测试，确认无躲进辐射坑、无卡死悬崖、无破坏玩家手动走位。
4. **Phase 5.3 — 上线 5B（高价值残血后撤）**
   - 放开 `EnableRetreat`，实机验收：`ABRM` / `PROME` / `LIBRA` / `MIND` 等高价值混编团战战损比、锚点收敛性、炮灰不堵路与 `OpportunityFire` 边退边打表现。
5. **Phase 5.4 — 评估并灰度上线 5C（装填期长手风筝）**
   - 放开 `EnableKite`，专项验收：`ROADR` 自定身零误触、`CLEG`/`SIEG` 零误瞬移、`EMPR`/`MIND` 无炮塔零掉 DPS、长手单位装填期后拉 `0` 射速损失；最后视实测收益决定是否接入联机 `0xF5` 同步通道。
