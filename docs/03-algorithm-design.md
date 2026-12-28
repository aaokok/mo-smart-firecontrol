# 03. 智能交火算法详细设计（V1 源码核验修订版）

针对《心灵终结 3.3.6》（**仅 `YR 1.001 + Ares 3.0`，不使用 Phobos 引擎**）的“**238 护甲 × 734 弹头 × 253 最小射程武器 × 大量隐藏机制**”与“**100v100 单次求解 < 0.3 ms（稳态 ~0.11–0.19 ms）**”双重约束，本算法采用**“四层降维 + 语义前置 + 真实在飞账本 + 排序贪心虚拟血量分配”**模型。

> *（本文档已同步 [06-source-verification-notes.md](06-source-verification-notes.md) 与 [07-solver-v2-implementation-and-milestones.md](07-solver-v2-implementation-and-milestones.md) 的源码级核验与 V2 实机修补：采用 `BulletClass::Array` 真实在飞账本、纯只读 ROF、显式铁幕/99× 冻结壳过滤、双轨静默移动开火、统一 `NoAmmoWeapon`/`AirburstWeapon` 路由与不强制停火心控人质的低权重兜底策略。）*

---

## 一、算法全流程总览（单次调度周期）

```text
[Step 0] 实体快照、空间入桶与在飞弹丸账本 O(U_all + B)
         ├─ 单趟扫描 TechnoClass::Array 写入紧凑 POD 快照 (FriendSnap / EnemySnap)
         │  └─ 仅校验隐形与反隐传感器（CloakState::Cloaked && !Sensors_InclHouse，遵循 YR/MO 原版不对迷雾/黑幕门禁）
         ├─ 活跃敌军头插进 4 KB L1 静态链表网格（32×32，每格 8×8 Cell，cell >> 3 零除法）
         └─ 线性扫描 BulletClass::Array (0xA8ED40, 通常 50~250 发, < 10 μs)
            └─ 按 Bullet->Target 查 DamageMatrixCache 累加真实在飞伤害 IncomingRawDmg[e]

[Step 1] 敌方语义预处理 O(M)   <-- 所有 MO 复杂机制集中在此消化！
         ├─ 硬跳过无敌目标：显式检查 e->IsIronCurtained()（补防原版仅对 AI 拦截铁幕）与 ArmorMult >= 5.0（西格弗里德 99x 冻结壳）
         ├─ 实时威胁降权：若敌军已 EMP 瘫痪、Deactivated、DisableWeapons、DriverKilled 或 FirepowerMult <= 0，即时威胁 LiveThreat = 0
         ├─ 心控溯源重定向：人质 -> MindControlledBy 施法者悬赏升档 (Tier 0) + 人质降为 Tier 2 低权重兜底（有/无武装均不强制停火）
         ├─ 子机溯源重定向：SpawnOwner 在射程内时子机降档、母体加权
         ├─ 自爆单位动态升档：中远距离提为 Tier 0 绝杀；贴脸时触发防引爆策略
         ├─ 确定目标档位 Tier (0=绝杀 / 1=常规 / 2=抑制)、SafetyFactor、AlreadyLethal 标记
         └─ 在“原始等效血量空间”初始化 AllocHP_0[e] = EffectiveRawHP[e] * SafetyFactor[Tier_e]

[Step 2] 我方射手过滤、武器预解析与专精排序 O(N log N)
         ├─ 剔除 OptOutAuto（维修 / Suicide / 纯机制全图 AreaFire / 无武器）、手动冷却中单位（点射 60f / 停止 45f / 部署 10f / Ctrl+强攻无限让权）
         ├─ 剔除受控/不可开火单位（EMP / Deactivated / DisableWeaponTimer / DriverKilled）
         ├─ 移动开火与路径保护：OpportunityFire=yes && !DeployToFire 单位允许在移动/AttackMove 中走轨 1 静默换靶；跳过非移动开火单位赶路、规划队列 (PlanningPathIdx != -1) 及矿车
         ├─ 负火力紧急熔断：若 u->FirepowerMult <= 0（中压制兵/折跃节点 -0.5x 或浣熊 0x），直接静默 CeaseFireSilent (SetTarget(nullptr)) 停火而不刹停移动并剔除！
         ├─ 蓄力强锁定过滤：IsChargeGattling && GattlingValue > 0 且当前目标有效/在射程内，直接锁死不换靶
         ├─ 预解析当前有效对地/对空武器（复用 100% 纯函数 SelectWeapon；蓄力 0/1 伤单位映射至 PayloadWeapon）
         ├─ 纯只读计算 EffectiveROF（严禁调用会推进 RNG 的原生 GetROF！）
         └─ 按 [特种控制/破甲通道] -> [高单发/强专精] -> [低单发/速射补刀] 对索引数组排序

[Step 3] 排序贪心虚拟血量分配 O(N · K)   <-- 稳态零引擎函数调用！
         ├─ 仅遍历 [MinRange, MaxRange - RangeMargin] 覆盖的网格桶内 K 个候选敌军（通常 K = 3~15）
         ├─ 位掩码硬门控过滤（双边界射程 / 空地潜艇层 / 铁幕与 99x 冻结壳 / 隐形 / 0% 免疫 / Ares PassiveAcquire）
         ├─ 跳过 Tier >= 1 且 AllocHP <= 0 的 AlreadyLethal 目标（全员均必死时走兜底回退分支）
         ├─ 按武器所属 4 大通道打分（常规直伤 / EMP与破甲减益 / 心控 / 时空）
         ├─ Two-Stage AOE 精算：仅对直伤分 Top-5 候选展开统一量纲的溅射加分与友军误伤扣分
         ├─ 应用迟滞门槛与炮塔转向成本，防止抽搐切靶
         └─ 选定 e* 后立即扣减 AllocHP[e*] -= ShotDmg（或置位 PendingControlMask）

[Step 4] 双轨差分安全发令 O(Δ)
         ├─ 轨 1（主力静默直写靶）：直接调用 SetTarget(e*) + ShouldLoseTargetNow = true（零刹停、零闪烁、不丢 AttackMove/Shift 路径）
         └─ 轨 2（特殊通道）：仅空军等需切 Mission 的单位校验 OutList.Count < 110 后压入 EventClass::OutList（<= 20 条/帧）
```

---

## 二、核心数学模型：兰彻斯特法则 + 真实在飞账本虚拟血量

### 2.1 原始等效血量空间与分档 `AllocHP`（已切换至 `BulletClass::Array` 真实账本）
> **等效血量的单位**　令 $A$ 为国家分类护甲乘个体护甲，$S$ 为拥有 STRONGER 时的 VeteranArmor（否则为 1）。以 $A S$ 同时缩放当前 HP 和逐发离散扣血值，保留原有分配与排序所用的量纲。实战通过 `GetArmorMultiplier(type)` 区分步兵、载具、飞机、建筑和防御建筑。步兵包括火箭飞行兵。该路径不再乘通用难度护甲。真实规则离线波次在启用国家倍率时读取国家 0 的同类配置。
>
> [单发计算](../src/solver/hit_damage.h)只处理普通正伤害。发射值先截断武器伤害与所属方、个体火力的乘积。仅在拥有 FIREPOWER 能力时再乘 VeteranCombat 并截断。驻军、碉堡、敞篷条件依次独立截断。记 $L(d,e,r)$ 为面板伤害 $d$ 在距离 $r$ 对目标 $e$ 的截血前请求值。卧倒先乘 ProneDamage 并截断保底 1，接着按 $A$、$S$ 分两次除法分别截断，最后保底 1。免疫则返回 0。距离衰减后先截断，再乘双精度 Verses 并截断，受 MaxDamage 限制。普通目标此时可以为零。不可 C4 建筑另有保底。启用相对伤害时，在护甲之后按类别替换基值。负比例取当前 HP，正比例取最大 HP。阵营与空爆高度决定能否受伤。详见[命中条件](24-p0-ares-damage.md)及[衰减精度](25-p1-engine-math.md)。

1. **真实总等效血量与在飞伤害累计**（Step 0 扫描 `BulletClass::Array`）：
   $$\text{RealRawHP}[e] = e\text{->Health} \times \text{EffectiveArmorMult}_e$$
   $$\text{IncomingRawDmg}[e] = A_e S_e \sum_{b \to e} L\big((b.\mathrm{Health}\times b.\mathrm{DamageMultiplier})\gg 8,e,0\big)\, p_b$$
   这里列出普通弹体直击项，$p_b$ 为散布和移动折扣。在途弹不再计射手火力。溅射另按当前三维坐标计入邻近目标，分裂母弹按子弹的预期指向计算，生成后改用实际子弹。未来爆点和护甲变化仍有不确定性。
   $$\text{EstRawHP}[e] = \max\!\left(0,\ \text{RealRawHP}[e] - \text{IncomingRawDmg}[e]\right)$$
   *注：`BulletClass::Health (+0x6C)` 在开火生成时已由引擎乘入射手 `FirepowerMultiplier`、阵营倍率与老兵火力加成，无需重复乘算；瞬发激光/机枪/无弹道伤害在开火同帧即已从 `e->Health` 扣除，也不会被重复计入 `BulletClass::Array`。**严禁过滤 `b->Owner == nullptr` 的在飞弹丸**——发射者阵亡后的孤儿炮弹仍会精准结算伤害（已在 `test.map` 实测 `TARCHIA -> SHADOW` 零误差验证）。*
2. **分档基线等效血量 `BaseRawHP[e]`**：
   $$\text{BaseRawHP}[e] = \begin{cases} \max\!\left(\text{EstRawHP}[e],\ \text{RealRawHP}[e] \times \text{Tier0MinRealHpRatio}\right) & \text{Tier}_e = 0 \text{（绝杀级：不轻信慢速在飞导弹，默认比例 } 0.85\text{）} \\ \text{EstRawHP}[e] & \text{Tier}_e \in \{1, 2\} \end{cases}$$
3. **初始待分配血量与 `AlreadyLethal` 跳过语义**：
   - 若 $\text{Tier}_e \ge 1$ 且 $\text{EstRawHP}[e] \le 0$（说明已有足够在飞弹丸能斩杀该常规目标）：**直接标为 `AlreadyLethal`**，主循环跳过，避免强行钳制为 `1` 血后算出超高分吸引全军鞭尸；
   - 否则：
     $$\text{AllocHP}_0[e] = \text{BaseRawHP}[e] \times \text{SafetyFactor}[\text{Tier}_e]$$
   - 若某射手射程内所有合法目标均为 `AlreadyLethal` 或 `AllocHP <= 0`，进入 **Fallback 回退分支**：优先集火其中 `RealRawHP` 最高或 `TargetValue` 最高的敌军，确保不停火浪费输出。

### 2.2 极简统一目标价值 `TargetValue[e]`
$$\text{TargetValue}[e] = \left(\text{Cost}_e \times w_{\text{cost}} + \text{LiveThreat}_e \times w_{\text{dps}}\right) \times \text{RoleMult}_e \times \text{OverrideBoost}_e$$
- **`LiveThreat[e]`**：敌军当前有效输出威胁；若敌军处于 **EMP 瘫痪**、`Deactivated`、**`DisableWeapons` 缴械**（`AresTechnoExt + 0x50`）、`DriverKilled`（`+0x9C`）、`FirepowerMult <= 0` 或无武装，**直接置 `0`**，自动降低已瘫痪目标的即时仇恨，避免全军围殴废铁而漏掉旁边满火力敌人。
- **`RoleMult[e]`**：无武装普通建筑（电厂/兵营/矿场等）乘以 `BuildingThreatDiscount`（默认 `0.35`）；心控施法者/英雄/自爆单位由 Step 1 提升权重。

### 2.3 常规直伤通道评分公式
对于射手 $u$ 与通过硬门控的候选敌人 $e$（使用 Step 2 预解析的武器，蓄力单位取 `PayloadWeapon`）：

$$\text{ShotDmg}(u \to e) = A_e S_e \times \text{Rounds} \times L(\text{Launch}(u),e,0) \times p_{u,e}$$
$$\text{EffDPS}(u \to e) = \frac{30 \times \text{ShotDmg}(u \to e)}{\max(\text{EffectiveROF}_u,\ 1)}$$
$$\text{BaseScore}(u \to e) = \frac{\text{EffDPS}(u \to e) \times \text{TargetValue}[e]}{\max\!\left(\text{AllocHP}[e],\ \text{ShotDmg}(u \to e)\right)} \times \text{EffFactor}(u, e) \times \text{TurnFactor}(u, e)$$
$$\text{Score}(u \to e) = \text{BaseScore}(u \to e) + \text{SplashScore}(u, e)$$

上式适用于每发伤害相同的普通武器。按当前 HP 扣血的负比例连发会逐发更新剩余 HP，再累加各发损失。
- `Rounds` 按 `Burst - CurrentBurstIndex` 计算短连发的剩余发数，长间隔连发仍只看下一发。$p_{u,e}$ 包括散布折扣。分裂母弹还要乘以瞄准原目标的预期子弹数，其他子弹另计，见[分配实测](22-volley-forecast.md)。`EffFirepowerMult` 用于展示倍率，实际发射值逐阶段计算。
- $\text{EffectiveROF}_u = \text{Weapon->ROF} \times \text{House->ROFBias} \times \text{VetROF}_u \times \text{AttachEffectROFMult}_u$（**纯只读计算，严禁调用原版 `GetROF`**）。

各项细则：
1. **防溢出效率因子 `EffFactor(u, e)`**：
   - **Tier 1 / 2**：$\text{EffFactor} = \min\!\left(1.0,\ \frac{\text{AllocHP}[e]}{\text{ShotDmg}(u \to e)}\right)^{\alpha}\ (\alpha \approx 0.7)$；
   - **Tier 0（绝杀级）**：**关闭溢出惩罚**（强制 `EffFactor = 1.0`），允许高单发重炮“浪费”伤害换取瞬间蒸发。
2. **炮塔转向成本 `TurnFactor(u, e)`**：
   - 无炮塔（需车体转向）或慢炮塔单位根据 `PrimaryFacing` 夹角给予 `0.75 ~ 1.0` 折减；`OmniFire=yes`（MO 中 177 种单位）无转向惩罚。
3. **统一量纲的 Two-Stage AOE 溅射分 `SplashScore(u, e)`**（正溅射半径或已识别的分裂载荷。每组精算前 5 名，另检查当前目标）：
   - 以目标位置为中心，在邻近网格中按引擎查表开方的等价整数距离判定半径，再对空中的 Aircraft 折半计算衰减。分裂弹在 5 格内另计子弹指向各候选的概率。在途弹用当前坐标重新计算，跳过已记账的中心目标。对尚未发射的溅射继续用原有的 0.85 折扣。
     - 溅射到其他敌军 $j$：`+ EffDPS_splash(u -> j) * TargetValue[j] / max(AllocHP[j], ShotDmg_splash)`，选中后同步扣减周边敌军的 `AllocHP[j]`；
     - 溅射到我方友军 $f$（且弹头可伤友军）：`- FriendlyFirePenaltyScale * EffDPS_splash(u -> f) * TargetValue[f] / max(RealRawHP[f], ShotDmg_splash)`（默认惩罚倍率 `1.35`），防止核爆/重炮/辐射炸死自家前排。

---

## 三、射手排序策略（决定贪心分配上限）

在进入 Step 3 前，仅对索引数组按**专精优先 + 高单发载荷优先**排序：

1. **优先级 1：特种控制与破甲通道**（心控、EMP、破甲叠层、缴械、时空）—— 先抢占满血高价值核心目标并置位 `PendingControlMask`，防止多台特种单位撞车。
2. **优先级 2：高单发 / 强克制专精单位**（坦歼、磁轨炮、狙击、重炮、蓄力高爆如乳齿象/等离子/塔奇亚，按 `PayloadWeapon` 单发伤害降序）—— 优先锁定厚血且克制最优目标，把高额伤害打满。
3. **优先级 3：低单发 / 高射速 / 万金油单位**（机枪、加特林、轻坦、常规步兵）—— 最后进场，天然承担**精准补刀手**职责，收割前面留下的 5%~15% 残血目标。

---

## 四、MO 复杂机制专题解法

### 4.1 四大独立武器效用通道（已合并破甲叠层，不膨胀）

| 通道 | 自动识别条件 | 专属评分与防撞车逻辑 |
| :--- | :--- | :--- |
| **1. 常规直伤 / 溅射** | 默认（`PayloadDmg > 0`） | 兰彻斯特 + 真实在飞账本 `AllocHP` 防溢出 + Top-5 统一量纲 AOE 精算 |
| **2. EMP / 破甲 / 缴械控制** | `EMP.Duration > 0`、`DisableWeapons.Duration > 0`、强负面 `AttachEffect`（如 `ArmorMult < 0.85` 破甲或 `FirepowerMult <= 0` 缴械），含全段 `Damage=0` 的冰冻直升机 `[CRYO]` | 边际收益递减：优先打**满血/高价值/高 `LiveThreat` 且对应 `PendingControlMask` 位未置位**的目标；已被控且剩余时间充足或已叠满破甲时大幅降分，自动分散控制多目标 |
| **3. 心灵控制** | `MindControl=yes` | 复用 Ares `CaptureManager::CanCapture` / `ImmuneToPsionics=yes` 过滤；**反转血量偏好**——优先控**满血高造价/高 `LiveThreat`**目标，置位 `PendingControlMask::MC` 防撞车 |
| **4. 时空抹除** | `Temporal=yes` | 首束按 `Temporal.HealthFactor` 和 HP 比例逐步向零舍入，有光束时直接读 `WarpRemaining`。单束速度用武器基础伤害，`Verses` 只用于选敌资格。保留原协同集火加分 |

### 4.2 心控人质溯源重定向（防止“误杀自家被控单位”）
利用引擎原生指针 `e->MindControlledBy (+0x2C0)` 与 `CaptureManager` 的 `OriginalOwner`，在 Step 1（$O(M)$）集中消化：
1. **识别人质**：敌人 `e` 满足 `e->MindControlledBy != nullptr` 且 `OriginalOwner == CurrentPlayer`。
2. **悬赏施法者**：顺指针找到 `c = e->MindControlledBy`；若 `c` 可见且可攻击，将 `1.5 × (人质价值 + 威胁)` 叠加至 `TargetValue[c]`，并将 `c` 提为 **Tier 0 绝杀目标**。
3. **保护人质与低权重兜底（绝不强制停火）**：
   - 将人质 `e`（无论有武装还是无武装）统一降为 **Tier 2 低权重兜底**（有武装 `RoleMult = 0.06`、无武装 `RoleMult = 0.025`），**绝不对人质执行强制停火**；
   - 只要射程内存在施法者 `c` 或其他正常敌军，火力会自动完全避开人质并优先斩首 `c`；
   - 若施法者 `c` 不在射程内且周边无其他合法目标，我方单位仍可正常对人质开火自卫/清障，绝不出现“追不上心控源却干站着挨打”的死锁；
   - 在 Step 4 接入通道 2（EMP / 缴械 / 减速）后，优先用非致命控制压制高威胁人质止损。

### 4.3 三档目标分级与“关键目标保险溢出”

| 档位 | 判定来源（自动规则 + 轻量覆盖表） | `SafetyFactor` | 血量基线 | 溢出惩罚 | 切靶迟滞 |
| :--- | :--- | :---: | :---: | :---: | :---: |
| **Tier 0（绝杀级）** | 控着我方人质的心控者、逼近中的自爆单位、近身工程师/间谍/劫持者、敌方英雄、覆盖表标记高危单位 | **`1.5 ~ 1.8`** | `max(EstRawHP, 0.85 * RealRawHP)` | **关闭** | **关闭（瞬间转火）** |
| **Tier 1（常规级）** | 普通战斗单位与防御建筑 | **`1.05 ~ 1.15`** | `EstRawHP`（`<=0` 跳过） | **开启** | **+25%** |
| **Tier 2（抑制级）** | 可解救的我方心控人质、母舰在射程内的免费子机（`SpawnOwner` 判定）、城墙/普通建筑 | `1.0` | `EstRawHP`（`<=0` 跳过） | 开启 | +40% |

### 4.4 遭遇战隐藏机制 7 条硬性防护规则（详见 [05-mo-hidden-mechanics-catalog.md](05-mo-hidden-mechanics-catalog.md) 与 [06-source-verification-notes.md](06-source-verification-notes.md)）

1. **零截断遵守 Ares `PassiveAcquire` 与 `1%/2%` 魔法值门禁**：通过 `DamageMatrixCache`（首选直读 Ares 3.0 `WarheadTypeClass + 0x1CC -> +0x24` `VersesData`，兜底 `GetTotalDamage(min(100, MaxDamage/4), ...)`）读取 `EffectiveVerses` 与 `CanPassiveAcquire`，兜底推算时在快照标记 `fallback`；非玩家强制攻击模式下仅对 `CanPassiveAcquire == true` 自动索敌（保护 `[RIOT]`、`[GACPIL]`、`[MORALES]`、`[BLZZ]`、`[THOR]`、`[BANE]`、`[STING]`、`[HARV]`、`[FAMMIN]`、`[VIRUS]` 等原版行为）。
2. **蓄力/叠层单位载荷映射 + 强目标锁（`PayloadWeapon` + `Gattling Lock`）**：
   - `IsGattling=yes && RateDown >= 100` 的单位（`[CRYO]`、`[PROME]`、`[FAAVAL]`、`[TARCHIA]`、`[MTNK]`），建档须扫描 **`0 .. 2*WeaponStages - 1`** 全槽位（实测 `PROME` 载荷在 `W[2]`、`TARCHIA` 载荷在 `W[4]`），评分/排序使用峰值 `PayloadWeapon`（防 0 伤/1 伤 1 阶段算崩）；蓄力/装填期 `GetFireError == REARM (3)` 属正常态不可过滤；
   - 一旦 `GattlingValue > 0` 且当前目标存活、未无敌且仍在射程内，**直接锁死当前目标**，杜绝蓄力清零。
3. **`AttachEffect` 极端乘数熔断与铁幕显式跳过**：
   - **己方负火力主动停火熔断**：`u->FirepowerMultiplier (+0x160) <= 0`（压制兵/折跃节点 `-0.5x` 治疗反转，实测曾令敌方 `SUPR` 反涨 +33 HP；或浣熊 `0x` 缴械）→ 仅跳过分配不够，**当 `u->Target` 为敌方时必须主动调用静默 `CeaseFireSilent` (`SetTarget(nullptr)`) 停火**（不发 `EventType::STOP`，绝不刹停撤退单位）；
   - **敌方铁幕/力场/极端减伤硬跳过**：**显式跳过 `e->IsIronCurtained()`**（补防原版仅对 AI 拦截铁幕）与 `e->ArmorMultiplier (+0x158) >= 5.0`（西格弗里德 `99x` 冻结保护壳）；
   - **敌方破甲自然提权**：通过 `RealRawHP = Health * EffectiveArmorMult` 自动放大破甲目标（冰冻 `0.05x`、氧化者 `0.75x`、同步浪人 `0.8x`）的集火分，且不重复计分。
4. **253 种 `MinimumRange` 双边界硬门控**：严格校验 `MinRangeSq <= DistSq <= (MaxRange - RangeMargin)^2`，防止重炮/乳齿象/塔奇亚/等离子塔对盲区贴脸敌人“虚假扣血却开不了火”，同时用 `RangeMargin` 防止常规单位边缘追击脱阵。
5. **假主武器兼容、0 伤控制单位识别、子机航母代理与特殊机制自动豁免（`OptOutAuto`）**：
   - **全槽位建档兼容“假主武器 + 真副武器”**：实测 `[SENT]`（`Primary=SentinelFake`, `Secondary=SentinelAA`）、`[AERO2]`（`Primary=AeroblazeFake`, `Secondary=AeroblazeSniper`）与 `[COYO]`（`Primary=OxidizerFake`, `Secondary=OxidizerTarget`）主武器为 `Damage=0` 占位，建档必须遍历全部武器槽（`0..1` 或 `0..2*WeaponStages-1`），绝不可仅凭 `W[0]->Damage == 0` 误判豁免；
   - **纯 0 伤控制/破甲单位入 Channel C**：实测 `[COYO]` 与 `[CRYO]` 所有武器槽 `Damage == 0`，却靠非 `DummyWH` 弹头的 `AttachEffect`/`EMP` 叠出 `0.42x`/`0.25x`/`0.05x` 极端破甲；建档时须将此类具备非空控制/减益弹头与有效 `Verses > 0` 的单位纳入控制频道（Channel C），而非误判为 `OptOutAuto`；
   - **子机航母代理评分**：实测 `[VCARR]` 本体武器仅 `Dmg=1`（`VentrexLauncher`），真伤害在 `Spawns=[VENTREX]`；算法不直接对 `SpawnOwner != nullptr` 的子机发令，而是对航母发令并用 `pType->Spawns` 的武器做代理评分；
   - **自动豁免（`OptOutAuto`）**：对全槽位均满足 `Damage < 0`（维修/治疗）、`Suicide=yes`（自爆卡车/自爆蜘蛛/装自爆蜘蛛的多功能车）、纯机制全图 `AreaFire`/`Damage=0` 单位（如部署虎鲸 `[FAORCI]`）及 `OpenTopped` 空车默认不自动接管；对 `[LIBRA]` 等单位过滤非攻击型自保副武器（如 `Range=1` 的 `AntiGravity` 护盾）。
6. **统一走纯净原生 `SelectWeapon` / `GetFireError` 覆盖动态切枪（严禁粗暴 `Ammo == 0` 一刀切）**：在 Step 2 复用 100% 纯只读的 Ares Hooked `TechnoClass::SelectWeapon` (`0x6F3330`) 与 `GetFireError` (`0x6FC0B0`)，零手写分支自动兼容 `NoAmmoWeapon=1`（实测 `[ABRM]` `Ammo=0/1` 自动切 `AbramsLaser`、`[HTNK]` `Ammo=0/3` 自动切 `Super120mm`）、`InitialAmmo=0`（实测 `[CHRTNK]` 未装填前 `GetFireError == ILLEGAL (1)`）、`Gunner=yes`（多功能车 20 种载员）、`DisableWeapons` 与老兵武器替换。绝不手写 `if (pType->Ammo > 0 && pUnit->Ammo == 0) skip;`，唯一权威的空弹/不可开火门禁为 `GetFireError == AMMO (6) / ILLEGAL (1)`（或需返航装弹的 `ManualReload` 战机）；且超时空单位处于持续抹除中（`TemporalImUsing->Target != nullptr`）须硬锁定不切靶。
7. **双轨移动开火与路径 / 强攻友军门禁**：`OpportunityFire=yes && !DeployToFire` 单位在移动（`Destination != nullptr`）或 `AttackMove` 推进中走轨 1 静默 `SetTarget` + `ShouldLoseTargetNow=true` 实现零刹停移动开火；仅跳过移动中的非移动开火单位、持有规划路径（`PlanningPathIdx != -1`）、采矿中的单位，以及**当前 `Target` 指向友军/同盟/中立单位或地面 `CellClass`**（玩家 `Ctrl+点击` 强攻拆桥/打自己人）的单位，杜绝刹停、清空路径或违背玩家强攻意图。

---

## 五、核心数据结构与可调参数规格表

### 5.1 静态能力画像 `UnitProfileCache`（按 `TechnoTypeClass*` 懒缓存）
| 字段 | 类型 | 说明 |
| :--- | :---: | :--- |
| `IsChargeGattling` | `bool` | `IsGattling=yes && RateDown >= 100` 标志 |
| `PayloadWeaponIdx` | `int8_t` | 蓄力类单位的峰值载荷武器索引（扫描 `0..2*WeaponStages-1`，`-1` 表示按正常路径） |
| `SpawnPayloadType` | `TechnoTypeClass*` | 子机航母（`Spawns != nullptr`，如 `VCARR -> VENTREX`）的代理输出子机类型 |
| `ChannelMask` | `uint8_t` | 位掩码：`Direct` / `Control_Debuff` / `MindControl` / `Temporal`（全武器槽聚合） |
| `OptOutAuto` | `bool` | 自动豁免不接管标志（全槽位无有效常规/特种输出、维修、`Suicide`、全图机制波） |
| `MinRangeLeptons` / `MaxRangeLeptons` | `int32_t` | 原生 `Lepton` 整型射程边界（取全有效武器槽/子机包络，`1 Cell = 256 Leptons`） |
| `IsSelfRootOnFire` | `bool` | 开火后自定身标记（如 `[ROADR]`，供 V3 风筝豁免） |

### 5.2 每周期快照字段（`FriendSnap` / `EnemySnap`，静态数组零堆分配）
| 字段 | 归属 | 说明 |
| :--- | :---: | :--- |
| `EffFirepowerMult` / `EffArmorMult` | 己方 / 敌方 | 综合原生写回的 `AttachEffect` 乘数 + 阵营/老兵倍率 |
| `GattlingLocked` | 己方 | 蓄力强锁定标志 |
| `WeaponGround` / `WeaponAir` | 己方 | Step 2 预解析当前有效对地/对空武器（含 `PayloadWeapon` 映射） |
| `EffectiveROF` | 己方 | 纯只读公式计算的期望装填间隔（含 Ares `+0x154 -> +0x78` ROF 倍率，不调 `GetROF`） |
| `RealRawHP` / `IncomingRawDmg` / `AllocHP` | 敌方 | 真实等效血量、来自 `BulletClass::Array` 的在飞伤害累计与当前剩余虚拟血量 |
| `LiveThreat` | 敌方 | 实时输出威胁（EMP/`Deactivated`/`DisableWeapons`/`DriverKilled`/负火力下归 `0`） |
| `PendingControlMask` | 敌方 | 统一防撞车位掩码（`Bit0=EMP, Bit1=破甲, Bit2=缴械, Bit3=心控`） |
| `LayerMask` / `Flags` | 敌方 | 空/地/潜艇/地下/建筑/铁幕/可见性/`AlreadyLethal` 快速位掩码 |

### 5.3 外部可调超参数（`smart_fire_overrides.ini` `[Global]`）
| 参数名 | 默认值 | 说明 |
| :--- | :---: | :--- |
| `SolveIntervalFrames` | `4` | 调度周期（30 FPS 下 7.5 Hz） |
| `MaxOrdersPerFrame` | `20` | 单帧压入 `EventClass::OutList` 的硬上限（且需满足 `OutList.Count < 110`） |
| `RangeMarginLeptons` | `80` (~0.31 格) | 自动选靶有效射程内缩裕量，防追击拉扯与防触发 A* 寻路 |
| `Tier0MinRealHpRatio` | `0.85` | Tier 0 计算 `BaseRawHP` 时保底信任真实血量的比例 |
| `InvulnArmorMultThreshold` | `5.0` | 敌方 `ArmorMult >= 5.0` 视为无敌跳过 |
| `GattlingLockRateDownMin` | `100` | 触发蓄力强锁的 `RateDown` 阈值 |
| `HysteresisTier1` / `HysteresisTier2` | `1.25` / `1.40` | 常规/抑制级切靶得分迟滞倍数 |
| `RetargetCooldownFrames` | `12` | 单单位常规切靶最小间隔（Tier 0 或原目标失效时豁免） |
| `BuildingThreatDiscount` | `0.35` | 无武装普通建筑相对于战斗单位的价值折扣系数 |
| `FriendlyFirePenaltyScale` | `1.35` | AOE 溅射误伤友军的惩罚倍数 |

---

## 六、架构瘦身与明确废弃 / 合并 / 纠偏项

为降低代码复杂度、避免与 Ares 3.0 语义漂移并压低运行时开销，以下 5 项设计明确执行状态：

1. **【合并】废弃手写主/副/`NoAmmoWeapon`/`Gunner`/老兵武器 5 套分支** → 统一收口到 Step 2 调用纯净原生 `TechnoClass::SelectWeapon`（蓄力单位辅以 `PayloadWeapon` 映射）。
2. **【合并】破甲叠层（冰冻/氧化者/同步浪人）并入通道 2（控制减益通道）** → 与 EMP/缴械共用 `PendingControlMask` 位掩码，维持清晰的 4 通道模型，不新增第 5 通道。
3. **【简化】收敛 `TargetValue` 权重公式** → 废弃独立的“残血加权项”与“破甲加权项”（二者已分别由分母 `AllocHP` 与 `EffectiveArmorMult` 自然体现，防止双重计分失真）。
4. **【合并数据结构】用 `4 KB` 侵入式静态链表桶替代 `std::vector` 网格** → `int16_t bucketHead[1024]` + `int16_t enemyNext[MAX_UNITS]` 仅占 `4 KB`（全常驻 L1 Cache，`cell >> 3` 零除法寻址），且与未来 V3 威胁热力图直接共用网格坐标。
5. **【源码核验纠偏（V1 启用轻量扫描）】废弃依赖 `EstimatedHealth (+0x70)`，改为 V1 直接轻量扫描 `BulletClass::Array (0xA8ED40)`** → 因 `ra2-decomp` 证实 `BulletClass` 与 `ReceiveDamage` 从不维护 `EstimatedHealth` 且原版 `Estimate_Damage` 存在 `ArmorBias` 错位 Bug，改为在 Step 0 线性读取在飞弹丸的 `Target`/`Health`/`WH` 累加 `IncomingRawDmg`（不做复杂抛物线拟合，耗时仅 `< 10 μs`）；“慢弹落点预测规避微操”仍保留至可选 V3。

---

## 七、性能开销预计与隐性雷区防护

### 7.1 `100v100` 高压大团战逐阶段耗时拆解（全局实体 `600`，在飞弹丸 `~150`，平均候选 `K = 15`，热缓存稳态）

| 阶段 | 复杂度 | 关键操作与缓存特征 | 预计耗时 |
| :--- | :---: | :--- | :---: |
| **Step 0：实体扫描 + 入桶 + 在飞弹丸** | $O(U_{\text{all}} + B)$ (`~600 + 150`) | 遍历 `TechnoClass::Array` 写 POD 快照 + `4 KB` L1 静态链表网格 + 线性扫 `BulletClass::Array` 查 L2 缓存累加 `IncomingRawDmg` | **`25 ~ 45 μs`** |
| **Step 1：敌方语义预处理** | $O(M)$ (`100`) | 顺序扫描连续 `EnemySnap`（L1 全命中）：铁幕/99x 过滤、`AllocHP`、心控溯源、`SpawnOwner`、Tier 分级 | **`3 ~ 6 μs`** |
| **Step 2：我方过滤与排序** | $O(N \log N)$ (`100`) | 移动/`AttackMove` 保护、负火力停火、Gattling 锁、武器预解析、纯只读 ROF、索引排序 | **`5 ~ 10 μs`** |
| **Step 3：核心贪心分配** | $O(N \cdot K)$ (`1,500` 对) | 查 `192 KB` L2 静态哈希缓存（~35–55 ns/对，零引擎函数调用）+ Top-3 AOE 精算（~10–20 μs） | **`60 ~ 105 μs`** |
| **Step 4：差分节流发令** | $O(\Delta)$ (`<= 20` 条) | `OutList` 余量检查、差分比对并构造 `EventClass` 压入 `OutList` | **`10 ~ 20 μs`** |
| **单次求解总计（稳态）** | — | — | **`0.11 ~ 0.19 ms`** |

### 7.2 多规模场景综合预算（以 30 FPS = `33.3 ms/帧` 计）

| 战斗规模 | 调度周期 | 单次峰值耗时 | 均摊每帧 CPU 占比 | 静态内存占用 |
| :--- | :---: | :---: | :---: | :---: |
| 常规遭遇战（`60v60`, `K=8`） | 每 `4` 帧 | **`0.07 ~ 0.11 ms`** | **`~0.07%`** | `~256 KB` |
| 高压大团战（`100v100`, `K=15`） | 每 `4` 帧 | **`0.11 ~ 0.19 ms`** | **`~0.12%`** | `~256 KB` |
| 极限 8 人混战（`250v250`, `K=25`） | 每 `4~6` 帧（超 150 单位分 2 片轮转） | **`0.32 ~ 0.48 ms`**（分片后 `< 0.25 ms`） | **`~0.27%`** | `~256 KB` |

### 7.3 必须守住的 4 条隐性红线
1. **Step 3 内层循环（$O(N \cdot K)$）绝对零引擎/Ares 跨界调用**：坚持 Step 2 预解析 + `DamageMatrixCache` 懒缓存，防止 250v250 跨 Hook 开销飙破 `0.9 ms`。
2. **AOE 溅射采用 Two-Stage Top-5 精算**：杜绝 `CellSpread` 引发 $O(N \cdot K \cdot S)$ 三重循环。
3. **防止下发指令反过来拖慢寻路或塞爆 `OutList`**：严格依赖 `RangeMarginLeptons` + `MaxOrdersPerFrame <= 20` + `OutList.Count < 110` + 移动/`AttackMove` 豁免。
4. **严格零 RNG 副作用**：严禁在任何求解阶段调用 `GetROF`、`GreatestThreat` 或无保护的 AI 阵营 `CanAutoTargetObject`，守住录像与局域网确定性。

---

## 八、实战防抖与未来 V3 微操扩展

1. **装填期预瞄切靶（零 DPS 损失）**
   - 尽量在单位刚开完火进入 `RearmTimer > 0`（冷却装填）时执行切靶指令，炮塔在装填期间完成转向，下一发无缝开火。
   - 若当前目标仍存活且有效，Tier 1 常规切靶必须满足 `Score_new > Score_cur * HysteresisTier1`（默认 `1.25`）且距离上次重分配超过 `RetargetCooldownFrames`（默认 `12` 帧）。
2. **轻量外部覆盖表（`smart_fire_overrides.ini`）**
   - 95% 的单位靠通用规则与 `UnitProfileCache` 自动推导；仅对 ~30~50 个 MO 特色单位配置静态偏置（如 `PriorityBoost`、`ForceTier0WithinCells`、`AvoidCloseKill`、`PreferControl`、`ForceOptOut`）。
3. **V3 战术微操预留接口**
   - 复用同一张 `32×32` 空间网格，顺手叠加敌方火力投影生成**局部威胁热力图（Influence Map）**：
     - **残血后撤**：高价值单位血量低于阈值时向威胁梯度最低的相邻格后退；
     - **射程风筝**：长手单位在 `RearmTimer` 冷却期间微幅后拉保持最大射程（自动跳过 `IsSelfRootOnFire` 如走鹃 `[ROADR]`）；
     - **慢弹规避**：复用 Step 0 已接入的 `BulletClass::Array`，针对高伤慢速抛物线弹丸（重炮/核弹/陨石）增加落点预测，触发小范围散开。
