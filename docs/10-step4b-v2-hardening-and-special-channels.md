# 10. Step 4B：V2 底座性能加固与特种三通道（C / M / T）落地记录

本文档记录在 [09-v2-audit-review-and-solver-refactor.md](09-v2-audit-review-and-solver-refactor.md) 模块化基线之上，结合高地测试图实测暴露的 `MIND` / `AERO2` 问题与计算性能预算，分两批次落地的 **V2 底座加固（Batch 1）** 与 **Step 4B 特种三通道（Batch 2）**。

> **架构减负结论（`AircraftClass`）**：经全量核对 `rulesmo.ini.orig` 中 51 种 `AircraftTypes`，`SCHP`（秃鹰）、`ZEP`、`SENT`、`CRYO` 均属 `VehicleTypes`（已由主循环接管），剩余武装 `AircraftClass` 全部为 `AirportBound=yes` 机场限弹战机（含 `SEIZER`）。按既定产品策略机场战机维持原版行为，**无需新增 `AircraftClass` 专用分支与 `EventClass::OutList` 维护负担**。

---

## 一、Batch 1：V2 底座性能加固

| 主题 | 涉及文件 | 落地改动与性能保障 |
| :--- | :--- | :--- |
| **预算制地形 LOS + 3D/高地射程** | `solver_context.h`、`battlefield_snapshot.cpp`、`shooter_builder.cpp`、`target_scoring.{h,cpp}`、`fire_control_solver.cpp` | Step 3 利用快照内已有 `Coord.Z` 与每周期缓存的 `RulesRangeParams`（`ElevationIncrement/Bonus/Cap`、`AirRangeBonus`、`Bunker/OpenTopped`、`BuildingRangeBonus`）**零引擎调用精确复现 `In_Weapon_Range`**；非 AOE 且不受障碍物影响的武器保留 **Top-1 极速路径**，仅 `SubjectToCliffs \|\| SubjectToWalls \|\| Arcing` 武器保留 **Top-3 回退槽**；Step 4 启用 `GetFireError(..., true)` 并设每周期重型射线硬预算 `kMaxLosChecksPerCycle = 32`（成败均扣配额，封顶最坏隔崖耗时）；原目标隔崖死锁仅对 `RearmLeft == 0` 静止受阻挡单位按 `UniqueId` 错峰 3 周期（12 帧）懒抽检 |
| **`Land_Not_OK` 纯对空剪枝** | `shooter_builder.cpp` | 修复 `AERO2` 等 `LandTargeting == Land_Not_OK (1)` 单位误对地面打分问题：置 `rw.CanAG = false`，且场上无空中敌军时在 Step 2 直接跳过，零浪费 |
| **`SpatialGrid` `64×64` 升级** | `spatial_grid.{h,cpp}` | 保持 `kCoordShift = 11`（`8×8` 格粒度不降级），将网格扩为 `64×64` 桶（单网格 `8 KB`，双网格 `16 KB` 仍驻留 L1D，`Clear()` ~`0.4 μs`），完整覆盖 `512×512` 大地图 |
| **静态 `UnitProfileCache` 与多态容器** | `unit_profile_cache.{h,cpp}`、`battlefield_snapshot.cpp`、`shooter_builder.cpp`、`cease_fire_guard.cpp`、`order_dispatcher.cpp` | `GetOrBuild(TechnoTypeClass*)` 彻底脱离实例状态；`Gunner`（IFV/AMC/TENGU）静态仅扫槽 `0`（防 `Weapon18` 自爆蜘蛛误伤全图 IFV），Step 2 动态读 `CurrentWeaponNumber`；`OpenTopped` 保留 MO 的 5 个 `InitialPayload` 战车及载兵车，无车体主武器时按乘客自身 `FirepowerMultiplier × OpenToppedDamageMultiplier` 解析（不乘车体火力），1 帧 Guard 以 `Passengers.NumPassengers > 0` 标量短路防乘客负火力并由 `CeaseFireSilent` 同步清乘客目标；敌方驻军建筑按武装计威胁，我方驻军建筑（`Occupants.Count > 0`）短路保留原版 |
| **零调用双武器选枪与手动状态表** | `target_scoring.cpp`、`fire_control_state.{h,cpp}`、`probe_hooks.cpp` | Step 0/2 预取 `IsOnWater`、`IsOrganic`、`IsOverpoweredBuilding`、`NavalTargeting` 供 Step 3 零调用双武器切换；`Hook C1` 识别 `Ctrl+Shift` 攻击移动点敌不锁死手动冷却；`RecordHumanDeploy` 同步清空手动攻击锁；新增高负载（`>= 75%`）定时清理 `MaybePruneStaleEntries`（统一探测步长 `32`，零堆分配）；F9 日志新增 `LOS=checks(Blk=blocked)` 与 `Spec=specialOrders` 观测项 |

---

## 二、Batch 2：Step 4B 特种三通道（`src/solver/special_channels.{h,cpp}`）

严格维持 **Step 3 零引擎/Ares 调用红线**：所有状态前置到 Step 0 `EnemySnap`（`IsMindControllable`、`IsWarpable`、`WarpRemaining`、`ControlStatusMask`、`PendingControlMask`、`HealthRatio`、`BaseCost`），仅在 Step 4 最终派发前单次调用原生 `CaptureManager::CanCapture` / `TemporalClass::CanWarpTarget` 兜底。射手排序置于常规 Direct 之前（`HardLocked > MindControl > Control > Temporal > Direct ReadySoon > Direct Cooling`）。

### 2.1 Channel M（心灵控制通道：`MIND` / `YURI` / `YURIPR` / `YURIX` / `YAPSYT`）
- **根治实测回归**：`UnitProfileCache` 不再将心控武器名义伤害（`Damage=1/3`）划入 Direct 通道，彻底杜绝残血斩杀打分器指挥 `MIND` 去抓残血 `E2` / `SHOCK`。
- **反转血量偏好 + 防撞车**：按 `(BaseCost × 0.015 + LiveThreat × 0.50) × (0.25 + 0.75 × HealthRatio)` 专挑**满血高造价主力**；`AlreadyLethal` 目标重罚 `0.10×`；同帧选中后置位 `PendingControlMask::MindControl` 防多台心控撞车。
- **经用户拍板的两类安全边界**：
  1. **固定槽位心控（`!InfiniteMindControl`，如 `YURI`/`YURIPR`/`YURIX`/`YAPSYT`）**：严格对齐原版 `CannotControlAnyMore()`——仅在有空槽位时自动择优抓捕，**满槽后彻底不自动换抓**，杜绝已拉回基地的被控单位突然反水。
  2. **无限过载心控（`InfiniteMindControl == true`，如 `MIND`，方案 B）**：控 `< 3` 个（`Rules->OverloadCount[0]` 安全线）全力自动抓满血主力；达 `3` 个后仅在自身血量 `> 70%` 且射程内存在 `Cost >= 1500`、血量 `>= 45%` 的非建筑主力时抓第 `4` 个，达 `4` 个停抓；若已过载且血量 `< 50%` 或无合规第 4 目标时，主动静默 `CeaseFireSilent` 防自爆（绝不干扰玩家手动点敌）。

### 2.2 Channel C（专职控制 / 破甲 / 负火力与零火力缴械 / EMP 通道：`CRYO` / `COYO` / `COON` / `RACC` / `SUPR` / `SYNC`）
- **通道边界**：仅纯 0 伤或极低直伤专职控场车（`PeakShotDamage <= 15`）进入 Channel C；高伤附带 EMP 的主力（`TTNK` / `VOLKOV`）继续留在 Direct 通道集火斩杀，仅对未 EMP 的高威胁机械目标给予 `1.15×` 顺手提权。
- **双槽控制武器解析与按槽位 `ControlMask` 分流（Step 4B.1 补强）**：
  - 针对 `[COON]`（气垫浣熊）/ `[RACC]`（浣熊）双槽互补架构（`Primary = RaccoonEMP` 仅对建筑 `Verses=3%` 触发 `EMP.Duration=5`；`Secondary = RaccoonBeam` 仅对载具 `Verses=3%` 触发 `FirepowerMultiplier=0` 缴械），Step 2 同时注册 `0/1` 双槽并剔除 `COYO` `OxidizerFake` 等 `DummyWH` 假主武器，Step 3 零引擎调用复刻 `What_Weapon_Should_I_Use` 的 `Verses` 自动回退（复用缓存查询结果，零重复查表），并按选中槽位的独立 `ControlMask` 置位 `PendingControlMask`。
  - 针对玩家版 `[CRYO]`（冰冻直升机）的两个底层引擎怪癖做精准适配：
    1. **抛射体 `AG=no & AA=no` 特例**：MO 为禁止玩家 `Ctrl+地面` 预蓄力，将玩家版 `[CRYO]` 抛射体 `InvisibleCryo` / `CryobeamIP` 设为 `AG=no, AA=no`（导致原版 `Allowed_Threats() == 0` 刷兵脚本发呆）；但 `TechnoClass::Can_Fire`（`techno.cpp:3017-3042`）对地面 `TechnoClass*` 目标从不检查 `Bullet->AG`，仅检查 `LandTargeting != Land_Not_OK`（纯防空弹恒为 `AA=yes, AG=no`）。因此 `FillWeaponProjectileAndRange` 修正为 `CanAG = !isLandNotOk && (pProj->AG || !pProj->AA)`，完美放行 `CRYO` 对地锁定而不误放纯防空弹。
    2. **`BalloonHover=yes` 悬停态移动判定**：`JumpjetLocomotionClass`（`jumpjet.cpp:409,816`）在带目标抵达悬停点切入 `HOVERING` 时不会清空 `FootClass::Destination`（`NavCom`），`UnitClass::Can_Fire`（`unit.cpp:3813`）专门改查 `Locomotor->Is_Moving_Now()`。Step 2 对 `BalloonHover` 单位同步对齐 `Locomotor->Is_Moving_Now()`，确保悬停到位瞬间立即解除移动态限制。
- **按效用分流与防撞车**：
  - `ArmorShred`（优先匹配，如 `CRYO` 全 6 阶 / `COYO` / `SYNC`）：优先给高血高价硬目标挂破甲，`CRYO` 蓄力期间保持 `HardLocked` 防清零，已破甲/已占位者乘 `0.25×` 扩散；
  - `FirepowerDown`（如 `SUPR` `-0.5x` 反转士、`COON`/`RACC` 副武器 `0x` 缴械）：优先压制最高 `LiveThreat` 的敌方武装主力，已压制或同帧已占位者乘 `0.12×` 自动扩散；
  - `Emp` / `SpeedDown`（如 `COON`/`RACC` 主武器反防御塔 EMP）：优先控高威胁活跃目标（非武装建筑乘 `0.10×`），并按 `ControlBits::Emp` 自动分散瘫痪多座防御塔；`AlreadyLethal` 濒死目标乘 `0.15×` 避免浪费控制弹。

### 2.3 Channel T（超时空抹除通道：`CLEG` / `CHRTNK` / `SIREN`）
- 尊重 `Ammo == 0` 门禁（如 `CHRTNK` 未充能完毕自动跳过；Ares 3.0 `Reload=490` 装填期返回 `REARM` 允许炮塔提前预瞄）与持续抹除 `HardLocked`；
- 按 `TargetValue × WarpRate / max(WarpRemaining, 10)` 打分，对已有队友抹除中的目标（`IsBeingWarped`）给予 **`1.35×` 协同集火加成**，鼓励多台超时空单位合力加速蒸发高价重甲。

---

## 三、300+ 单位高低地实机压测验收与构建记录

### 3.1 高低地 300~319 单位对称对抗实测（Matches #9~#14）
- **战局胜负逆转（`149 vs 149`，双方各 `$110,600` 混合编队含高地悬崖）**：
  - 原版基线（#9/#10，`Mode=1` 未框选）：己方溃败仅剩 `1~2` 单位，敌方残余 `36~42` 主力；
  - 开启火控（#11/#12，`Mode=2` 全军接管）：己方大胜存活 **`86`（`$71,580`）** 与 **`118`（`$99,580`，战力保全/策反率达 90%）**，敌方仅余 `2~6` 残兵。
- **特种通道与底座验证**：
  - **Channel M（`8×YURI` + `2×MIND`）**：策反敌军数从原版 `1~5` 个残血炮灰跃升至 **`11` / `22` 个高血主力**（含 `91% HP EMPR`、`93% HP TTNK`、`MAMM`）；全部 `16` 名满槽 `YURI`（`Cap=(1, 1)`）在 24 次快照中 **`100%` 保持 `Tgt=None`（0 次强行换抓、0 次误放叛变）**，`MIND` **0 次过载自爆**。
  - **Channel T（`4×CHRTNK`）**：**0 次浪费 490 帧冷却在步兵身上**，`100%` 锁定重型装甲并复现双车协同抹除。
  - **Channel C（`4×COON`）**：实战同时缴械敌方 3 台重坦（`Arm/FP` 置 `0.00`）并触发己方受控坦克 `CeaseFire=17` 静默停火；排查出的 `CRYO`（`AG=no & AA=no` + `BalloonHover`）与 `COON` 双槽反建筑分支已在 **Step 4B.1** 闭环修复。
  - **高地射程与预算制 LOS**：全量快照合法 `FireError` 率 **`100%`**（`0` 次 `AMMO`/`ILLEGAL`/`CANT`/`RANGE`），平均每活跃周期仅执行 **`2.1~2.2` 次** LOS 射线检测，成功识破悬崖死锁并静默断火重选。
  - **计算性能**：300~319 单位混战稳态 `ActAvg = 104.5~151.5 μs`，1 帧 Guard `1.6~2.3 μs`，`DamageMatrixCache` 命中率 **`99.8%`**，`EventOrders = 0`，Syringe 干净退出 `0`。

### 3.2 构建与四路 Hook 校验
- **编译**：`scripts/build_x86.bat`（MSVC `19.51` x86 Release + Ninja，关闭 `/GL`），**0 警告、0 错误**。
- **四路 Hook 校验**：`tools/check_ares_hooks.py --verify-dll` 对 `3,025` 条占位区段校验 **8/8 ALL CHECKS PASSED**，已部署至 `d:\心灵终结\SmartFireControl.dll`。
