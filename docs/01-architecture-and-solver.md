# 01. 系统架构与 V2 求解器现行基线

> 本文档记录当前代码的架构与求解器行为。底层机制与偏移见 [02-mo-mechanics-and-hooks.md](02-mo-mechanics-and-hooks.md)，联机 B3 协议见 [docs/mp-b3-reference/](mp-b3-reference/README.md)。

---

## 一、分层架构与四条铁律

面向 **MO 3.3.6（YR 1.001 + Ares 3.0，无 Phobos）** 的轻量、零堆分配、32 位 x86 C++20 Syringe DLL。设计铁律：**最小 Hook 面、只读感知 + 原生发令、玩家操作绝对优先、生产与离线共用同一求解核心**。

| 层级 | 目录 | 核心职责 |
| :--- | :--- | :--- |
| **Hook 接入层** | `src/hooks/` | 10 个零碰撞 Syringe Hook（`probe_hooks.cpp`）与独立 F9 快照导出（`probe_snapshot_dump.cpp`） |
| **桥接与联机层** | `src/bridge/` | Ares 3.0 零 RVA 只读互操作（`ares_interop.*`）、配置/日志、规则摘要、纯数据 B3 编解码与在途表（`mp_b3_codec.h`）、B3 传输与 HUD |
| **控制与发令层** | `src/control/` | `OFF / SEL / ALL` 状态机与人工让权冷却（`fire_control_state.*`）、单机直写 / 联机 B3 统一漏斗（`order_dispatcher.*`） |
| **V2 求解核心** | `src/solver/` | 静态 POD 零堆分配管线（`solver_pipeline.h` 同时编入生产 DLL 与 `sfc_sim.exe`） |
| **离线仿真与沙盒** | `sim/`、`src/bench/` | 独立于 LAN 指纹（`SFC_COMPAT_ID`）；`sim/` 拆为 `arena/`、`tests/`、规则解析与 F9 回放 |

---

## 二、V2 求解器模块清单（`src/solver/`）

| 模块 | 核心职责 |
| :--- | :--- |
| `solver_context.h` | 超参数、POD 快照结构与静态工作区（`64×64` 空间网格、32 级高地射程 LUT、每射手 2 槽 LOS 记忆、代数戳 `EnemyUidMap` / `SplitCache`、`HasTier0Enemy`、`TargetCand` / `TargetChoiceResult`） |
| `damage_matrix_cache.*` | 256 KiB 固定开放寻址静态哈希表（16,384 × 16 B），缓存双精度 `Verses`、`PassiveAcquire` 与兜底标记 |
| `hit_damage.h` / `live_damage.h` | 逐发普通正伤害结算：发射逐级截断、分类护甲、晋升能力分离（`Firepower`/`Stronger`）、卧倒、免疫、相对伤害与空爆高度 |
| `impact_forecast.h` / `live_payload.h` | 3D 溅射距离（空中 `Aircraft` 折半）、解析式分裂弹期望分布与邻域预留记账。`SplitCache` 在同一快照内复用符合条件的 5 格邻域候选数 |
| `engine_math.h` | 便携纯 C++ 爆距、线性衰减、时空初值与 Ares 合束上限（`BeamLimit = 51`） |
| `unit_profile_cache.*` | 静态兵种画像：武器链递归扫描（深度 ≤ 4）、Ares `Splits` 与微伤 `Airburst` 载荷识别、逐槽通道分类、蓄力盖特林识别 |
| `spatial_grid.*` | 8 KB L1 静态链表 `64×64` 空间网格（覆盖最大 `512×512` 地图） |
| `cease_fire_guard.*` | 1 帧停火守卫：负火力反治疗熔断、铁幕 / 99× 冻结壳停火、无限心控过载红线、敞篷载具乘客全链路保护 |
| `battlefield_snapshot.*` | Step 0–1：单趟敌/友快照、`BulletClass::Array` 在飞账本（含孤儿弹、散布折扣、分裂母弹与溅射预留）、语义分档（Tier 0/1/2） |
| `shooter_builder.*` | Step 2：射手门禁、四通道路由（Direct/Control/MindControl/Temporal）、`NoAmmoWeapon` 动态切换、多态容器与高价值排序 |
| `target_scoring.*` | Step 3 Direct：纯数据 3D/高地射程、兰彻斯特评分、冷却期换靶判断、Top-K 回退、Two-Stage Top-5 AOE 溅射与友伤惩罚（默认 `1.35×`） |
| `special_channels.*` | Step 3 Special：Channel C（EMP/破甲/负火力/减速）、Channel M（心控防冲突与过载保护）、Channel T（时空抹除）、冷却期换靶判断与去重 |
| `solver_pipeline.h` / `fire_control_solver.*` | 共享 Step 3–4 预算制探针管线（总上限 64、重型 LOS 上限 32、单调 `staggerSeed`）、QPC 耗时统计与 F9 导出 |

---

## 三、核心数学模型与精度边界

1. **等效血量与在飞账本**（放弃原版 `EstimatedHealth`）：
   - 令 $A$ 为国家分类护甲 × 个体护甲，$S$ 为拥有 `STRONGER` 时的 `VeteranArmor`（否则为 1），以 $A S$ 缩放 HP 与单发离散扣血量 $L$：
     $$\text{EstRawHP}_e = \max(0,\ \text{Health}_e A_e S_e - \text{IncomingRawDmg}_e)$$
   - `Launch(u)` 依次截断基础火力、`FIREPOWER` 晋升、驻军/碉堡/敞篷倍率；`Loss` 依次处理免疫、空爆高度、卧倒、分类/晋升护甲（或相对伤害替换基值）、线性衰减、双精度 `Verses`、上限与不可 C4 建筑保底 1。
2. **连发、溅射与分裂预期**：
   - 短连发按 `Rounds = Burst - CurrentBurstIndex` 计剩余发数，长间隔连发仍看单发；负比例相对伤害按发递减剩余 HP。
   - 溅射按 3D 截断距离判定半径（空中 `Aircraft` 折半），未发射溅射按 `0.85` 折扣扣减周边敌军 `AllocHp`，友伤按 `1.35` 惩罚。
   - Ares `Splits`（AroundTarget）在 5 格内按阵营/AA/自瞄过滤可见候选，解析估算中心与邻域预期子弹数；分裂后改按实际子弹入账。
3. **兰彻斯特集火与特种通道**：
   - Tier 0（自爆/人质源头）与 Tier 1（常规主力）按分档保险系数分配 `AllocHp`，Tier 2（无武装建筑/人质/子机）降权；走位命令不锁靶、显式攻/停/部署写入带 `MaxAhead` 补偿的让权窗。
   - 时空抹除未照射时按 `Temporal.HealthFactor` 线性插值估计初值，照射中直读 `WarpRemaining`；单束速度取武器基础伤害，`Verses` 仅作选敌门禁。
4. **主动设定的精度边界与纯选敌效率/上限结论（已实机验证）**：
   - **算术精度边界**：在目标移动、20 帧飞行延迟、散布与 `0.85/1.07/1.35` 等经验系数主导的噪声下，逐比特复刻引擎 x87 硬件舍入（查表开方 0.024% 差异、1 HP 衰减舍入差、时空初值差 1 点、64 阶二项重抽微调、桥面 RVA）对实战决策收益几乎为零，却带来汇编耦合、热路径性能与维护成本。因此求解器采用**标准 C++ 双精度算术**（单发误差 < 2%），保留所有影响斩杀线与 0/1 资格的机制修正，**不再追求与引擎逐 bit 对齐**（历史取证见 Git `v0.6.1`）。
   - **UID 查找**用 10 位索引覆盖 `EnemyUidMap` 的 1024 槽。连续探测 32 槽仍未命中且无空槽时，回退到线性查找。射手 LOS 记忆表仍用 9 位索引覆盖 512 槽。
   - **停火与伤害预留**在实战、F9 导出与回放中共用同一套判断。换靶次数达到上限后仍会检查心控过载和严重友伤。即使中心目标已分配致死伤害，AOE 射手仍可能保留该目标，此时须继续预留溅射伤害。冷却期仅在排除紧急换靶后省去候选扫描。
   - **预算遥测**通过 `BudgetHit` 记录引擎查询或重型 LOS 检查受到预算限制的周期。刚好用完第 64 次探针不会自动记为命中。探针用完且已记录预算拒绝后，可跳过后续替代目标搜索。`LosMemoSkips` 只统计实际扫描时跳过的遮挡目标，跳过整次搜索会降低该计数。
   - **V2 纯选敌上限结论**：334v334 镜像混编团战中，单趟 V2 已在全歼敌军的同时保住约 90% 己方战力（约 20.5 万 / 22.8 万造价）。经原引擎消融验证，纯选敌方向的多类进阶变体（慢弹 TTI 折扣、特种通道后置、两阶段 Direct 1-Swap + VoA 重排、按军力加权的上下文威胁分）虽可在离线 `cycle` 出现 +2k–4k，但在原引擎受 20 单/帧预算、炮塔转向与移动开火主导，均未能带来跨兵种稳定正收益。故 V2 保持单趟确定性求解；进一步抬升战损上限需扩大动作空间（见 [04-v3-tactical-micro-design.md](04-v3-tactical-micro-design.md)）。

---

## 四、编译规范与离线回归基线

- **强制 ABI**：MSVC **32-bit x86 (`Win32`)**、`/std:c++20 /MT /Zp8 /EHs-c- /GR- /GS- /guard:cf- /arch:SSE2 /W4` 零警告，**禁用 `/GL`（LTCG）** 以防裁剪 `.syhks00`。
- **双版本共享 `SFC_COMPAT_ID`**：Debug（`build/release/debug/SmartFireControl.dll`）与 Auto（`build/release/auto/SmartFireControl.dll`）；`src/bench/` 与 `sim/` 不计入指纹。
- **热路径复测**以 `06317ab` 为对照。离线竞技场从种子 1337 开始，5 个种子、双方换位，共 140 局。除耗时与 10 局 R6 的 `los_memo_skips` 外，CSV 各列一致。
- **原引擎复测**使用 Auto 版，混编 `test_contact.map`（555113555、679926376、797669201）和纯地面 `test_ground.map`（529691503、636730382、668780043）各跑 3 个种子。每局 1500 帧，每 30 帧采样。修复版与对照版的 `bench_trace.jsonl`、`bench_units.csv` 在这 6 组对照中逐字节一致。
  - 按活跃求解次数加权，混编 `ActAvg` 从 459.8 降至 326.7 μs，纯地面从 287.8 降至 239.6 μs。两图合计从 363.4 降至 277.9 μs，修复前的 `82a1069` 为 247.7 μs。
  - 修复版在种子 797669201 上出现了一次 10.69 ms 峰值。同种子另两次复测的峰值为 1.37 和 1.02 ms。首轮统计保留该峰值，复测仅用于排查波动。
- **离线回归门禁**：
  - `sfc_sim --tests-only --strict` 覆盖合成单测（`T29–T31` 检查预算拒绝、心控停火和 UID 查找）、真实规则单测（`R_T13` 检查溅射与后续停火）、波次机制及两组 F9 往返测试。
  - `check_sim_regressions.py`：CLI 与 F9 快照严格回放契约（导出 v6，兼容读取 v1–v6，统一采用当前简洁算术）；
  - `check_bench_sim.py --results-only`、`check_bench_sandbox.py`、`check_build_compat.py`。
