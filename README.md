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
3. **无侵入交互与绝对玩家优先**：采用**双轨安全发令**（轨 1 静默直写靶 `SetTarget` + `ShouldLoseTargetNow=true` 支持移动开火拉扯且零闪烁，轨 2 保留 `EventClass::OutList` 节流通道），配备 `F7`/`F8`/`F9` 原生热键、射程内缩防追击与玩家手动操作冷却接管，确保不抢操作、不卡帧（实测 95v95 稳态求解耗时仅 `20~92 μs`，远低于 `0.3 ms` 目标）。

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
| [references/README.md](references/README.md) | 已拉取的 5 个外部只读参考仓库清单与源码导航（`YRpp`、`Antares`、`ra2-decomp`、`SyringeEx`、`yrpp-spawner`） |

---

## 三、当前代码目录结构（Step 3 V1 已实装）

```text
mo-smart-firecontrol/
├── README.md
├── CMakeLists.txt                  # MSVC 32-bit x86 C++20 (/utf-8 /MT /Zp8) 构建配置
├── docs/                           # 设计、数据来源、架构、算法、路线图、底层核验与 Step 3 实装文档
├── references/                     # 外部只读逆向与轻量 DLL 参考库（YRpp / Antares / ra2-decomp / SyringeEx / yrpp-spawner）
├── third_party/                    # 实际编译依赖（锁定 commit 的 YRpp 头文件）
├── src/
│   ├── dllmain.cpp                 # SyringeHandshake 导出与 DLL 生命周期入口
│   ├── hooks/                      # 8 个四路零碰撞安全 Hook（主循环 / 热键 / 人类操作监听 / 切图复位 / HUD）
│   ├── bridge/                     # Ares 3.0 时间戳门控互操作、原始 VersesData 直读与追加滚动日志
│   ├── control/                    # 三档模式与手动让权状态表、双轨静默切靶/停火与 EventClass 派发器
│   └── solver/                     # DamageMatrixCache / UnitProfileCache / SpatialGrid / FireControlSolver
├── tools/                          # 四路 Hook 冲突校验脚本 + WAE 地图编辑器（含 MapEditorMCP）+ 对称测试图 test.map
└── scripts/                        # 一键编译（build_x86.bat）与本地单机部署/回滚/拉日志脚本（deploy_local_test.ps1）
```
