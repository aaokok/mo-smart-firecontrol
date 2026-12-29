# MO Smart Fire-Control (`mo-smart-firecontrol`)

面向 **心灵终结 3.3.6（Mental Omega 3.3.6 / Yuri's Revenge 1.001 + Ares 3.0，不含 Phobos 引擎）** 的游戏内智能交火与战术微操插件项目。

> **[v0.6.1 下载](https://github.com/aaokok/mo-smart-firecontrol/releases/tag/v0.6.1)**　Auto 和 Debug 二选一。每个压缩包均含 `SmartFireControl.dll` 和许可证。隔离 LAN 的全部客户端及观战端请一起升级，禁止混用不同兼容指纹的版本。

> **本版更新**　修复了长度恰好为 24 字节的类型 ID 导致局域网握手卡住的问题。实机火控和离线模拟器还同步修复了 [Ares 分裂弹与相对伤害](docs/24-p0-ares-damage.md)和[爆距、衰减及时空计算](docs/25-p1-engine-math.md)。
>
> **开发与验证**　参阅[无头实测与离线模拟操作指南](docs/05-bench-and-sim-guide.md)与[离线波次五轮校准总结](docs/06-offline-validation-summary.md)。运行 `python -B tools/checks/check_bench_sim.py --results-only` 即可复核全部归档基准表，无需游戏或编译器。测试采集 DLL 和静音桩只供独立沙盒使用，发行包不含这些组件。

> **合规与使用边界声明**
> 本项目仅用于 **单人遭遇战、战役、离线沙盒及双方知情同意的局域网技术实验**。严禁在 CnCNet 公开联机大厅或对战环境中加载或使用。实验结束后请通过 `scripts/deploy_local_test.ps1 -Action uninstall` 或直接删除游戏根目录下的 `SmartFireControl.dll` 恢复原版状态。

---

**当前联机边界**　支持战役、遭遇战与默认开启的隔离 LAN（`ExperimentalLAN=1`、`ExpectedLanParticipants=0` 自动匹配 2–8 位人类客户端，含初始观战端；旧配置缺项同样沿用此默认值）。Internet 与未知模式保持静默；如需禁用 LAN 可显式设为 `ExperimentalLAN=0`，如需锁定固定人数可填 `ExpectedLanParticipants=2..8`，任一项显式填非法值均不启用。实验 LAN 使用 [B3 v2 全员确认](docs/mp-b3-reference/01-b3-protocol-and-architecture.md)，不兼容 v1。观战端需参与一次确认，录像只接收。尚待隔离 LAN 多机实测。

## 一、项目目标

原版引擎仅提供极简的 `VHPScan` 与 `DistributedFire`，面对心灵终结 3.3.6 庞大的护甲克制、AOE 溅射、EMP、心灵控制、时空抹除与 `AttachEffect` 光环体系力不从心。

本项目通过 **32 位 x86 C++20 Syringe 注入式 DLL**，在不破坏 `Ares.dll`（`.syhks00` 实测 `1,448` 条活跃 Hook）、`cncnet5.dll` / `cncnet5mo.dll` 与原版 `.mix` 资源的前提下，实现：

1. **实时护甲克制与最优集火**：基于兰彻斯特法则 + 真实在飞弹丸账本虚拟血量分配，杜绝常规单位火力溢出与残血鞭尸。
2. **MO 特殊机制语义感知**：自动识别铁幕/99 倍冻结壳跳过、心控人质溯源重定向、三档关键目标保险溢出、EMP/破甲/心控/时空独立分配通道、蓄力/最小射程/负火力停火防护、AOE 溅射与友军误伤规避。
3. **分开处理单机与实验 LAN**：单机静默直写当前目标；实验 LAN 在全员确认后通过 Route B3 同步事件执行。手动操作触发本机保护窗口，未闭环时序项见[现行待办清单](docs/03-active-backlog.md)。
4. **双版本构建与离线验证**：Debug 和 Auto 共用求解与接收逻辑；独立仿真器 `sfc_sim.exe` 共享同一份纯数据求解管线，支持合成/真实规则回归、F9 快照回放与离线波次推演，详见[系统架构与 V2 基线](docs/01-architecture-and-solver.md)。

---

## 二、文档导航

| 文档 | 内容说明 |
| :--- | :--- |
| [01-architecture-and-solver.md](docs/01-architecture-and-solver.md) | 系统总体分层架构、V2 模块化求解器现行基线、核心算法模型、已闭环里程碑与 x86 编译/回归规范 |
| [02-mo-mechanics-and-hooks.md](docs/02-mo-mechanics-and-hooks.md) | MO 3.3.6 遭遇战隐藏战斗机制清单、Ares 3.0 侵入槽偏移、引擎函数纯度审计与 9 个零碰撞 Hook 地址表 |
| [03-active-backlog.md](docs/03-active-backlog.md) | 当前有效未闭环审查待办清单（联机 B3 协议、离线工具与边界收口优先级） |
| [04-v3-tactical-micro-design.md](docs/04-v3-tactical-micro-design.md) | Step 5 局部战术微操（V3）预研与架构设计文档（短缰绳微位移、玩家意图隔离与 MO 特殊单位适配矩阵） |
| [05-bench-and-sim-guide.md](docs/05-bench-and-sim-guide.md) | 离线批跑、独立沙盒原引擎复核、同种子开关配对与验收排错操作手册 |
| [06-offline-validation-summary.md](docs/06-offline-validation-summary.md) | 离线波次模拟器五轮留出校准总结（`sim05`–`sim09` 演进、`cycle` 选用与停止依据、17 份基线 CSV 索引） |
| [18 离线防空](docs/18-aegis-rocketeer.md) · [19 实机防空](docs/19-aegis-engine.md) | 9 艘神盾对 33 名火箭飞行兵的配对对照 |
| [20 护甲审计](docs/20-armor-audit.md) · [21 逐发伤害](docs/21-hit-damage.md) · [22 连发和预留](docs/22-volley-forecast.md) | 分类护甲、晋升免疫、剩余连发和以少打多的分阶段验证 |
| [23 引擎证据库](docs/23-engine-formulas.md) | YR 与 Ares 3.0 的版本指纹、指令范围和公式来源 |
| [24 载荷与命中](docs/24-p0-ares-damage.md) · [25 引擎算术](docs/25-p1-engine-math.md) | 当前实现、无头对照、复核命令和已知的建筑占格偏差 |
| [docs/mp-b3-reference/](docs/mp-b3-reference/README.md) | **联机火控（Route B3）参考资料与查修中心**：`EventType::Archive (0x1E)` 协议规范、9 Hook 总表、`SYNC0.TXT` 不同步排障手册、上游源码坐标索引 |
| `references/`（本地可选目录，未入库） | 外部只读逆向参考仓库（`YRpp`、`Antares`、`ra2-decomp`、`SyringeEx`、`yrpp-spawner`，已 `.gitignore`，构建无需拉取；上游索引见 [03-upstream-projects-and-code-map.md](docs/mp-b3-reference/03-upstream-projects-and-code-map.md)） |

---

## 三、当前代码目录结构

```text
mo-smart-firecontrol/
├── LICENSE                         # GNU General Public License v3.0 (GPL-3.0)
├── README.md
├── CMakeLists.txt                  # MSVC 32-bit x86 C++20 正式 DLL 构建配置与 LAN 兼容指纹
├── cmake/Offline.cmake             # 离线模拟器 sfc_sim 及可选独立沙盒采集目标
├── docs/                           # 6 份现行核心文档 + mp-b3-reference/ + bench/ 17 份回归基准 CSV
├── third_party/                    # 实际编译依赖（锁定 commit 的 YRpp 头文件）
├── src/
│   ├── bench/                      # 可选无头采集 DLL 与静音桩，仅用于独立离线沙盒（不计入 LAN 指纹）
│   ├── dllmain.cpp                 # SyringeHandshake 导出、Debug/Auto 双版本入口与 DLL 生命周期管理
│   ├── hooks/                      # 9 个零碰撞安全 Hook（probe_hooks.cpp）与独立 F9 诊断转储（probe_snapshot_dump.*）
│   ├── bridge/                     # Ares 3.0 互操作、配置与日志、规则摘要、纯数据 B3 编解码与在途表（mp_b3_codec.h）、B3 传输（mp_b3_transport.*）与联机 HUD（mp_b3_hud.cpp）
│   ├── control/                    # 三档模式与手动让权状态表、单机直写 / 联机 Route B3 统一发令漏斗（order_dispatcher.*）
│   └── solver/                     # 11 个按阶段拆分的零堆分配求解器模块（solver_pipeline.h 与离线仿真器共享）
├── sim/
│   ├── arena/                      # 真实规则 30 FPS 竞技场与波次引擎（combat / movement / runner / internal）
│   ├── tests/                      # 合成回归单测（含 B3 编解码 T28）、真实规则边界单测、波次机制单测
│   └── ...                         # rules_loader.*、wave_physics.h、sim_arena.*、snapshot_replay.*、main.cpp
├── tools/
│   ├── checks/                     # Hook 冲突检验、构建指纹校验、回归与基线核验脚本（含 check_core_rules.cpp）
│   ├── bench/                      # 沙盒登记护卫、无头运行器、离线批跑评分与飞行/扣血分析模块
│   └── maps/                       # 测试地图（test_contact.map、test2_mp.map、test_aegis.map）
└── scripts/                        # 一键编译双版本（build_x86.bat）、离线仿真入口（run_sim.bat）与本地部署/回滚/拉日志脚本（deploy_local_test.ps1）
```

---

## 四、快速构建、测试与部署

> **本地默认路径说明（外部环境复现必读）**
> - 脚本与离线仿真器中的默认路径为作者本地开发路径（MO 根目录默认 `d:\心灵终结`，离线规则默认 `d:\心灵终结\_MO_Mod_Backup\rulesmo.ini.orig`；Visual Studio 优先通过 `vswhere.exe` 自动探测）。
> - 在其他机器构建、校验或部署时，请显式传入你本机的路径参数：
>   - Hook 校验：`python tools/checks/check_ares_hooks.py --game-dir "<你的MO目录>" --verify-dll build/release/debug/SmartFireControl.dll`
>   - 部署/卸载：`.\scripts\deploy_local_test.ps1 -Action install -Edition debug -GameDir "<你的MO目录>"`
>   - 离线仿真器：`.\build\x86-release\sfc_sim.exe --rules "<你的rulesmo.ini路径>" --tests-only --strict`

在仓库根目录执行：

- **一键编译双版本 DLL + 四方 Hook 校验**：
  ```cmd
  cmd /c scripts\build_x86.bat
  ```
  两份产物均使用标准文件名 `SmartFireControl.dll`，分别输出到 `build/release/debug/` 与 `build/release/auto/`。
- **离线求解器回归测试与校验门禁**：
  ```powershell
  cmd /c scripts\run_sim.bat --tests-only --strict       # 编译 sfc_sim 并执行全量离线单测
  python -B tools/checks/check_sim_regressions.py        # 无需游戏资源的 CLI 与回放正反例
  python -B tools/checks/check_bench_sim.py --results-only # 复核 17 份离线归档基准表（无需编译器）
  python -B tools/checks/check_bench_sandbox.py          # 沙盒隔离保护测试（无需游戏）
  python -B tools/checks/check_build_compat.py           # 在 MSVC x86 开发环境中检查 LAN 指纹隔离
  ```
- **本地单机 / 局域网部署与一键清理**：
  ```powershell
  .\scripts\deploy_local_test.ps1 -Action install -Edition debug   # 部署调试版
  .\scripts\deploy_local_test.ps1 -Action install -Edition auto    # 部署自动纯净版
  .\scripts\deploy_local_test.ps1 -Action collect-log              # 收集日志至 build/logs/
  .\scripts\deploy_local_test.ps1 -Action uninstall                # 一键卸载恢复原版
  ```

---

## 五、开源协议与第三方致谢

- **本项目开源协议**：本项目基于 **GNU General Public License v3.0 (GPL-3.0)** 开源，详见 [LICENSE](LICENSE)（Copyright © 2026 aaokok）。基于本项目的修改与再分发须遵守 GPL-3.0 协议要求。
- **第三方依赖致谢**：
  - [third_party/YRpp](third_party/YRpp)：源自 [Phobos-developers/YRpp](https://github.com/Phobos-developers/YRpp)（锁定 commit `166878e`，含源自 TS++ 的 GPL-3.0-or-later 组件），用于 Yuri's Revenge 1.001 引擎结构体与 Syringe Hook 交互。
  - 感谢 **Ares Developers**、**Phobos Developers**、**CnCNet / Syringe** 及 **Mental Omega** 社区提供的引擎生态与技术资料。
- **非官方声明**：本项目为独立的第三方技术研究插件，与 Electronic Arts、MentalMeisters（Mental Omega）或 Ares/CnCNet 团队无官方隶属关系。
