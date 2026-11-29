# MO Smart Fire-Control (`mo-smart-firecontrol`)

面向 **心灵终结 3.3.6（Mental Omega 3.3.6 / Yuri's Revenge 1.001 + Ares 3.0，不含 Phobos 引擎）** 的游戏内智能交火与战术微操插件项目文档与工程工作区。

> **合规与使用边界声明**
> 本项目仅用于 **单人遭遇战、战役、离线沙盒及双方知情同意的局域网技术实验**。严禁在 CnCNet 公开联机大厅或对战环境中加载或使用。实验结束后应随时保持游戏目录可一键回滚至原版状态（配合 `d:\心灵终结\_MO_Mod_Backup\一键恢复原版.bat`）。

---

## 一、项目目标

原版引擎仅提供极简的 `VHPScan`（爱国者防空导弹使用的静态在飞弹道预估血量）和 `DistributedFire`（轮询分散火力），面对心灵终结 3.3.6 庞大的护甲克制、AOE 溅射、EMP、心灵控制、时空抹除与 `AttachEffect` 光环体系力不从心。

本项目通过 **32 位 x86 C++20 Syringe 注入式 DLL**，在不破坏 `Ares.dll`（`.syhks00` 实测 `1,448` 条活跃 Hook；`Ares.dll.inj` 含 `1,488` 条）、`cncnet5.dll` / `cncnet5mo.dll` 与原版 `.mix` 资源的前提下，实现：

1. **实时护甲克制与最优集火**：基于兰彻斯特法则 + 排序贪心虚拟血量分配，杜绝常规单位火力溢出与残血鞭尸。
2. **MO 特殊机制语义感知**：自动识别铁幕/99 倍冻结壳跳过、心控人质溯源重定向、三档关键目标保险溢出、EMP/破甲/心控/时空独立分配通道、蓄力/最小射程/负火力停火防护、AOE 溅射与友军误伤规避。
3. **无侵入交互与绝对玩家优先**：采用**单机/联机双轨安全发令**（单机轨 1 静默直写靶 `SetTarget` + `ShouldLoseTargetNow=true` 支持移动开火拉扯且零闪烁；联机轨 2 走 Route B3 `EventType::Archive (0x1E)` 帧同步协议全员 + OB 零不同步执行），配备 `F7`/`Shift+F7`/`F8`/`F9`/`Shift+F12` 热键与 `SmartFireControl.ini` 持久化配置、射程内缩防追击与玩家手动操作冷却接管，确保不抢操作、不卡帧（实测 95v95 稳态求解耗时仅 `20~92 μs`，300~319 单位高低地全通道混战稳态耗时仅 `104~151 μs`，1 帧 Guard `1.6~2.3 μs`，远低于 `0.3 ms` 目标）。
4. **双版本产物与独立离线仿真回归**：一次编译同时产出 **Debug 调试版** 与 **Auto 自动纯净版**（均 100% 联机协议互通）；配套零 Hook 独立离线仿真器 `sfc_sim.exe`，直接复用生产求解管线并加载真实 MO 3.3.6 `rulesmo.ini`，支持确定性单元测试、F9 实战决策快照回放与 30 FPS 对称 A/B 竞技场。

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
| [07-step3-v1-solver-implementation.md](docs/07-step3-v1-solver-implementation.md) | Step 3 V1 智能火控求解器完整实现与实机验收说明（`DamageMatrixCache`、`UnitProfileCache`、`SpatialGrid`、`FireControlSolver`） |
| [08-code-review-and-fix-plan.md](docs/08-code-review-and-fix-plan.md) | Step 4A 外部代码审查问题清单与原始修复提案（实机复核纠偏与落地状态见 `09`） |
| [09-v2-audit-review-and-solver-refactor.md](docs/09-v2-audit-review-and-solver-refactor.md) | `fix/v2-core-audit` 实机与性能复核结论、已合入零风险项、`src/solver/` 模块拆解基线与后续待讨论专题 |
| [10-step4b-v2-hardening-and-special-channels.md](docs/10-step4b-v2-hardening-and-special-channels.md) | Step 4B / 4B.1 落地与 300+ 单位压测记录：V2 底座加固（预算制 LOS、高地射程、`64×64` 网格、多态容器）与特种三通道（Channel C / M / T，含 `CRYO` / `COON` 专项适配） |
| [11-v2-tri-audit-integration.md](docs/11-v2-tri-audit-integration.md) | Step 4C 三方静态审计交叉核验与择优整合记录：底层引擎真值实查、确定性 Bug 与状态机闭环修复（A1~A10）、跨周期 LOS 防抖与轻量优化（B1~B5）及回归清单 |
| [docs/mp-b3-reference/](docs/mp-b3-reference/README.md) | **联机火控（Route B3）参考资料与查修中心**：`EventType::Archive (0x1E)` 协议规范、9 Hook 地址表、`SYNC0.TXT` 不同步排障手册、上游开源项目与引擎源码坐标索引 |
| [references/README.md](references/README.md) | 已拉取的 5 个外部只读参考仓库清单与源码导航（`YRpp`、`Antares`、`ra2-decomp`、`SyringeEx`、`yrpp-spawner`） |

---

## 三、当前代码目录结构

```text
mo-smart-firecontrol/
├── README.md
├── CMakeLists.txt                  # MSVC 32-bit x86 C++20 (/utf-8 /MT /Zp8) 双版本 DLL + 离线仿真器构建配置
├── docs/                           # 按主题拆分的独立设计、核验、压测、重构与联机 B3 查修参考中心（01~11 + mp-b3-reference/）
├── references/                     # 外部只读逆向与轻量 DLL 参考库（YRpp / Antares / ra2-decomp / SyringeEx / yrpp-spawner）
├── third_party/                    # 实际编译依赖（锁定 commit 的 YRpp 头文件）
├── src/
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
├── sim/                            # 独立离线火控仿真器（sfc_sim.exe）：MO 3.3.6 rulesmo.ini 加载、单元测试、30 FPS 竞技场与 F9 快照回放
├── tools/                          # 四路 Hook 冲突校验脚本 + WAE 地图编辑器（含 MapEditorMCP）+ 测试图（test.map / test2_mp.map）
└── scripts/                        # 一键编译双版本（build_x86.bat）、离线仿真入口（run_sim.bat）与本地部署/回滚/拉日志脚本（deploy_local_test.ps1）
```

---

## 四、快速构建、测试与部署

在仓库根目录执行：

- **一键编译双版本 DLL + 四方 Hook 校验**：
  ```cmd
  cmd /c scripts\build_x86.bat
  ```
  自动产出并校验两份标准命名的即用产物（100% 联机互通）：
  - 调试版（Debug Edition，`SFC_AUTO_EDITION=0`）：`build/release/debug/SmartFireControl.dll`
  - 自动纯净版（Auto Clean Edition，`SFC_AUTO_EDITION=1`）：`build/release/auto/SmartFireControl.dll`
- **离线求解器回归测试 / 完整对称竞技场**：
  ```powershell
  .\build\x86-release\sfc_sim.exe --tests-only   # Level 1/1B 单元测试 + 快照回环校验
  cmd /c scripts\run_sim.bat                     # 编译 sfc_sim 并运行全量测试与 60 局对称竞技场
  ```
- **本地单机 / 局域网部署与一键清理**：
  ```powershell
  .\scripts\deploy_local_test.ps1 -Action install -Edition debug   # 部署调试版
  .\scripts\deploy_local_test.ps1 -Action install -Edition auto    # 部署自动纯净版
  .\scripts\deploy_local_test.ps1 -Action collect-log              # 收集日志至 build/logs/
  .\scripts\deploy_local_test.ps1 -Action uninstall                # 一键卸载恢复原版
  ```
