# 07. Step 3 — V1 智能火控求解器实现说明

本文档记录 `mo-smart-firecontrol` 第三阶段（**Step 3：完整 V1 智能火控求解器**）的工程架构、核心缓存数据结构、Step 0–4 求解流水线、MO 3.3.6 实战边界规则与 A/B 观测体系，对应源码位于 `src/solver/` 与 `src/hooks/probe_hooks.cpp`。

---

## 一、演进背景：从 Step 2 实战日志到 Step 3 V1

在 Step 2 中等规模 115 单位混战实测（`SmartFireControl_20261125_214221.log`）中，底层双轨静默控火通道已验证通过（587 次切靶含 109 次移动开火拉扯，峰值仅 `99.0 μs`，`exit code 0`），同时也暴露出 Step 2 极简启发式打分的 3 个结构性短板：

1. **高单发重火力抢打残血小兵（溢出浪费）**：Step 2 按数组自然顺序遍历并用 `ShotDmg / max(HP, 25)` 评分，导致 `TTNK`（99 伤）去抢打 `2 HP` / `13 HP` 残血 `E2`，造成巨额伤害溢出。
2. **蓄能加特林（`PROME` / `TARCHIA`）前段 0 伤武器无法评估**：`PROME` 第 0 阶段为 `PrometheusCharge (Dmg=0, RateDown=200)`，Step 2 判其伤害为 0 而放弃选靶，致使其对着残血步兵空蓄能。
3. **跨局日志覆盖与 F9 截断**：此前日志每次重启覆盖写入，且 F9 仅打印前 64 单位，不利于中等规模 A/B 对照评估。

Step 3 V1 求解器针对以上问题完成全面升级，同时坚守**零堆分配、零 RNG 副作用、Step 3 内循环零引擎/Ares 调用**三大工程红线。

---

## 二、模块清单与静态内存布局

全部核心求解组件位于 `src/solver/`，采用静态定长数组存储，对局内 **0 次 `new` / `malloc`**：

| 模块文件 | 核心职责 | 静态内存占用 | 关键约束 |
| :--- | :--- | :---: | :--- |
| `src/solver/damage_matrix_cache.{h,cpp}` | `16,384 × 12 B` 开放定址哈希缓存 `(WarheadTypeClass*, ArmorIdx) -> (Verses, PA, FF, Ret)` | **`192 KB`**（常驻 L2） | 懒加载调用 `AresInterop::QueryVerses`，命中零跨界调用；`ResetMatch()` 清空 |
| `src/solver/unit_profile_cache.{h,cpp}` | `2,048` 槽开放定址单位静态画像缓存 | `~144 KB` | **严格按实时 `TechnoTypeClass*` 查表**（禁止绑死 `UniqueID`），确保 `Convert.Deploy` 换形态（如 `CHRTNK <-> CHRTNK2`）即时切换武器画像 |
| `src/solver/spatial_grid.{h,cpp}` | `32×32` 侵入式静态链表网格（每桶 `8×8 Cell = 2048×2048 Leptons`） | **`3 KB`**（常驻 L1） | 使用 `coord >> 11` 零除法寻址，每周期 `memset(0xFF)` 一键清桶 |
| `src/solver/fire_control_solver.{h,cpp}` | Step 0–4 完整 V1 求解器（含 `512` 敌/`512` 友快照 + `1,024` 槽 $O(1)$ 指针索引表） | `~180 KB` | 每 `4` 帧（7.5 Hz）执行；Step 3 内循环绝对零引擎调用 |

---

## 三、Step 0–4 完整求解流水线

### Step 0：单趟实体快照、空间入桶与真实在飞弹丸账本
1. **单趟扫描 `TechnoClass::Array`**：
   - 收集所有存活、敌对、非中立、未处于铁幕 / `ArmorMultiplier >= 5.0` 无敌壳、且对玩家可见的敌军写入 `EnemySnap[512]`；
   - **可见性规则**：遵循 YR / MO 3.3.6 原版机制，**不检查战争迷雾/黑幕**，仅拦截未进入玩家反隐传感器范围的隐形单位（`CloakState::Cloaked && !Sensors_InclHouse`）；
   - 同时构建 `O(1)` 开放定址指针映射表 `g_enemyPtrMap`（`1,024` 槽）并将敌军头插进 `SpatialGrid`。
2. **线性扫描 `BulletClass::Array`（在飞伤害账本）**：
   - **保留 `Owner == nullptr` 孤儿弹丸**（发射者阵亡后在飞炮弹仍精准结算）；
   - 通过 `g_enemyPtrMap` $O(1)$ 定位目标并查 `DamageMatrixCache` 累加 `IncomingRawDmg[e]`（按 `Rules->MaxDamage * EffectiveArmorMult` 封顶）；
   - 统一工作于“原始未减伤等效血量空间”：
     $$\text{RealRawHP}[e] = e\text{->Health} \times \text{EffectiveArmorMult}_e, \quad \text{EstRawHP}[e] = \max(0,\ \text{RealRawHP}[e] - \text{IncomingRawDmg}[e])$$

### Step 1：敌方语义预处理 $O(M)$
1. **实时威胁 `LiveThreat[e]`**：
   - 取自 `UnitProfile::StaticThreatDPS * FirepowerMultiplier`；
   - 若敌军处于 **EMP / `Deactivated` / `BeingWarpedOut` / `DisableWeaponRemaining > 0` / `DriverKilled` / `FirepowerMultiplier <= 0` / 无武装**，即时威胁直接归 `0`，自动降低已瘫痪目标的仇恨。
2. **三档分级（Tier 0 / 1 / 2）与目标价值 `TargetValue[e]`**：
   $$\text{TargetValue}[e] = (\text{Cost}_e \times 0.01 + \text{LiveThreat}_e \times 0.35) \times \text{RoleMult}_e$$
   - **Tier 0（绝杀级，`SafetyFactor = 1.60`）**：
     - 控着我方人质的心控施法者 `MindControlledBy`（额外叠加 `1.5 × (人质造价分 + 人质威胁分)` 悬赏）；
     - 敌方自爆单位（`Suicide=yes`，`RoleMult = 2.2`）；
     - 血量基线保底 `max(EstRawHP, 0.85 * RealRawHP)`，**关闭溢出惩罚、关闭切靶迟滞与冷却**。
   - **Tier 1（常规战斗单位，`SafetyFactor = 1.12`）**：
     - `EstRawHP <= 0` 时直接标记 `AlreadyLethal` 防止鞭尸。
   - **Tier 2（抑制/兜底级，`SafetyFactor = 1.00`）**：
     - 无武装普通建筑（`RoleMult = 0.35`）；
     - 航母存活在场时的免费子机（`SpawnOwner != nullptr`，`RoleMult *= 0.30`）；
     - **被心控友军（人质）分级规则**：无论有武装还是无武装（如矿车/MCV），**均不强制停火**，统一降为 Tier 2 低权重兜底（有武装 `RoleMult = 0.06`、无武装 `RoleMult = 0.025`）。射程内只要有真敌人或心控源，优先打真敌人/斩首救人；射程内仅剩人质且救不到心控源时，正常处理，既不站着挨打也不白送矿车。

### Step 2：射手过滤、武器预解析、只读 ROF 与峰值伤害排序
1. **合规与安全门禁**：
   - 仅限离线单机且非观战（`SessionClass::IsSingleplayer() && !IsCurrentPlayerObserver()`）；
   - 模式支持 `Off` / `SelectedOnly`（默认）/ `AllUnits`（`F8` 循环切换）；
   - **负火力主动熔断**：`FirepowerMultiplier <= 0` 且当前瞄准敌人时，立即 `CeaseFireSilent` 静默停火（不打断撤退走位）；
   - **人工让权保护**：手动点射 `60` 帧、`S` 停火/`Enter`/`Capture`/`Sabotage`/`Repair` `45` 帧、`D` 换形态部署 `10` 帧；`Ctrl+点击` 强攻友军/中立/地板则**无限让权**直到玩家改令；
   - **移动开火拉扯保护**：`FootClass::Destination != nullptr` 时仅允许原生 `OpportunityFire=yes && !DeployToFire` 单位静默换靶，零刹停、不清空 `NavQueue` 与 `AttackMove` 状态；规划路径（`PlanningPathIdx != -1`）跳过；
   - **蓄力与时空强锁定**：`TemporalImUsing->Target != nullptr` 或 `IsChargeGattling && GattlingValue > 0 && 当前目标仍有效` 时标记 `HardLocked=true`，锁死不换靶，并在 Step 3 优先将其预期伤害计入目标 `AllocHP` 扣减。
2. **武器预解析与纯只读 ROF**：
   - **严禁调用原生 `TechnoClass::GetROF`**（其内部推进全局随机数），改为纯只读公式：
     $$\text{EffectiveROF} = \max\!\left(1.0,\ \text{Weapon->ROF} \times \text{House->ROFMultiplier} \times \text{VetROF} \times \text{AresROFMult}\right)$$
   - **航母代理**：`Spawns != nullptr` 时用载体射程 + 子机武器伤害/弹头/ROF；
   - **蓄能加特林**：`IsChargeGattling`（`PROME` / `TARCHIA`）使用第 0 阶段射程包络 + 峰值载荷武器 `PayloadWeapon` 评估护甲克制与伤害；
   - **双弹夹 / `NoAmmoWeapon=1` 兼容**：当 `pType->Ammo > 0 && pUnit->Ammo == 0` 时，用单次 `SelectWeapon` + `GetFireError` 探测（`ABRM` 自动解析副武器 `AbramsLaser`，`HTNK` 解析 `Super120mm`，真正空弹的 `CHRTNK` 因 `FireError::AMMO` 被跳过）；
   - **常规双武器**：预解析当前活跃的最多 2 个有效正伤武器槽，存入 `FriendSnap::Weapons[2]`。
3. **射手索引排序**：
   - 按 `HardLocked` 优先、再按 **`PeakShotDmg` 降序**排列：高单发重炮/坦克（`PROME` / `CHRTNK` / `AIMORA` / 满弹 `ABRM` / `TTNK`）先抢厚血重甲，高射速低单发单位（`E2` 步兵、空弹激光 `ABRM`）后进场承担精准补刀。

### Step 3：排序贪心虚拟血量分配 $O(N \cdot K)$（零引擎调用）
1. 仅遍历 `SpatialGrid` 中与 `[Coord ± MaxQueryRadius]` 相交的桶内敌军；
2. 依次通过纯数据硬门控：**空地层（`CanAA` / `CanAG`）** → **双边界射程 `[MinRangeSq, EffMaxRangeSq]`**（内缩 `RangeMargin = 80` leptons 防追击脱阵） → **`DamageMatrixCache`（`Verses > 0.001 && PassiveAcquire`）**；
3. 兰彻斯特防溢出评分公式：
   $$\text{ShotDmg} = \text{BaseVolleyDmg} \times \text{CachedVerses}, \qquad \text{EffDPS} = \text{ShotDmg} \times \frac{30}{\text{EffectiveROF}}$$
   $$\text{Score}(u \to e) = \frac{\text{EffDPS} \times \text{TargetValue}[e]}{\max(\text{AllocHP}[e],\ \text{ShotDmg})} \times \text{EffFactor}(u, e) \times \text{TurnFactor}(u, e)$$
   - **防溢出惩罚 `EffFactor`**：对 Tier 1 / 2 且 `ShotDmg > AllocHP` 时乘以 $(\text{AllocHP} / \text{ShotDmg})^{0.75}$，彻底根治重火力抢残血小兵；对 Tier 0 强制为 `1.0`；
   - **转向成本 `TurnFactor`**：无炮塔且非 `OmniFire` 单位按当前 `PrimaryFacing` 与目标方位夹角折减 `0.78 ~ 1.0`；
   - **Fallback 兜底**：若射程内全员已被标为 `AlreadyLethal`，自动切入 Fallback 评分（按 `EffDPS * TargetValue / (RealRawHp + 50)`）继续输出不停火；
   - **迟滞与装填期预瞄**：
     - 切往 Tier 0 或从人质切向真敌人：**零冷却、零迟滞瞬间转火**；
     - 常规切靶需满足 `RetargetCooldown = 12` 帧及迟滞倍数（常规 `1.25×`；切向 Tier 2 需 `1.40×`；从 Tier 2 升切回 Tier 1 仅需 `1.10×`；无炮塔单位已装填就绪 `RearmLeft == 0` 时额外 `+0.15` 防临射犹豫）。

### Step 4：单目标复核与双轨静默下发
- 仅当 `chosenIdx != curEnemyIdx` 且未达本周期 `MaxOrdersPerFrame = 20` 限流时，对唯一中选目标执行**一次** `SelectWeapon` + `GetFireError` 安全复核，通过后调用 `OrderDispatcher::AssignTargetSilent`（`SetTarget` + `ShouldLoseTargetNow = 1` + `TargetingTimer.Start(12)`）；
- 若目标为**铁幕 / 无敌壳**且无合法替代目标（或本周期限流未切出），调用 `OrderDispatcher::CeaseFireSilent` 强制停火；
- 最终将 `committedDmg` 实时扣减至目标 `AllocHP`（若降至 `<= 0` 且 `Tier >= 1`，置位 `AlreadyLethal`）。

---

## 四、日志与 A/B 观测体系升级

为支持同图等量 A/B 对照测试，Step 3 同步升级了日志与 F9 快照能力：
- **跨局追加留存（`src/bridge/logger.cpp`）**：`SmartFireControl.log` 改为追加模式（超过 `8 MB` 自动轮转清空），连续跑多把（如第 1 把 `关闭` 原版 vs 第 2 把 `全军自动`）全部保留在单份日志中，一次 `collect-log` 即可拉取完整对照数据。
- **全图 100% 战损汇总（`src/hooks/probe_hooks.cpp`）**：
  - F9 详细打印上限由 `64` 放宽至 `160` 单位；
  - 新增 `[BATTLEFIELD] Player(Units=... HP=... Cost=...) vs Enemy(Units=... HP=... Cost=...)` 双方全量战损统计；
  - 新增 `[SOLVER]` 缓存与性能指标：`DmgCache(E=条目数 H=命中 M=未命中 命中率%)` 与 `Profiles=已建档兵种数`。

---

## 五、Step 3 验收要点（等量 A/B 实测对照）

1. **战损与胜率**：同等规模混编对撞下，对比 `F8=关闭`（原版）与 `F8=全军自动`（Step 3）的 `[BATTLEFIELD]` 剩余单位数、剩余总血量与剩余总造价。
2. **分工质量**：检查日志中重火力（`PROME` / `ABRM` / `TTNK`）是否稳定优先攻击敌方重甲与高价值单位，步兵（`E2`）是否自动承担反步兵与残血补刀。
3. **蓄能与人质边界**：验证 `PROME` 从 `stg=0` 蓄能起即瞄准高血重甲且 `GattlingValue > 0` 锁死不断；验证有心控源时优先斩首 `MIND`、无其他敌人时对人质（含无武装人质）按低权重正常处理不停火。
4. **性能与缓存命中率**：中等规模（`100+` 单位）混战下单次求解保持 `< 0.15 ms`，`DamageMatrixCache` 稳态命中率 `> 98%`，零崩溃 `exit code 0`。
