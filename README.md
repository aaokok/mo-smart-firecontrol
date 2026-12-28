# MO Smart Fire-Control (`mo-smart-firecontrol`)

面向 **心灵终结 3.3.6（Mental Omega 3.3.6 / Yuri's Revenge 1.001 + Ares 3.0，不含 Phobos 引擎）** 的游戏内智能交火与战术微操插件项目文档与工程工作区。

> **[v0.6.0 下载](https://github.com/aaokok/mo-smart-firecontrol/releases/tag/v0.6.0)**　Auto 和 Debug 二选一。每个压缩包均含 `SmartFireControl.dll` 和许可证。隔离 LAN 的全部客户端及观战端请一起升级，禁止混用 v0.5.3 和 v0.6.0。

> **开发分支**　实机火控和离线模拟器共用伤害公式。本分支包含 [Ares 分裂弹与相对伤害修复](docs/24-p0-ares-damage.md)和[爆距、衰减及时空修复](docs/25-p1-engine-math.md)。上面的 v0.6.0 下载包不含这些改动。
>
> **开发与验证**　参阅[无头实测和离线模拟操作指南](docs/10-headless-engine-bench.md)。运行 `python -B tools/check_bench_sim.py --results-only` 可复核历史离线对照表，无需游戏。测试采集 DLL 和静音桩只供独立沙盒使用。

> **合规与使用边界声明**
> 本项目仅用于 **单人遭遇战、战役、离线沙盒及双方知情同意的局域网技术实验**。严禁在 CnCNet 公开联机大厅或对战环境中加载或使用。实验结束后请通过 `scripts/deploy_local_test.ps1 -Action uninstall` 或直接删除游戏根目录下的 `SmartFireControl.dll` 恢复原版状态。

---

**当前联机边界**　支持战役、遭遇战与默认开启的隔离 LAN（`ExperimentalLAN=1`、`ExpectedLanParticipants=0` 自动匹配 2–8 位人类客户端，含初始观战端；旧配置缺项同样沿用此默认值）。Internet 与未知模式保持静默；如需禁用 LAN 可显式设为 `ExperimentalLAN=0`，如需锁定固定人数可填 `ExpectedLanParticipants=2..8`，任一项显式填非法值均不启用。实验 LAN 使用 [B3 v2 全员确认](docs/mp-b3-reference/01-b3-protocol-and-architecture.md)，不兼容 v1。观战端需参与一次确认，录像只接收。尚待隔离 LAN 多机实测。

## 一、项目目标

原版引擎仅提供极简的 `VHPScan`（爱国者防空导弹使用的静态在飞弹道预估血量）和 `DistributedFire`（轮询分散火力），面对心灵终结 3.3.6 庞大的护甲克制、AOE 溅射、EMP、心灵控制、时空抹除与 `AttachEffect` 光环体系力不从心。

本项目通过 **32 位 x86 C++20 Syringe 注入式 DLL**，在不破坏 `Ares.dll`（`.syhks00` 实测 `1,448` 条活跃 Hook；`Ares.dll.inj` 含 `1,488` 条）、`cncnet5.dll` / `cncnet5mo.dll` 与原版 `.mix` 资源的前提下，实现：

1. **实时护甲克制与最优集火**：基于兰彻斯特法则 + 排序贪心虚拟血量分配，杜绝常规单位火力溢出与残血鞭尸。
2. **MO 特殊机制语义感知**：自动识别铁幕/99 倍冻结壳跳过、心控人质溯源重定向、三档关键目标保险溢出、EMP/破甲/心控/时空独立分配通道、蓄力/最小射程/负火力停火防护、AOE 溅射与友军误伤规避。
3. **分开处理单机和实验 LAN**。单机直接切换当前目标。实验 LAN 在全员确认后通过 B3 同步事件执行。手动操作会触发本机保护窗口，已在途事件仍有时序限制，详见[待办清单](docs/08-active-review-backlog.md)。
4. **双版本构建和离线验证**。Debug 和 Auto 共用求解与接收逻辑。独立仿真器 `sfc_sim.exe` 支持真实规则、合成场景和 F9 试算快照。用法见[验证基线](docs/07-solver-v2-implementation-and-milestones.md)。

---

## 二、文档导航

| 文档 | 内容说明 |
| :--- | :--- |
| [01-data-sources-and-env.md](docs/01-data-sources-and-env.md) | 本地游戏实测数据来源、规则体量统计、原版引擎火控逆向结论、社区 SDK 与参考手册索引 |
| [02-architecture-design.md](docs/02-architecture-design.md) | 系统总体架构、Syringe 与 Ares 3.0 协同策略、Hook 冲突规避、双轨安全发令与防抖交互设计 |
| [03-algorithm-design.md](docs/03-algorithm-design.md) | 四层实时算法详设：懒加载 `Verses` 缓存、空间网格剪枝、排序贪心虚拟血量、心控溯源、三档绝杀溢出与微操扩展 |
| [04-toolchain-and-roadmap.md](docs/04-toolchain-and-roadmap.md) | 本地编译环境实测体检报告（VS 2026 x86 C++20 已验证）、环境注意点与分阶段开发路线图（Step 1~3 已验收） |
| [05-mo-hidden-mechanics-catalog.md](docs/05-mo-hidden-mechanics-catalog.md) | MO 3.3.6 遭遇战 464 个可达单位隐藏机制实测清单（`PassiveAcquire`、`NoAmmoWeapon`、蓄力盖特林、极端 `AttachEffect`、自定义护甲专杀/免疫） |
| [06-source-verification-notes.md](docs/06-source-verification-notes.md) | 源码与本机二进制底层核验记录（7 项重大静态纠偏、Ares 3.0 偏移、函数纯净性审计、4 路零碰撞 Hook 清单与实机校验项） |
| [07-solver-v2-implementation-and-milestones.md](docs/07-solver-v2-implementation-and-milestones.md) | V2 模块化求解器现行实现基线、历史阶段修补摘要（Step 3~4C / B3 联机加固 / 武器路由与 LOS 预算）及当前回归数据 |
| [08-active-review-backlog.md](docs/08-active-review-backlog.md) | 当前有效未闭环审查待办清单（联机 B3 协议、离线工具与边界收口优先级） |
| [09-step5-tactical-micro-v3-design.md](docs/09-step5-tactical-micro-v3-design.md) | Step 5 局部战术微操（V3）预研与架构设计文档（短缰绳微位移、玩家意图隔离与 MO 特殊单位适配矩阵） |
| [10-headless-engine-bench.md](docs/10-headless-engine-bench.md) | 离线批跑、双人位实战采集、开关配对与验收 |
| [12-headless-ablation.md](docs/12-headless-ablation.md) | 原图历史 Auto 对照和 V2.1 消融，已合并原第 11 篇 |
| [13-headless-map-contact.md](docs/13-headless-map-contact.md) | Contact 双人测试地图与增援停滞诊断 |
| [14-offline-wave-validation.md](docs/14-offline-wave-validation.md) | 开局导出与小队模型的首轮验证 |
| [15-offline-flight-routing.md](docs/15-offline-flight-routing.md) | 实测弹体飞行、地面绕行和伤害结算，比较四种离线模型 |
| [16-offline-damage-events.md](docs/16-offline-damage-events.md) | 引擎逐次扣血、装填和分裂弹消融、步兵存活偏差 |
| [17-offline-combat-validation.md](docs/17-offline-combat-validation.md) | 步兵护甲、射击间隔、循环武器、连锁和反击，14 个新种子共 56 局 |
| [18 离线防空](docs/18-aegis-rocketeer.md) · [19 实机防空](docs/19-aegis-engine.md) | 9 艘神盾对 33 名火箭飞行兵的配对对照 |
| [20 护甲审计](docs/20-armor-audit.md) · [21 逐发伤害](docs/21-hit-damage.md) · [22 连发和预留](docs/22-volley-forecast.md) | 分类护甲、晋升免疫、剩余连发和以少打多的分阶段验证 |
| [23 引擎证据库](docs/23-engine-formulas.md) | YR 与 Ares 3.0 的版本指纹、指令范围和公式来源 |
| [24 载荷与命中](docs/24-p0-ares-damage.md) · [25 引擎算术](docs/25-p1-engine-math.md) | 当前实现、无头对照、复核命令和已知的建筑占格偏差 |
| [docs/mp-b3-reference/](docs/mp-b3-reference/README.md) | **联机火控（Route B3）参考资料与查修中心**：`EventType::Archive (0x1E)` 协议规范、9 Hook 地址表、`SYNC0.TXT` 不同步排障手册、上游开源项目与引擎源码坐标索引 |
| `references/`（本地可选目录，未入库） | 外部只读逆向参考仓库目录（`YRpp`、`Antares`、`ra2-decomp`、`SyringeEx`、`yrpp-spawner`，由 `.gitignore` 忽略，构建无需拉取；上游索引见 [03-upstream-projects-and-code-map.md](docs/mp-b3-reference/03-upstream-projects-and-code-map.md)） |

---

## 三、当前代码目录结构

```text
mo-smart-firecontrol/
├── LICENSE                         # GNU General Public License v3.0 (GPL-3.0)
├── README.md
├── CMakeLists.txt                  # MSVC 32-bit x86 C++20 正式 DLL 构建配置与 LAN 兼容指纹
├── cmake/Offline.cmake             # 离线模拟器及可选的独立沙盒目标
├── docs/                           # 设计与核验、联机 B3、实测指南与分析报告，bench/ 保存开局和汇总 CSV
├── references/                     # （本地可选，已 .gitignore）外部只读逆向参考库（YRpp / Antares / ra2-decomp / SyringeEx / yrpp-spawner）
├── third_party/                    # 实际编译依赖（锁定 commit 的 YRpp 头文件）
├── src/
│   ├── bench/                      # 可选的无头采集 DLL 与静音桩，仅用于独立离线沙盒
│   ├── dllmain.cpp                 # SyringeHandshake 导出、Debug/Auto 双版本入口与 DLL 生命周期管理
│   ├── hooks/                      # 9 个四路零碰撞安全 Hook（主循环 / 热键 / 人类操作监听 / 切图复位 / HUD / Hook E 联机同步执行）
│   ├── bridge/                     # Ares 3.0 互操作、SmartFireControl.ini 配置持久化（config.*）、自动轮转日志与 Route B3 联机同步传输层（mp_b3_transport.*）
│   ├── control/                    # 三档模式与手动让权状态表、单机直写 / 联机 Route B3 统一发令漏斗（order_dispatcher.*）
│   └── solver/                     # 按阶段拆分的零堆分配求解器模块：
│       ├── solver_context.h        #   超参数、POD 快照结构与静态工作区
│       ├── solver_pipeline.h       #   与引擎解耦的纯数据求解管线（生产 DLL 与离线仿真器共享同一份代码）
│       ├── decision_snapshot.h     #   F9 零 Hook 实战决策快照 JSON 导出
│       ├── damage_matrix_cache.*   #   192 KB L2 静态 Verses / PassiveAcquire 缓存
│       ├── unit_profile_cache.*    #   TechnoType 纯静态兵种画像与武器链解析缓存
│       ├── spatial_grid.*          #   8 KB L1 静态链表 64×64 空间网格（覆盖 512×512 地图）
│       ├── cease_fire_guard.*      #   1 帧极速停火守卫（负火力 / 敞篷乘客 / 无敌壳熔断）
│       ├── battlefield_snapshot.*  #   Step 0 & Step 1（单趟快照、在途弹丸、规则射程参数与语义分级）
│       ├── shooter_builder.*       #   Step 2（射手门禁、多通道分流、多态容器与优先级排序）
│       ├── target_scoring.*        #   Step 3 Direct（零调用 3D/高地射程、Top-1/Top-3 回退与 Top-5 AOE）
│       ├── special_channels.*      #   Step 3 Special（零调用 Channel C / M / T 打分与 PendingControlMask）
│       └── fire_control_solver.*   #   主控入口、QPC 统计、预算制 Step 4 LOS 复核与发令派发
├── sim/                            # sfc_sim.exe 真实规则、竞技场、F9 回放与增援波次推演
├── tools/                          # Hook 校验、无头运行器、离线批跑、结果复核和 Game Map/ 下的测试图
└── scripts/                        # 一键编译双版本（build_x86.bat）、离线仿真入口（run_sim.bat）与本地部署/回滚/拉日志脚本（deploy_local_test.ps1）
```

---

## 四、快速构建、测试与部署

> **本地默认路径说明（外部环境复现必读）**
> - 脚本与离线仿真器中的默认路径为作者本地开发路径（MO 根目录默认 `d:\心灵终结`，离线规则默认 `d:\心灵终结\_MO_Mod_Backup\rulesmo.ini.orig`；Visual Studio 优先通过 `vswhere.exe` 自动探测，仅在未找到时回退 `E:\Microsoft Visual Studio\Community`）。
> - 在其他机器构建、校验或部署时，请显式传入你本机的路径参数：
>   - Hook 校验：`python tools\check_ares_hooks.py --game-dir "<你的MO目录>" --verify-dll build\release\debug\SmartFireControl.dll`
>   - 部署/卸载：`.\scripts\deploy_local_test.ps1 -Action install -Edition debug -GameDir "<你的MO目录>"`
>   - 离线仿真器：`.\build\x86-release\sfc_sim.exe --rules "<你的rulesmo.ini路径>" --tests-only --strict`
> - `docs/` 中出现的 `d:\心灵终结\...` 及 `file:///d:/心灵终结/...` 为本地开发勘测记录，在 GitHub 网页端无法直接跳转，请结合对应 MO 3.3.6 `rulesmo.ini` 节名与行号查阅。

在仓库根目录执行：

- **一键编译双版本 DLL + 四方 Hook 校验**：
  ```cmd
  cmd /c scripts\build_x86.bat
  ```
  两份产物使用标准文件名，路径分别为
  - 调试版（Debug Edition，`SFC_AUTO_EDITION=0`）：`build/release/debug/SmartFireControl.dll`
  - 自动纯净版（Auto Clean Edition，`SFC_AUTO_EDITION=1`）：`build/release/auto/SmartFireControl.dll`
- **离线求解器回归测试 / 完整对称竞技场**：
  ```powershell
  .\build\x86-release\sfc_sim.exe --tests-only --strict  # 要求默认真实规则存在，含快照回环
  python tools\check_sim_regressions.py                 # 无需游戏资源的 CLI 正反例
  python -B tools/check_bench_sandbox.py               # 临时目录中的沙盒保护测试，无需游戏
  python -B tools/check_build_compat.py                # 在 MSVC x86 开发环境中检查 LAN 指纹范围
  cmd /c scripts\run_sim.bat                     # 编译 sfc_sim 并运行全量测试与 70 局对称竞技场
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
