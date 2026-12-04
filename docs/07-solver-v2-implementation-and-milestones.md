# 07. V2 智能火控求解器实现基线与演进里程碑

> 本文档取代原 `07`~`11` 及 `_tmp` 阶段性过程文档，作为当前 `main` 分支（**V2 模块化求解器 + Route B3 联机同步 + 武器路由与 LOS 预算加固**）的现行实现基线与历史修复摘要。

---

## 一、当前 V2 求解器架构（`src/solver/`）

全链路遵循 **零堆分配、固定上限静态工作区、单机/联机共用纯数据求解管线** 设计：

| 模块 | 职责与核心约束 |
| :--- | :--- |
| `solver_context.h` | 超参数、POD 快照结构与静态工作区（`64×64` 空间网格、32 级高地射程 LUT、每射手 2 槽 LOS 记忆表） |
| `damage_matrix_cache.*` | `192 KB` 开放寻址 L2 静态缓存，直读 Ares 3.0 `WarheadTypeExt` 249 护甲 `Verses` 与 `PassiveAcquire`（零浮点截断） |
| `unit_profile_cache.*` | 兵种静态画像缓存：武器链递归扫描（深度 ≤ 4 识别隐藏 EMP / AttachEffect 破甲 / 负火力 / 减速）、微伤 `Airburst`/`Splits` 载弹载荷晋升（`ResolveWeaponPayload`）、逐槽通道分类（`SlotChannel[2]`）与蓄力盖特林识别 |
| `spatial_grid.*` | `8 KB` L1 静态链表 `64×64` 空间网格（覆盖最大 `512×512` 地图） |
| `cease_fire_guard.*` | 1 帧极速停火守卫：负火力反治疗熔断、铁幕 / 99× 冻结壳停火、无限心控过载红线、敞篷载具乘客全链路保护 |
| `battlefield_snapshot.*` | Step 0 & Step 1：单趟友/敌/盟快照、`BulletClass::Array` 真实在飞账本（含孤儿弹丸与散布命中率折算）、隐形传感器 24 阵营越界防护、敌方语义分档（Tier 0/1/2）与豁免无武装建筑/母舰子机 |
| `shooter_builder.*` | Step 2：射手资格门禁（`OptOutAuto` / 手动冷却 / `HardLock`）、四通道路由（Direct / Control / MindControl / Temporal）、统一 `Ammo == 0` / `NoAmmoWeapon` 实时探测（含地面+空中回退）、多态容器（`Gunner` / `OpenTopped` / 驻军建筑）与高价值射手优先排序 |
| `target_scoring.*` | Step 3 Direct：纯数据 3D/高地射程判定、兰彻斯特价值 × 护甲克制评分、Top-1/Top-3 回退、Two-Stage Top-5 AOE 溅射与友军误伤惩罚 |
| `special_channels.*` | Step 3 Special：Channel C（EMP / 破甲 / 负火力 / 减速）、Channel M（心控价值与槽位防冲突）、Channel T（超时空抹除）零引擎调用打分与 `PendingControlMask` 去重 |
| `solver_pipeline.h` | 生产 DLL 与离线仿真器 `sfc_sim` 共享的 Step 3/4 求解管线：预算制原生 LOS 校验、`REARM`/`BUSY` 不重复扣减重型 LOS 预算（经 `IsCloseEnough()` 穿透）、单调 `staggerSeed` 懒 LOS 破僵分桶 |
| `fire_control_solver.*` | 主控入口、QPC 耗时与 ≥5 ms 尖峰日志、联机 `FrameSendRate` 对齐与单调周期计数、`F9` 只读决策快照导出 |

---

## 二、已落地并验证的关键引擎/机制修补摘要

以下为 Step 3 → Step 4C → 联机与武器路由加固阶段经 `ra2-decomp` / `Antares` / `YRpp` / `rulesmo.ini.orig` 交叉核实并合入 `main` 的核心修复（对应旧审计文档 `07`~`11` 与 `_tmp` 已归档清理）：

| 阶段 | 已闭环核心事项 | 底层核实依据 |
| :--- | :--- | :--- |
| **Step 3 (V1)** | 零堆分配静态缓存、`BulletClass::Array` 在飞账本、纯只读 ROF、铁幕/99× 壳显式跳过、心控人质溯源悬赏、双轨静默移动开火 | `ra2-decomp/src/techno.cpp`（人类 `Can_Fire` 不拦铁幕；`GetROF` 耗 RNG） |
| **Step 4A / 4B** | `src/solver/` 11 模块拆解、`64×64` 空间网格、预算制地形 LOS 与高地射程、多态容器、Two-Stage Top-5 AOE、Channel C / M / T 三通道（`CRYO`/`COON`/`MIND` 专项适配） | 300+ 单位高低地实测稳态 `104~151 μs`；51 种机场 `AircraftClass` 按既定边界维持原版逻辑 |
| **Step 4C (三方审计)** | Tier 0 饱和溢出、飞弹 `SpawnOwner` 保护、敞篷车全链路停火、AOE/MIND `MustClearCurrent` 解耦、1 帧 MIND 过载硬线、手动长程锁靶、双武器 Ares 3.0 `Verses` 对齐、每射手 2 槽 LOS 记忆 + `REARM` 穿透 `IsCloseEnough`、32 级高地 LUT、无武装敌楼与冷却炮塔稳态修正 | `ra2-decomp/src/techno.cpp`、`Antares`、MO 3.3.6 `rulesmo.ini.orig` |
| **Route B3 联机加固** | 联机发包对齐 `Process_Send_Period`（`Frame > 0 && Frame % FrameSendRate == 0`）、跳过 Frame 0 与延迟重发 `ModeStatus`、收到异版本 `F4` 自动熔断禁发、录像回放（`Session.Play`）与战败/观战屏蔽本地求解与发包、严格校验 F2 保留位/F3 原因码/F4 模式值、24 阵营 `SensorsOfHouses[0x18]` 越界防护 | `ra2-decomp/src/queue.cpp:356,396,690,831`、`house.cpp:2589`、`cell.cpp:4101`、`YRpp/SessionClass.h:208` |
| **武器路由与 LOS 预算加固** | 统一 `Ammo == 0`/`NoAmmoWeapon` 实时探测与动态通道切换（`SEITAAD`/`CBRIS`/`COMA`/`ABRM`/`HTNK` 等，含空军回退）；晋升微伤 `Airburst`/`Splits` 载弹（`SEITAAD`/`BANE_N`）并严格沿用母弹抛射体标志（`AA`/`AG`/`Arcing`/`SubjectToObstacles`/`Inaccurate`）；消除 `REARM`/`BUSY` 重型 LOS 双倍计费；单调 `staggerSeed` 消除联机 `FrameSendRate=3/6` 懒 LOS 死桶 | `Antares/src/Ext/Techno/Hooks.Ammo.cpp:89,119`、`Ext/Bullet/Hooks.cpp:134,239`、`ra2-decomp/src/techno.cpp:1557,3017,3069`、`findpath2.cpp:67`、`yrpp-spawner/src/Spawner/ProtocolZero.LatencyLevel.cpp:29` |

---

## 三、当前构建与离线验证基线

- **产物与 Hook 校验**：`cmd /c scripts\build_x86.bat` 零警告产出 `Debug` 与 `Auto` 双版本 x86 DLL，9 个 `.syhks00` Hook 全部通过四方冲突校验（`Ares.dll` / `Ares.dll.inj` / `cncnet5.dll` / `cncnet5mo.dll`，3,032 区间零重叠）。
- **离线确定性回归（`sfc_sim.exe`）**：
  - Level 1 求解管线单元测试：**9/9 PASS**（含 `T8` REARM LOS 预算、`T9` `FrameSendRate=3` 单调分桶）；
  - Level 1B 真实 MO 3.3.6 规则测试：**10/10 PASS**（含 `R_T10` `SEITAAD`/`CBRIS`/`BANE_N` 混合通道与母弹标志保持）+ `R_T6` 决策快照回环校验 **PASS**；
  - Level 2 真实规则 30 FPS 对称竞技场（`R1`~`R7`，70 局交换阵营对照）：胜率 `91.4%`（`64/70`，`R7_NoAmmo_Hybrid_Real` `10/10`），平均友军误伤 `-91.9%`。

当前仍待推进的联机协议与离线工具改进项统一追踪于 [08-active-review-backlog.md](08-active-review-backlog.md)。
