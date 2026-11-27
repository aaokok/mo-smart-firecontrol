# 11. Step 4C：三方静态审计交叉核验与择优整合记录

本文档记录在 `main @ 04f6eaa`（Step 4B.1 基线）之上，针对三条独立 LLM 静态审计分支（`audit/claude-opus-solver-20261127`、`audit/codex-solver-fixes-20261127`、`audit/gemini-4-neon-v2-solver-20261127`）结合本地 `references/ra2-decomp/`、`references/Antares/`、`third_party/YRpp/` 与 `rulesmo.ini.orig` 开展的底层引擎真值核验、文档边界核查、择优合入与构建验证结论（整合分支：`integrate/v2-audit-20261128`）。

---

## 一、底层引擎与规则真值核验结论

所有争议与高风险假设均已通过本地反编译与规则实查落锤，避免将静态推测或刻意设计误改为回归：

| # | 核验主题 | 源码 / 规则实证结论 |
| :-: | :--- | :--- |
| 1 | **`GetFireError` 第三参语义** | `ra2-decomp/src/techno.cpp:2852-2856, 3137-3139`：`true` 才会执行 `In_Range` 与 `FindFirstImpenetrableObstacle` 地形弹道遮挡检测；`YRpp/TechnoClass.h:293` 参数名 `ignoreRange` 确凿为历史反写笔误。 |
| 2 | **`Can_Fire` 返回顺序与 `REARM` 遮蔽 LOS** | `techno.cpp:3060-3139`、`building.cpp:3260`、`unit.cpp:3775`：`RearmTimer > 0`（或 `DelayBeforeFiring > 0` / `CountLaunchingSpawns > 0`）在第二批 `ILLEGAL` 与 `In_Range`/LOS **之前直接返回 `REARM`/`BUSY`**。但引擎另有无前置 `REARM` 的虚函数 **`IsCloseEnough(pTarget, wIdx)`**（`vtable +0x3A8`，直通 `In_Range` + 地形 LOS 射线）。 |
| 3 | **`SelectWeapon` 真值与 `[RIOT]` 切枪机制** | ① `SelectWeapon(nullptr)` 全兵种安全（`techno.cpp:391` 有空指针卫兵）；② `SelectWeapon` **从不检查 `Range`、`MinimumRange`、`PassiveAcquire`、`CanTarget`、`Primary->Bullet->AG`**；Ares 3.0（`Antares/Ext/WarheadType/Hooks.Verses.cpp:19-35`）顺序为：`Primary Verses==0 -> 1` → `Secondary Verses==0 -> 0` → 水上（`!InAir && !OnBridge && (Water \|\| Beach)`）`SelectNavalTargeting` → `LandTargeting==2` → `IsInAir && Sec.AA` → `0`；③ 实查 `rulesmo.ini.orig`：`[RIOT]` 切副武器清驻军楼的唯一驱动字段是 `[RiotGunWH]` 对 `garrison_a/b/c` 的 **`Verses=0%`**，而非 `PassiveAcquire`。 |
| 4 | **`OpenTopped` 敞篷车与乘客开火链** | `techno.cpp:9195-9202`：`EnteredOpenTopped` 调用 `Logic.Submit(who, false)` 将 `InLimbo` 乘客放回主循环，车体 `Target == nullptr` 时乘客仍独立索敌开火；原 `CeaseFireSilent` 清空乘客目标后未延长乘客自身 `TargetingTimer`，导致次帧立刻重新索敌并被 Guard `!pUnit->Target` 短路漏管。 |
| 5 | **建筑地基补偿与高地射程** | `techno.cpp:1488-1602` & `Antares/Hooks.Foundation.cpp`：建筑补偿 `((W+H)<<6)` 仅适用于 `!IsArcing`，Ares `Foundation=Custom` 无 `640` 硬上限；高地射程对 `diff ∈ [0, 31]` 可用 32 级整数 LUT 逐比特精确复现（且直射即使 `bonus == 0` 仍含 `104 * diff` 斜距分量，高差应取 `Cell->Level + (OnBridge ? 4 : 0)` 而非斜坡 `dz / 104`）。 |
| 6 | **`CaptureManager` 过载与 `SpawnOwner` 飞弹** | ① `MIND` `CannotControlAnyMore()` 恒为 `false`，4 帧空档内确可能受原版被动索敌/反击偷抓自伤，需在 1 帧 Guard 设硬线；固定槽 `YURI` 满槽时 `CannotControlAnyMore()==true` 但 `CanCapture()==true`，须继续由 `CannotControlAnyMore` 守卫不自动换抓。② `MissileSpawn` 飞弹脱链后 `SpawnOwner` 仍指向存活母舰，原 `battlefield_snapshot.cpp` 顺序误将其与 Tier 0 自爆子机压入 Tier 2。 |
| 7 | **文档设计原意核对** | ① `docs/03` 原意确为 Tier 0 吃满 `1.60×` 保险溢出后饱和转火（非无限吸火）；② 手动长程锁靶用户拍板口径为**右键点敌持续锁定至目标死亡 / 退出 `Mission::Attack` / 玩家改发其他指令**。 |

---

## 二、已合入改动清单（Step 4C V2）

### 2.1 确定性 Bug 与状态机安全边界（A1~A10）

| 编号 | 主题 | 涉及文件 | 落地实现 |
| :-: | :--- | :--- | :--- |
| **A1** | **Tier 0 吃满 `1.60×` 后饱和转火** | `solver_context.h` | `DeductEnemyAllocHp` 移除 `if (e.Tier >= 1)` 守卫；Step 1 仍保持 Tier 0 初始化不轻信慢弹。 |
| **A2** | **`SpawnOwner` 折扣豁免 Tier 0 与 `MissileSpawn`** | `battlefield_snapshot.cpp` | 子机折扣增加 `e.Tier != 0 && !(e.Type && e.Type->MissileSpawn)`，保护在飞 V3/无畏舰导弹与自爆子机。 |
| **A3** | **Direct 降权心控认领目标 + AOE 跳过 Tier 2 人质** | `target_scoring.cpp`、`solver_context.h` | Direct 对非 Tier 0 且已置 `PendingControlMask::MindControl` 目标乘 `0.30`；AOE 溅射收益跳过 `j.IsHostage && j.Tier >= 2`。 |
| **A4** | **敞篷车全链路停火 / 准入 / 派发闭环** | `cease_fire_guard.cpp`、`shooter_builder.cpp`、`order_dispatcher.cpp` | 1 帧 Guard 将 `hasPassengers` 前置至 `!pUnit->Target` 之前，同步查乘客负火力与乘客独立锁定的铁幕/99×无敌目标；Step 2 补 `HasNonFiringOpenToppedPassenger` 准入门禁与 `UsesPassengerWeapon`；`CeaseFireSilent` 延长每名乘客 `TargetingTimer` 并仅在实际清靶时计数，`AssignTargetSilent` 不给负火力乘客派靶。 |
| **A5** | **AOE 严重友伤停火 & MIND 过载清靶解耦** | `target_scoring.{h,cpp}`、`special_channels.cpp`、`fire_control_solver.cpp` | 统一收敛为 `bool MustClearCurrent`，解耦 `CandCount == 0`、迟滞与换靶预算；覆盖已致死炮灰与 `HardLocked` 蓄力 AOE 严重友伤，以及 MIND 过载持快照外旧靶场景。 |
| **A6** | **1 帧 Guard 补 `MIND` 过载硬线** | `cease_fire_guard.cpp` | 堵住 1~3 帧偷抓空档：`curNodes >= safe+1` 或 `curNodes == safe && (hpRatio <= 0.70 \|\| 建筑 \|\| Cost < 1500)` 时静默停火，同步放行手动长程锁。 |
| **A7** | **手动长程锁靶 + 切指令清锁 + 驱逐保护** | `fire_control_state.{h,cpp}`、`probe_hooks.cpp`、`shooter_builder.cpp`、`cease_fire_guard.cpp` | 启用 `IsManualTargetLocked` 持续锁定并刷新 `LastTouchedFrame`；`Hook C1/C2` 收到 `Move/QMove/AttackMove/Guard/Area_Guard/Hunt/Ctrl+Shift/Scatter` 时立即 `ClearManualOverrideOnActiveOrder`；`Stop`/`Other` 同步清 `ManualAttackUntilFrame`；1 帧 Guard 放行手动长程锁；满探测窗驱逐优先保护活跃手动/长程锁条目。 |
| **A8** | **双武器 Ares 3.0 真值对齐 & 三槽一致** | `target_scoring.{h,cpp}`、`special_channels.{h,cpp}`、`battlefield_snapshot.cpp`、`fire_control_solver.cpp` | 共享 `PredictDualWeaponIndex` 严格按 Ares 3.0 `SelectWeapon` 顺序预测（剔除虚构 `Range`/`PassiveAcquire` 回退，补全水上 `!OnBridge && (Water\|\|Beach)` 与完整 `SelectNavalTargeting`）；Step 4 校验原生 `SelectWeapon` 与预测槽，不一致时以真实槽位重核 AOE 友伤与得分并按真实槽位扣账；同步修复 `Temporal` 槽位硬编码 `0` 与 `HardLocked` 控制槽位错占。 |
| **A9** | **建筑动态最大地基查桶 + `UnitProfileCache` 脱钩** | `solver_context.h`、`battlefield_snapshot.cpp`、`shooter_builder.cpp`、`target_scoring.cpp`、`special_channels.cpp` | Step 0 统计 `MaxBuildingRangeBonus` 与 `LowestGroundZ`（初值 `INT_MAX`）动态覆盖超大自定义地基与高崖斜距；移除 `FriendSnap::Profile` 裸指针改内联 3 个标量字段，杜绝缓存 32 步探测覆写悬空。 |
| **A10** | **`DeployFire` 判空 + `UniqueId` 稳定排序 + 版本标识统一** | `shooter_builder.cpp`、`dllmain.cpp`、`logger.cpp`、`probe_hooks.cpp` | `Infantry && DeployFire` 补 `if (pProbeTgt)`；排序末级按 `UniqueId` 稳定决胜；统一标识为 `Step 4C V2`。 |

### 2.2 LOS 行为防抖与轻量低侵入优化（B1~B5）

| 编号 | 主题 | 落地实现 |
| :-: | :--- | :--- |
| **B1** | **独立跨周期 LOS 记忆 + `REARM` 穿透闭环** | 在 `SolverContext` 内建独立定长静态 `LosMemo[512]`（不挤占 `FireControlState`），**每射手 2 槽**（防 A/B 双隔崖乒乓与懒抽检覆写），75 帧 TTL + 双向 `192 leptons (0.75 格)` 移动失效 + 帧号倒退保护；Step 4 对障碍敏感武器在 `GetFireError(..., true)` 返回 `REARM`/`BUSY` 时按需补调 `IsCloseEnough()` 穿透 `REARM` 验地形 LOS。 |
| **B2** | **Step 4 双预算与防饥饿** | 重型 LOS `32` + 总引擎探针 `64`；有效当前靶零调用免预算放行；重型耗尽改 `continue` 不截断轻型候选；所有引擎调用位于预算检查之后；懒抽检独立限额 `12`，重型过半后单射手限 `1` 次重型射线防队首饥饿（不破坏 `FriendOrder` 优先级）。 |
| **B3** | **空选 / 无敌军早退 & `CurrentObjects` 直扫** | `SelectedOnly` 空选时早退清零 HUD 计数；`EnemyCount == 0` 时早退；`SelectedOnly` 下 1 帧 Guard 与 Step 2 直接遍历 `ObjectClass::CurrentObjects`。 |
| **B4** | **高地射程 32 级整数 LUT** | `PopulateRulesRangeParams` 预计算 `ElevBonusDirect[32]`（含 `bonus == 0` 时的 `104 * lvl` 斜距）与 `ElevBonusArcing[32]`，Step 0/2 缓存 `CellLevel = pCell->Level + (OnBridge ? 4 : 0)` 替代 `dz / 104`，Step 3 纯查表零 `sqrt`/除法。 |
| **B5** | **状态表顺手复用 + 辐射缓存 + 轻量 F9 观测** | `FindOrInsert` 沿途复用过期槽（保留 `MaybePruneStaleEntries` 并纳入 QPC 计时区间）；`RulesRangeParams` 缓存 `RadSiteWarhead` / `RadLevelFactor` 消除 Step 3 单例访问；F9 新增 `[SOLVER-JITTER]` 输出 `Probes / BudgetHit / LosMemoSkips` 与 8 桶延迟直方图。 |

---

## 三、刻意不合并 / 暂缓项（按既定原则过滤）

1. **保留 `Logger::Log` 每行 `std::fflush`（不合入 B6）**：热路径（`src/solver/`、`src/control/`）零日志调用，保留每行 `fflush` 可确保实机调试发生闪退时崩溃前最后一条 `[HUMAN]` / 诊断日志 100% 完整落盘。
2. **放缓高侵入/微收益性能优化**（稳态求解已仅 `104~151 μs`，且逐一确认无夹带正确性修复）：Claude 自适应 `4×4/8×8` 网格与分帧预热画像；Gemini `256` 项 `atan2` 查表/点积公式改写、粗距离裁剪与 `AllUnits` `PlayerTechnos[]` 缓存；Codex 同射手旧靶评分复用与网格跳过清 `m_next`。
3. **三方分支 `docs/` 删改全部忽略**：保持主线文档历史可溯源，统一由本文档及索引增量同步。

---

## 四、构建验证与实机回归清单

- **编译验证**：`scripts/build_x86.bat`（MSVC `19.51` x86 Release + Ninja，`/W4 /permissive- /Zp8 /EHs-c- /GR-`，关闭 `/GL`），**0 警告、0 错误**。
- **四路 Hook 校验**：`tools/check_ares_hooks.py --verify-dll` 对 `3,025` 条占位区间校验 **8/8 ALL CHECKS PASSED**。
- **待实机回归验收清单**：
  1. `test.map` 300+ 单位高低地对抗：核查 `[SOLVER-JITTER]` 延迟直方图、`LosMemoSkips`、隔崖无“切靶 ⇄ 停火”抖动，以及 Tier 0 饱和后多余射手转火。
  2. 敞篷载具含 1 名负火力乘客 + 1 名正常乘客（从有靶与空靶出发）：验证禁射期间车体与乘客目标持续清空且不反复回血。
  3. 右键点杀 15 格外敌军（行走超 3 秒）：验证持续锁定至目标死亡；按 `S` 后立刻点移动/`AttackMove`/`X` 散开验证瞬时清锁恢复火控。
  4. `[RIOT]` 清驻军楼、`[COON]`/`[RACC]` 反建筑 EMP + 反坦克缴械、`[MIND]` 过载红线 1 帧拦截、V3/无畏舰来袭飞弹防空拦截。
