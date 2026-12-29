# 01. 系统架构与 V2 求解器现行基线

> 本文档为当前 `main` 分支的单一事实源（SSOT），整合了系统架构、V2 算法设计、已闭环里程碑及构建规范。引擎隐藏机制与底层偏移见 [02-mo-mechanics-and-hooks.md](02-mo-mechanics-and-hooks.md)，联机 B3 协议见 [docs/mp-b3-reference/](mp-b3-reference/README.md)。

---

## 一、系统总体分层架构

本插件定位为 **轻量、零堆分配、与 Ares 3.0 零冲突共存的 32 位 x86 C++20 Syringe DLL**，仅面向 **心灵终结 3.3.6（YR 1.001 + Ares 3.0，不含 Phobos 引擎）**。整体设计遵循四条铁律：**最小 Hook 面、只读感知 + 原生发令、玩家操作绝对优先、生产与离线共用同一求解核心**。

| 层级 | 代码目录 | 核心职责与设计约束 |
| :--- | :--- | :--- |
| **Hook 接入层** | `src/hooks/` | 9 个四路零碰撞 Syringe Hook（主循环、热键、人类操作双入口、生命周期复位、HUD、联机 Hook E）；F9 诊断转储独立于 `probe_snapshot_dump.cpp` |
| **引擎桥接与联机层** | `src/bridge/` | Ares 3.0 零 RVA 只读互操作（`ares_interop.*`）、配置与轮转日志、核心规则指纹（`core_rules_signature.h`）、纯数据 B3 协议编解码与在途表（`mp_b3_codec.h`）、联机同步传输（`mp_b3_transport.*`）与独立 HUD（`mp_b3_hud.cpp`） |
| **模式与发令控制层** | `src/control/` | `OFF / SEL / ALL` 状态机与人工操作让权冷却表（`fire_control_state.*`）；双轨发令漏斗（`order_dispatcher.*`：单机静默直写靶 / 联机走 Route B3 `Archive 0x1E`） |
| **V2 智能求解核心** | `src/solver/` | 11 个按阶段解耦的静态工作区模块，与游戏引擎解耦的纯数据管线 `solver_pipeline.h` 同时被生产 DLL 与离线仿真器 `sfc_sim.exe` 编译 |
| **离线仿真与沙盒采集** | `sim/`、`src/bench/` | 独立于 LAN 兼容指纹（`SFC_COMPAT_ID`）之外；`sim/` 按 `arena/`（战斗/移动/调度）与 `tests/`（合成/真实规则/波次机制单测）解耦 |

---

## 二、V2 求解器架构与四阶段算法（`src/solver/`）

### 2.1 模块职责清单

| 模块 | 职责与核心约束 |
| :--- | :--- |
| `solver_context.h` | 超参数、POD 快照结构与静态工作区（`64×64` 空间网格、32 级高地射程 LUT、每射手 2 槽 LOS 记忆表） |
| `damage_matrix_cache.*` | 256 KiB 静态缓存，保留双精度 Verses、索敌标志和兜底标记 |
| `impact_forecast.h`、`live_payload.h` | 按实际分裂参数、剩余连发、候选池和阵营限制估计预留，见[分裂与选点](24-p0-ares-damage.md) |
| `engine_math.h` | 共享爆距、x87 衰减、时空初值和 Ares 合束上限，见[计算与复核](25-p1-engine-math.md) |
| `hit_damage.h`、`live_damage.h` | 实战采集分类护甲、晋升能力、姿态和免疫条件。共用代码逐发结算普通正伤害，详见[实测对照](21-hit-damage.md) |
| `unit_profile_cache.*` | 兵种静态画像缓存：武器链递归扫描（深度 ≤ 4 识别隐藏 EMP / AttachEffect 破甲 / 负火力 / 减速）、独立识别 `Splits` 和普通微伤 `Airburst` 的载荷（`ResolveWeaponPayload`）、逐槽通道分类（`SlotChannel[2]`）与蓄力盖特林识别 |
| `spatial_grid.*` | `8 KB` L1 静态链表 `64×64` 空间网格（覆盖最大 `512×512` 地图） |
| `cease_fire_guard.*` | 1 帧极速停火守卫：负火力反治疗熔断、铁幕 / 99× 冻结壳停火、无限心控过载红线、敞篷载具乘客全链路保护 |
| `battlefield_snapshot.*` | Step 0 & Step 1：单趟友/敌/盟快照、`BulletClass::Array` 真实在飞账本（含孤儿弹丸与散布命中率折算）、24 阵营隐形传感器越界防护、敌方语义分档（Tier 0/1/2）与豁免无武装建筑/母舰子机 |
| `shooter_builder.*` | Step 2：射手门禁（`OptOutAuto` / 手动冷却 / `HardLock`）、四通道路由（Direct / Control / MindControl / Temporal）、`Ammo == 0` / `NoAmmoWeapon` 动态切换、多态容器（`Gunner` / `OpenTopped` / 驻军建筑）与高价值射手排序 |
| `target_scoring.*` | Step 3 Direct：纯数据 3D/高地射程判定、兰彻斯特价值 × 护甲克制评分、Top-1/Top-3 回退、Two-Stage Top-5 AOE 溅射与友军误伤惩罚 |
| `special_channels.*` | Step 3 Special：Channel C（EMP / 破甲 / 负火力 / 减速）、Channel M（心控价值与槽位防冲突）、Channel T（超时空抹除）打分与 `PendingControlMask` 去重 |
| `solver_pipeline.h` | 生产 DLL 与 `sfc_sim` 共享的 Step 3/4 管线：预算制原生 LOS 复核、`REARM`/`BUSY` 穿透 `IsCloseEnough()` 不重复扣重型预算、单调 `staggerSeed` 懒 LOS 破僵分桶 |
| `fire_control_solver.*` | 主控入口、QPC 耗时与 ≥5 ms 尖峰日志、联机 `FrameSendRate` 对齐与 `F9` 只读决策快照导出（`decision_snapshot.h`） |

### 2.2 核心数学模型与关键规则

> **等效血量的单位**　令 $A$ 为国家分类护甲乘个体护甲，$S$ 为拥有 STRONGER 时的 VeteranArmor（否则为 1）。以 $A S$ 同时缩放当前 HP 和逐发离散扣血值，保留原有分配与排序所用的量纲。实战通过 `GetArmorMultiplier(type)` 区分步兵、载具、飞机、建筑和防御建筑。步兵包括火箭飞行兵。该路径不再乘通用难度护甲。真实规则离线波次在启用国家倍率时读取国家 0 的同类配置。
>
> [单发计算](../src/solver/hit_damage.h)只处理普通正伤害。发射值先截断武器伤害与所属方、个体火力的乘积。仅在拥有 FIREPOWER 能力时再乘 VeteranCombat 并截断。驻军、碉堡、敞篷条件依次独立截断。记 $L(d,e,r)$ 为面板伤害 $d$ 在距离 $r$ 对目标 $e$ 的截血前请求值。卧倒先乘 ProneDamage 并截断保底 1，接着按 $A$、$S$ 分两次除法分别截断，最后保底 1。免疫则返回 0。距离衰减后先截断，再乘双精度 Verses 并截断，受 MaxDamage 限制。普通目标此时可以为零。不可 C4 建筑另有保底。启用相对伤害时，在护甲之后按类别替换基值。负比例取当前 HP，正比例取最大 HP。阵营与空爆高度决定能否受伤。详见[命中条件](24-p0-ares-damage.md)及[衰减精度](25-p1-engine-math.md)。

1. **真实在飞账本与虚拟血量（放弃原版 `EstimatedHealth`）**：
   $$\text{EstRawHP}_e = \max(0,\ \text{Health}_e A_e S_e - \text{IncomingRawDmg}_e)$$
   $$\text{IncomingRawDmg}[e] = A_e S_e \sum_{b \to e} L\big((b.\mathrm{Health}\times b.\mathrm{DamageMultiplier})\gg 8,e,0\big)\, p_b$$
   这里列出普通弹体直击项，$p_b$ 为散布和移动折扣。在途弹不再计射手火力。溅射另按当前三维坐标计入邻近目标，分裂母弹按子弹的预期指向计算，生成后改用实际子弹。未来爆点和护甲变化仍有不确定性。
2. **兰彻斯特集火与三档溢出保护**：
   - 按单位价值、实时威胁 DPS 与残血斩杀收益综合评分，并叠加克制倍率（`Verses`）与切靶迟滞惩罚，避免炮塔反复摇摆。
   - **Tier 0**（自爆车/核心高危）与 **Tier 1**（常规主力）按分档保险系数分配 `AllocHP`，既防残血鞭尸，又防关键自爆目标漏杀；**Tier 2**（无武装普通建筑）降权处理。
3. **玩家意图绝对优先**：
   - 走位命令（`Move` / `AttackMove` / `Guard` / `Scatter`）不锁定目标，允许移动开火（`OpportunityFire`）持续生效；
   - 显式集火/停止/部署命令写入带 `MaxAhead` 补偿的冷却窗，玩家手动点射友军或强攻地面则无限让权。
4. **单轮原生探针预算上限（Step 4）**：
   - 每轮最多 **64 次 `EngineOps` 查询**，其中重型 LOS 校验上限 **32 次**（当前目标最多占 12 次）。预算耗尽时不提交未验证新目标，不写入虚假障碍或预留，独立停火守卫不受阻断。

### 2.3 逐发伤害与溅射预留

$$\text{ShotDmg}(u \to e) = A_e S_e \times \text{Rounds} \times L(\text{Launch}(u),e,0) \times p_{u,e}$$
$$\text{EffDPS}(u \to e) = \frac{30 \times \text{ShotDmg}(u \to e)}{\max(\text{EffectiveROF}_u,\ 1)}$$

上式适用于每发伤害相同的普通武器。按当前 HP 扣血的负比例连发会逐发更新剩余 HP，再累加各发损失。
- `Rounds` 按 `Burst - CurrentBurstIndex` 计算短连发的剩余发数，长间隔连发仍只看下一发。$p_{u,e}$ 包括散布折扣。分裂母弹还要乘以瞄准原目标的预期子弹数，其他子弹另计，见[分配实测](22-volley-forecast.md)。`EffFirepowerMult` 用于展示倍率，实际发射值逐阶段计算。

**统一量纲的 Two-Stage AOE 溅射分 `SplashScore(u, e)`**（正溅射半径或已识别的分裂载荷。每组精算前 5 名，另检查当前目标）：
   - 以目标位置为中心，在邻近网格中按引擎查表开方的等价整数距离判定半径，再对空中的 Aircraft 折半计算衰减。分裂弹在 5 格内另计子弹指向各候选的概率。在途弹用当前坐标重新计算，跳过已记账的中心目标。对尚未发射的溅射继续用原有的 0.85 折扣。
     - 溅射到其他敌军 $j$：`+ EffDPS_splash(u -> j) * TargetValue[j] / max(AllocHP[j], ShotDmg_splash)`，选中后同步扣减周边敌军的 `AllocHP[j]`；
     - 溅射到我方友军 $f$（且弹头可伤友军）：`- FriendlyFirePenaltyScale * EffDPS_splash(u -> f) * TargetValue[f] / max(RealRawHP[f], ShotDmg_splash)`（默认惩罚倍率 `1.35`），防止核爆/重炮/辐射炸死自家前排。

**时空抹除**　首束按 `Temporal.HealthFactor` 和 HP 比例逐步向零舍入，有光束时直接读 `WarpRemaining`。单束速度用武器基础伤害，`Verses` 只用于选敌资格。保留原协同集火加分。

### 2.4 索敌与缓存

- **存储结构**　固定开放寻址静态哈希表有 16,384 个 16 字节槽位，共 256 KiB。键为弹头指针和护甲索引，值保留双精度倍率、索敌标志、有效位和兜底标志。逐发结算另见[单发伤害](21-hit-damage.md)。
- **零截断遵守 Ares `PassiveAcquire` 与 `1%/2%` 魔法值门禁**：通过 `DamageMatrixCache`（首选直读 Ares 3.0 `WarheadTypeClass + 0x1CC -> +0x24` `VersesData`，兜底 `GetTotalDamage(min(100, MaxDamage/4), ...)`）读取 `EffectiveVerses` 与 `CanPassiveAcquire`，兜底推算时在快照标记 `fallback`；非玩家强制攻击模式下仅对 `CanPassiveAcquire == true` 自动索敌（保护 `[RIOT]`、`[GACPIL]`、`[MORALES]`、`[BLZZ]`、`[THOR]`、`[BANE]`、`[STING]`、`[HARV]`、`[FAMMIN]`、`[VIRUS]` 等原版行为）。
- **兜底路径（时间戳不匹配或指针异常时）**：调用纯只读的 Ares Hooked `MapClass::GetTotalDamage(probeDmg, pWH, armor, 0)`（其中 `probeDmg = min(100, RulesClass::Instance->MaxDamage / 4)` 且恒为正数，避开 `MaxDamage` 截断与负伤害短路），以反推倍率大于 0.025 估算 `CanPassiveAcquire`。
- 100v100 高压场景的耗时预算与在途弹记账开销见[实测记录](22-volley-forecast.md)。

---

## 三、已闭环演进里程碑摘要

| 阶段 | 已落地并验证的核心事项 |
| :--- | :--- |
| **Step 1–3 (V1)** | 零堆分配静态缓存、`BulletClass::Array` 在飞账本、纯只读 ROF 公式、铁幕/99× 壳显式跳过、心控人质溯源悬赏、双轨静默移动开火、人类指令双入口零误报监听 |
| **Step 4A–4C (V2)** | `src/solver/` 11 模块拆分、`64×64` 空间网格、32 级高地 LUT 与 2 槽 LOS 记忆、多态容器、Two-Stage Top-5 AOE、Channel C/M/T 三特种通道、1 帧 `MIND` 过载红线、敞篷车全链路停火、`AircraftClass`（51 种机场战机）按既定边界维持原版逻辑 |
| **Route B3 与武器路由加固** | 联机发包对齐 `FrameSendRate`、B3 v2 全员（含观战端）能力确认与核心规则摘要、录像/观战/战败屏蔽本地求解、统一 `NoAmmoWeapon`/`AirburstWeapon` 母弹标志路由、消除 `REARM`/`BUSY` LOS 双重计费、单调 `staggerSeed` 破除联机懒 LOS 死桶 |
| **架构治理与解耦** | 拆分 `sim/` 巨型仿真与测试文件至 `sim/arena/` 与 `sim/tests/`；剥离 `probe_snapshot_dump.cpp`、`mp_b3_hud.cpp` 与零引擎依赖的 `mp_b3_codec.h`（新增离线单测 `T28`）；精简 `tools/` 与 `docs/` |

---

## 四、编译规范与离线回归基线

### 4.1 强制编译基线（MSVC x86 C++20）
- 架构严格锁定 **32-bit x86 (`Win32`)**，匹配 `gamemd.exe` / `Ares.dll` / `yrpp-spawner` ABI：
  - `/std:c++20`、`/MT`（静态 CRT）、`/Zp8`（8 字节结构体对齐，不可更改）、`/EHs-c-`（无异常）、`/GR-`（无 RTTI）、`/GS-`、`/guard:cf-`、`/arch:SSE2`、`/W4` 零警告。
  - **显式禁用 LTCG (`/GL`)**，确保 `.syhks00` 节与 `DEFINE_HOOK` 锚点不被链接器裁剪。
- 双版本产物共享同一 `SFC_COMPAT_ID` LAN 兼容指纹（`src/bench/` 与 `sim/` 已从指纹输入中排除）：
  - Debug 版（`SFC_AUTO_EDITION=0`）：`build/release/debug/SmartFireControl.dll`
  - Auto 纯净版（`SFC_AUTO_EDITION=1`）：`build/release/auto/SmartFireControl.dll`

### 4.2 离线回归与 F9 快照回放
- **Level 1 合成回归**（`sim/tests/synthetic_unit_tests.cpp`）：28 项确定性单测（含 `T28_MpB3CodecAndPendingTable` B3 协议编解码与在途表校验）。
- **Level 1B 真实规则回归**（`sim/tests/real_rules_unit_tests.cpp` + `wave_mechanics_tests.cpp`）：11 项真实 MO 3.3.6 规则边界测试 + 波次物理/弹道/护甲/反击单测 + F9 快照导出/回放回环校验。
- **Level 2 真实规则竞技场**（`sim/arena/`）：R1～R7 共 7 场景多随机种子换侧对照（仅作趋势与结构缺陷回归，最终收益以无头原引擎实测为准）。

- [合并前的 P1 实测](25-p1-engine-math.md)包含 30 局历史复算和 11 局新对照。默认规则下五局地面战及一局神盾的单位、战场和伤害日志均保持一致。建筑占格仍可能影响旁伤预测。

F9 当前导出 v6，严格重放仍可读取 v1 至 v5。v6 使用当前爆距、衰减和时空初值。旧快照保留采集时的算术路径，不会补造缺失字段。

| 版本 | 新增记录或语义 |
| --- | --- |
| v2 | 试算和当前模式、求解序号、改靶上限、两组 32 项高差表 |
| v3 | 逐发伤害的护甲、姿态、免疫、弹数、倍率来源和伤害上限 |
| v4 | 剩余连发、分裂参数、飞行器标志和时空系数 |
| v5 | 当前和最大 HP、伤害类别、所属方、相对伤害和空爆门槛 |
| v6 | 按引擎精度计算，保留扩展中的实际时空系数 |

模式关闭时仍可试算全军。试算不发令，默认模拟派发成功，无法代表实际队列、延迟或接收结果。时空预留 `PendingWarp` 与采样输入分离。记录表溢出会标记截断并使导出报错。

常用命令（仓库根目录执行）：
```powershell
cmd /c scripts\build_x86.bat                                    # 编译双版本 DLL + 四方 Hook 校验
cmd /c scripts\run_sim.bat --tests-only --strict                # 编译 sfc_sim 并跑全量离线单测
python -B tools/checks/check_sim_regressions.py                 # CLI 与 F9 回放契约回归
python -B tools/checks/check_bench_sim.py --results-only        # 校验 17 份归档离线基准表
python -B tools/checks/check_bench_sandbox.py                   # 沙盒隔离护卫单测
python -B tools/checks/check_build_compat.py                    # 校验 LAN 兼容指纹隔离边界
```
