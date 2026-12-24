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
| `damage_matrix_cache.*` | `192 KB` 开放寻址 L2 静态缓存，直读 Ares 3.0 `WarheadTypeExt` 249 护甲 `Verses` 与 `PassiveAcquire` |
| `unit_profile_cache.*` | 兵种静态画像缓存：武器链递归扫描（深度 ≤ 4 识别隐藏 EMP / AttachEffect 破甲 / 负火力 / 减速）、微伤 `Airburst`/`Splits` 载荷晋升（`ResolveWeaponPayload`）、逐槽通道分类（`SlotChannel[2]`）与蓄力盖特林识别 |
| `spatial_grid.*` | `8 KB` L1 静态链表 `64×64` 空间网格（覆盖最大 `512×512` 地图） |
| `cease_fire_guard.*` | 1 帧极速停火守卫：负火力反治疗熔断、铁幕 / 99× 冻结壳停火、无限心控过载红线、敞篷载具乘客全链路保护 |
| `battlefield_snapshot.*` | Step 0 & Step 1：单趟友/敌/盟快照、`BulletClass::Array` 真实在飞账本（含孤儿弹丸与散布命中率折算）、24 阵营隐形传感器越界防护、敌方语义分档（Tier 0/1/2）与豁免无武装建筑/母舰子机 |
| `shooter_builder.*` | Step 2：射手门禁（`OptOutAuto` / 手动冷却 / `HardLock`）、四通道路由（Direct / Control / MindControl / Temporal）、`Ammo == 0` / `NoAmmoWeapon` 动态切换、多态容器（`Gunner` / `OpenTopped` / 驻军建筑）与高价值射手排序 |
| `target_scoring.*` | Step 3 Direct：纯数据 3D/高地射程判定、兰彻斯特价值 × 护甲克制评分、Top-1/Top-3 回退、Two-Stage Top-5 AOE 溅射与友军误伤惩罚 |
| `special_channels.*` | Step 3 Special：Channel C（EMP / 破甲 / 负火力 / 减速）、Channel M（心控价值与槽位防冲突）、Channel T（超时空抹除）打分与 `PendingControlMask` 去重 |
| `solver_pipeline.h` | 生产 DLL 与 `sfc_sim` 共享的 Step 3/4 管线：预算制原生 LOS 复核、`REARM`/`BUSY` 穿透 `IsCloseEnough()` 不重复扣重型预算、单调 `staggerSeed` 懒 LOS 破僵分桶 |
| `fire_control_solver.*` | 主控入口、QPC 耗时与 ≥5 ms 尖峰日志、联机 `FrameSendRate` 对齐与 `F9` 只读决策快照导出（`decision_snapshot.h`） |

### 2.2 核心数学模型与关键规则

1. **真实在飞账本与虚拟血量（放弃原版 `EstimatedHealth`）**：
   $$\text{EstRawHP}_e = \max\big(0,\ \text{Health}_e \times \text{EffectiveArmorMult}_e - \text{IncomingRawDmg}_e\big)$$
   先将目标真实血量折算至原始伤害空间，再扣减 `BulletClass::Array` 中真实在途弹丸的期望原始伤害，自动体现破甲（`ArmorMult < 1` 优先集火）与减伤/无敌壳（`ArmorMult >= 5.0` 硬跳过）。
2. **兰彻斯特集火与三档溢出保护**：
   - 按单位价值、实时威胁 DPS 与残血斩杀收益综合评分，并叠加克制倍率（`Verses`）与切靶迟滞惩罚，避免炮塔反复摇摆。
   - **Tier 0**（自爆车/核心高危）与 **Tier 1**（常规主力）按分档保险系数分配 `AllocHP`，既防残血鞭尸，又防关键自爆目标漏杀；**Tier 2**（无武装普通建筑）降权处理。
3. **玩家意图绝对优先**：
   - 走位命令（`Move` / `AttackMove` / `Guard` / `Scatter`）不锁定目标，允许移动开火（`OpportunityFire`）持续生效；
   - 显式集火/停止/部署命令写入带 `MaxAhead` 补偿的冷却窗，玩家手动点射友军或强攻地面则无限让权。
4. **单轮原生探针预算上限（Step 4）**：
   - 每轮最多 **64 次 `EngineOps` 查询**，其中重型 LOS 校验上限 **32 次**（当前目标最多占 12 次）。预算耗尽时不提交未验证新目标，不写入虚假障碍或预留，独立停火守卫不受阻断。

---

## 三、已闭环演进里程碑摘要

| 阶段 | 已落地并验证的核心事项 |
| :--- | :--- |
| **Step 1–3 (V1)** | 零堆分配静态缓存、`BulletClass::Array` 在飞账本、纯只读 ROF 公式、铁幕/99× 壳显式跳过、心控人质溯源悬赏、双轨静默移动开火、人类指令双入口零误报监听 |
| **Step 4A–4C (V2)** | `src/solver/` 11 模块拆分、`64×64` 空间网格、32 级高地 LUT 与 2 槽 LOS 记忆、多态容器、Two-Stage Top-5 AOE、Channel C/M/T 三特种通道、1 帧 `MIND` 过载红线、敞篷车全链路停火、`AircraftClass`（51 种机场战机）按既定边界维持原版逻辑 |
| **Route B3 与武器路由加固** | 联机发包对齐 `FrameSendRate`、B3 v2 全员（含观战端）能力确认与核心规则摘要、录像/观战/战败屏蔽本地求解、统一 `NoAmmoWeapon`/`AirburstWeapon` 母弹标志路由、消除 `REARM`/`BUSY` LOS 双重计费、单调 `staggerSeed` 破除联机懒 LOS 死桶 |
| **架构治理与解耦** | 拆分 `sim/` 巨型仿真与测试文件至 `sim/arena/` 与 `sim/tests/`；剥离 `probe_snapshot_dump.cpp`、`mp_b3_hud.cpp` 与零引擎依赖的 `mp_b3_codec.h`（新增离线单测 `T20`）；精简 `tools/` 与 `docs/` |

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
- **Level 1 合成回归**（`sim/tests/synthetic_unit_tests.cpp`）：20 项确定性单测（含 `T20_MpB3CodecAndPendingTable` B3 协议编解码与在途表校验）。
- **Level 1B 真实规则回归**（`sim/tests/real_rules_unit_tests.cpp` + `wave_mechanics_tests.cpp`）：10 项真实 MO 3.3.6 规则边界测试 + 波次物理/弹道/护甲/反击单测 + F9 快照导出/回放回环校验。
- **Level 2 真实规则竞技场**（`sim/arena/`）：R1～R7 共 7 场景多随机种子换侧对照（仅作趋势与结构缺陷回归，最终收益以无头原引擎实测为准）。

常用命令（仓库根目录执行）：
```powershell
cmd /c scripts\build_x86.bat                                    # 编译双版本 DLL + 四方 Hook 校验
cmd /c scripts\run_sim.bat --tests-only --strict                # 编译 sfc_sim 并跑全量离线单测
python -B tools/checks/check_sim_regressions.py                 # CLI 与 F9 回放契约回归
python -B tools/checks/check_bench_sim.py --results-only        # 校验 17 份归档离线基准表
python -B tools/checks/check_bench_sandbox.py                   # 沙盒隔离护卫单测
python -B tools/checks/check_build_compat.py                    # 校验 LAN 兼容指纹隔离边界
```
