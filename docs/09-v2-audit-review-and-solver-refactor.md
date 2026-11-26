# 09. V2 审计分支复核、安全项合入与 `src/solver/` 模块拆解记录

本文档记录对外部审计分支 `fix/v2-core-audit`（`6ee5f97` / `75a9d86` / `bc58f71`）结合本机实机文件（`rulesmo.ini.orig`、`ra2-decomp`、`Antares`、`YRpp`、`Ares.dll`）与**计算时间控制**的复核结论、已合入 `main` 的零风险/减负项，以及 `src/solver/` 的首轮模块化拆解基线。

> **关联文档**：原外部审计问题清单见 [08-code-review-and-fix-plan.md](08-code-review-and-fix-plan.md)；本文档仅记录实机核验纠偏、已落地变更与待讨论专题，不重复堆砌旧文档内容。

---

## 一、已合入 `main` 的第一类零风险 / 减负项

以下改动均满足**零热路径回归、零或负计算开销、逻辑经实机/源码核验无误**：

| 模块 | 文件 | 合入内容 | 性能影响 |
| :--- | :--- | :--- | :--- |
| **主循环 / 热键** | `src/hooks/probe_hooks.cpp` | 移除 Hook A 每 4 帧冗余 `MeasureBulletScan()`（改为 `O(1)` 读 `BulletClass::Array.Count`，详细扫描仅留 F9）；`HandleCycleMode` / `SfcToggleHudCommandClass` 补 `IsAllowedSession()` 门禁 | **正收益（降耗时）** |
| **Ares 互操作** | `src/bridge/ares_interop.cpp` | `QueryVerses` 增空指针与 `std::isfinite` 检查，回退分支返回 `true`，根治缓存穿透 | **正收益（防穿透）** |
| **静默发令** | `src/control/order_dispatcher.cpp` | 新增 `ShouldPreserveAttackMoveTimer`，同时保护 `AssignTargetSilent` 与 `CeaseFireSilent` 不饿死行军态 `UpdateAttackMove()` | `0` |
| **兵种画像** | `src/solver/unit_profile_cache.{h,cpp}` | `InspectWeaponChain` 与 0 伤控制通道过滤 `AffectsEnemies == false`；新增 `PayloadAAWeapon / PayloadAAWeaponIdx` 供蓄能加特林奇数对空槽使用（保持原有 `GetOrBuild(pUnit, pType)` 接口） | 仅建档期执行 |
| **战场快照 / 分级** | `src/solver/battlefield_snapshot.cpp` | 无武装建筑软上限 `kUnarmedBuildingSoftCap = 384`（`512` 容量内预留 128 槽）；大建筑占地半宽补偿 `BuildingRangeBonusLeptons`（`!IsArcing`）；样本敌军增加人质回退；无制导慢炮弹（`ROT==0 && (Arcing\|Inaccurate)`）对移动中 `FootClass` 在途伤害 `0.35×` 折减；心控人质 14 格施法者可达性门控 | 极低（无心控/慢弹时近 `0`） |
| **射手解析** | `src/solver/shooter_builder.cpp` | 步兵 `InfantryClass::IsFiring` 临开火防抖标记；蓄能加特林实时阶段 `CurrentGattlingStage * 2` 射程与奇数对空槽；`!IsArcing` 建筑查询半径加 `kBuildingQueryPadLeptons = 640` | 极低 |
| **纯数据打分** | `src/solver/target_scoring.cpp` | AOE 直接溅射跳过 `DamageSelf=no` 射手自伤；大建筑 `!IsArcing` 射程平方补偿；步兵 `IsFiring` 纳入临开火防抖迟滞；人质紧急脱离限定 `Tier >= 2` | 略微降耗时 |
| **Step 4 核验** | `src/solver/fire_control_solver.cpp` | `IsFireErrorAcceptable` 放行 `FireError::BUSY`（航母/子机弹射间隔） | `0` |

---

## 二、`src/solver/` 模块化拆解基线

原 `1,733` 行的单体 `fire_control_solver.cpp` 已按**执行频率、数据流阶段与引擎调用红线**拆为以下独立模块（同步更新 `CMakeLists.txt`）：

| 文件 | 规模（行） | 职责边界 | 性能与编译约束 |
| :--- | :---: | :--- | :--- |
| `src/solver/solver_context.h` | ~254 | 超参数 `solver_cfg`、POD 快照结构、`SolverContext` 静态工作区、公共内联工具 | 静态存储、零堆分配、严禁栈上实例化 |
| `src/solver/cease_fire_guard.{h,cpp}` | ~12 / ~55 | **1 帧极速停火守卫**（负火力 & 无敌壳熔断） | 保留 `if (!pUnit->Target) continue;` 标量短路，严控每帧 `< 2 μs` |
| `src/solver/battlefield_snapshot.{h,cpp}` | ~17 / ~383 | **Step 0 & Step 1**：单趟敌我快照、空间入桶、在途弹丸、语义分级与 `AllocHp` 初始化 | 每 4 帧执行 1 次 |
| `src/solver/shooter_builder.{h,cpp}` | ~24 / ~463 | **Step 2**：我方射手门禁、武器预解析、只读 ROF、`HardLocked` 与两梯队排序 | 每 4 帧执行 1 次；严禁调 `GetROF` |
| `src/solver/target_scoring.{h,cpp}` | ~44 / ~618 | **Step 3**：纯数据打分、非 AOE 极速单目标路径、Top-5 AOE 精算与迟滞判定 | **严格零引擎/Ares 调用**；扫描与打分同 TU 内联（适配关闭 `/GL` 基线） |
| `src/solver/fire_control_solver.{h,cpp}` | ~24 / ~215 | 对外入口 `ResetMatch` / `Tick`、QPC 计时、**Step 4** 单目标 `GetFireError` 复核与静默派发 | 主干清晰，便于后续接入射线配额与时间片预算 |

*(既有基础组件 `damage_matrix_cache.{h,cpp}`、`unit_profile_cache.{h,cpp}`、`spatial_grid.{h,cpp}` 保持原职责。)*

---

## 三、暂缓合入项（已于 [10-step4b-v2-hardening-and-special-channels.md](10-step4b-v2-hardening-and-special-channels.md) 按性能重构方案落地）

### 3.1 性能 / 计算时间需重构后再接入（`fix/v2-core-audit` 思路参考）
1. **LOS 弹道遮挡（`GetFireError(..., true)`）**：原分支对全员 `curIdx` 无条件射线检测、且失败不扣 `retargetsThisCycle` 预算，隔墙/隔崖对峙时会退化为 `6 × N` 次 `Map[cell]` 射线遍历；同时砍掉了非 AOE 单目标快路径。后续需配合**独立每周期射线配额**与**懒回退**设计，并补充 Step 3 高地/对空/碉堡射程余量。
2. **大地图 `SpatialGrid` 覆盖 `512×512`**：原分支改 `kCoordShift = 12` 会使每桶面积扩大 `4×`（伤害常规地图与 AOE 溅射剪枝效率）。后续优先采用 **`64×64` 桶 + 保持 `kCoordShift = 11`（`8×8` 格）**，仅 `8 KB` L1 驻留。
3. **双武器切枪与 `SelectWeapon`**：严禁将 `SelectWeapon` 放入 Step 3 内循环；后续在 Step 0/2 预取 `IsOnWater` / `IsOverpowered` 等轻量字段保持 Step 3 零引擎调用。
4. **状态表清理（`PruneStaleEntries`）与扩容（`512 -> 1024`）**：`PruneStaleEntries` 须按高负载且实际存在过期项时触发并统一探测步数 `32`；扩容到 `1024` 须搭配单周期计算时间/分片轮转预算。

### 3.2 已拦截的实机逻辑回归（不可照搬）
1. **`pType->GetWeapon(s, isElite)`**：无非精英回退且绕过 Ares `>18` 槽（`rulesmo.ini.orig` 实测 160 个无 `ElitePrimary` 兵种三星即失能）；后续改用原生 `GetEliteWeapon(s)` 回退 `GetWeapon(s)`。
2. **`Gunner` 扫描 `0..17` 槽**：`FV`/`AMC`/`TENGU` 槽 `17`（`Weapon18`）为 `FVSpiderBomb (Suicide=yes)`，静态扫描会把全图 IFV 标成自爆并踢出火控；后续静态建档仅扫槽 `0`，活跃 `CurrentWeaponNumber` 在 Step 0/2 动态处理。
3. **`OpenTopped` 整车跳过 + 乘客火力错算**：MO 3.3.6 有 5 个 `InitialPayload` 主战单位（`SUNB`/`MAGNET`/`NAUT`/`CYCL`/`SALA`）及 `CNTR`/`APOC` 均带 `OpenTopped=yes`，整车跳过会直接禁用它们；且乘客应使用自身 `FirepowerMultiplier × OpenToppedDamageMultiplier`，不可再乘车体 `FirepowerMultiplier`；每帧守卫查乘客也必须先以 `Passengers.NumPassengers > 0` 短路。
4. **其余细节**：`MindControl` 需直接 `OptOutAuto = true`（防 `YURI`/`YURIPR`/`YURIX` 经副武器 `PsiWave` 漏过）；`Hook C1` 需区分 `Ctrl+Shift` 攻击移动点敌与显式集火，且 `RecordHumanDeploy` 需同步清理手动锁靶。

---

## 四、构建与静态验证记录

- **构建**：`scripts/build_x86.bat`（MSVC `19.51` x86 Release + Ninja），**0 警告、0 错误**。
- **Hook 校验**：`tools/check_ares_hooks.py --verify-dll` 对 `Ares.dll` / `Ares.dll.inj` / `cncnet5.dll` / `cncnet5mo.dll` / `gamemd.exe` 共 `3,025` 条占位区段校验 **8/8 ALL CHECKS PASSED**。
